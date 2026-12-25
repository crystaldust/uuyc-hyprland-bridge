#include "bridge.hpp"

#include <gio/gio.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

// Mirrors the complete structure returned by `hyprctl monitors all -j` on Hyprland 0.57.2.
std::string buildMonitorsJson(bool activeDpms, bool includeDisabledOffMonitor, int width = 1920, int height = 1080,
                              double scale = 1.0) {
    std::string first = std::format(R"JSON({{
    "id": 0,
    "name": "eDP-1",
    "description": "BOE 0x07B6",
    "make": "BOE",
    "model": "0x07B6",
    "serial": "",
    "width": {},
    "height": {},
    "physicalWidth": 380,
    "physicalHeight": 210,
    "refreshRate": 144.00000,
    "x": 0,
    "y": 0,
    "activeWorkspace": {{ "address": "1", "id": 1, "type": "normal", "name": "1" }},
    "specialWorkspace": {{ "address": "", "type": "", "name": "" }},
    "reserved": [0, 26, 0, 0],
    "scale": {:.2f},
    "transform": 0,
    "focused": true,
    "dpmsStatus": {},
    "vrr": false,
    "disabled": false,
    "currentFormat": "XRGB8888",
    "mirrorOf": "none",
    "availableModes": ["{}x{}@144.00Hz", "{}x{}@60.00Hz"]
}})JSON",
                                    width, height, scale, activeDpms ? "true" : "false", width, height, width, height);

    if (!includeDisabledOffMonitor)
        return "[" + first + "]";

    std::string second = R"JSON({
    "id": 1,
    "name": "DP-1",
    "description": "External Disabled",
    "make": "Dell",
    "model": "U2723QE",
    "serial": "ABC123",
    "width": 3840,
    "height": 2160,
    "physicalWidth": 600,
    "physicalHeight": 340,
    "refreshRate": 60.00000,
    "x": 1920,
    "y": 0,
    "activeWorkspace": { "address": "2", "id": 2, "type": "normal", "name": "2" },
    "specialWorkspace": { "address": "", "type": "", "name": "" },
    "reserved": [0, 0, 0, 0],
    "scale": 1.5,
    "transform": 0,
    "focused": false,
    "dpmsStatus": false,
    "vrr": false,
    "disabled": true,
    "currentFormat": "XRGB8888",
    "mirrorOf": "none",
    "availableModes": ["3840x2160@60.00Hz"]
})JSON";

    return "[" + first + "," + second + "]";
}

class FakeHyprlandIpcServer {
  public:
    explicit FakeHyprlandIpcServer(const std::string& runtimeDir, const std::string& sig) {
        sockDir_  = runtimeDir + "/hypr/" + sig;
        std::filesystem::create_directories(sockDir_);
        sock1Path_ = sockDir_ + "/.socket.sock";
        sock2Path_ = sockDir_ + "/.socket2.sock";

        listenFd1_ = createListenSocket(sock1Path_);
        listenFd2_ = createListenSocket(sock2Path_);
        running_   = true;
        thread_    = std::thread([this]() { loop(); });
    }

    ~FakeHyprlandIpcServer() {
        running_ = false;
        if (thread_.joinable())
            thread_.join();
        if (listenFd1_ >= 0)
            ::close(listenFd1_);
        if (listenFd2_ >= 0)
            ::close(listenFd2_);
        for (int fd : eventClients_)
            ::close(fd);
    }

    void setState(bool dpmsOn, bool rejectLuaDpms, bool includeDisabledOffMonitor = false) {
        std::lock_guard<std::mutex> lk(mtx_);
        dpmsOn_                    = dpmsOn;
        rejectLuaDpms_             = rejectLuaDpms;
        includeDisabledOffMonitor_ = includeDisabledOffMonitor;
        monitorsQueryCount_        = 0;
        dpmsCommands_.clear();
    }

    void setGeometry(int width, int height, double scale, bool xwaylandForceZeroScaling = true) {
        std::lock_guard<std::mutex> lk(mtx_);
        width_                    = width;
        height_                   = height;
        scale_                    = scale;
        xwaylandForceZeroScaling_ = xwaylandForceZeroScaling;
    }

    void emitHyprEvent(const std::string& line) {
        std::lock_guard<std::mutex> lk(mtx_);
        for (int fd : eventClients_) {
            ::send(fd, line.data(), line.size(), MSG_NOSIGNAL);
        }
    }

    bool dpmsOn() const {
        std::lock_guard<std::mutex> lk(mtx_);
        return dpmsOn_;
    }

    size_t monitorsQueryCount() const {
        std::lock_guard<std::mutex> lk(mtx_);
        return monitorsQueryCount_;
    }

    std::vector<std::string> dpmsCommands() const {
        std::lock_guard<std::mutex> lk(mtx_);
        return dpmsCommands_;
    }

  private:
    static int createListenSocket(const std::string& path) {
        ::unlink(path.c_str());
        int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || ::listen(fd, 16) != 0) {
            std::perror("FakeHyprlandIpcServer bind/listen");
            std::abort();
        }
        return fd;
    }

    void loop() {
        while (running_.load()) {
            pollfd pfds[2] = {
                {.fd = listenFd1_, .events = POLLIN, .revents = 0},
                {.fd = listenFd2_, .events = POLLIN, .revents = 0},
            };
            int r = ::poll(pfds, 2, 20);
            if (r <= 0)
                continue;

            if (pfds[1].revents & POLLIN) {
                int cfd = ::accept4(listenFd2_, nullptr, nullptr, SOCK_CLOEXEC);
                if (cfd >= 0) {
                    std::lock_guard<std::mutex> lk(mtx_);
                    eventClients_.push_back(cfd);
                }
            }

            if (pfds[0].revents & POLLIN) {
                int cfd = ::accept4(listenFd1_, nullptr, nullptr, SOCK_CLOEXEC);
                if (cfd >= 0) {
                    char    buf[1024]{};
                    ssize_t n = ::recv(cfd, buf, sizeof(buf) - 1, 0);
                    if (n > 0) {
                        std::string cmd(buf, static_cast<size_t>(n));
                        std::string reply = handleCommand(cmd);
                        ::send(cfd, reply.data(), reply.size(), MSG_NOSIGNAL);
                    }
                    ::close(cfd);
                }
            }
        }
    }

    std::string handleCommand(const std::string& cmd) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (cmd.find("getoption xwayland:force_zero_scaling") != std::string::npos) {
            return std::format(R"({{"option":"xwayland:force_zero_scaling","int":{},"set":true}})",
                               xwaylandForceZeroScaling_ ? 1 : 0);
        }
        if (cmd.find("monitors") != std::string::npos) {
            ++monitorsQueryCount_;
            return buildMonitorsJson(dpmsOn_, includeDisabledOffMonitor_, width_, height_, scale_);
        }
        if (cmd == "j/devices") {
            return R"({"keyboards":[{"main":true,"layout":"us"}]})";
        }
        if (cmd.find("dpms") != std::string::npos) {
            dpmsCommands_.push_back(cmd);
            if (cmd == "dispatch hl.dsp.dpms({ action = \"enable\" })") {
                if (rejectLuaDpms_) {
                    return "error: 3 Invalid dispatcher";
                }
                dpmsOn_ = true;
                return "ok";
            }
            if (cmd == "dispatch dpms on") {
                dpmsOn_ = true;
                return "ok";
            }
            return "error: unrecognized dpms command";
        }
        return "ok";
    }

    std::string              sockDir_;
    std::string              sock1Path_;
    std::string              sock2Path_;
    int                      listenFd1_ = -1;
    int                      listenFd2_ = -1;
    std::atomic<bool>        running_{false};
    std::thread              thread_;
    std::vector<int>         eventClients_;
    mutable std::mutex       mtx_;
    bool                     dpmsOn_                    = true;
    bool                     rejectLuaDpms_             = false;
    bool                     includeDisabledOffMonitor_ = false;
    int                      width_                     = 1920;
    int                      height_                    = 1080;
    double                   scale_                     = 1.0;
    bool                     xwaylandForceZeroScaling_  = true;
    size_t                   monitorsQueryCount_        = 0;
    std::vector<std::string> dpmsCommands_;
};

// Minimal fake org.freedesktop.impl.portal.desktop.hyprland on the isolated GTestDBus
// returning a real PipeWire source node_id so BridgeService tracks a real PipeWire node.
class FakePortalImpl {
  public:
    FakePortalImpl(const char* busAddr, uint32_t pwNodeId) : busAddr_(busAddr ? busAddr : ""), pwNodeId_(pwNodeId) {
        std::atomic<bool> ready{false};
        thread_ = std::thread([this, &ready]() {
            ctx_  = g_main_context_new();
            loop_ = g_main_loop_new(ctx_, FALSE);
            g_main_context_push_thread_default(ctx_);

            conn_ = g_dbus_connection_new_for_address_sync(
                busAddr_.c_str(),
                static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                                  G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
                nullptr, nullptr, nullptr);

            static const char* kPortalXml = R"XML(
<node>
  <interface name="org.freedesktop.impl.portal.ScreenCast">
    <method name="CreateSession">
      <arg name="handle" direction="in" type="o"/>
      <arg name="session_handle" direction="in" type="o"/>
      <arg name="app_id" direction="in" type="s"/>
      <arg name="options" direction="in" type="a{sv}"/>
      <arg name="response" direction="out" type="u"/>
      <arg name="results" direction="out" type="a{sv}"/>
    </method>
    <method name="SelectSources">
      <arg name="handle" direction="in" type="o"/>
      <arg name="session_handle" direction="in" type="o"/>
      <arg name="app_id" direction="in" type="s"/>
      <arg name="options" direction="in" type="a{sv}"/>
      <arg name="response" direction="out" type="u"/>
      <arg name="results" direction="out" type="a{sv}"/>
    </method>
    <method name="Start">
      <arg name="handle" direction="in" type="o"/>
      <arg name="session_handle" direction="in" type="o"/>
      <arg name="app_id" direction="in" type="s"/>
      <arg name="parent_window" direction="in" type="s"/>
      <arg name="options" direction="in" type="a{sv}"/>
      <arg name="response" direction="out" type="u"/>
      <arg name="results" direction="out" type="a{sv}"/>
    </method>
  </interface>
</node>)XML";

            nodeInfo_ = g_dbus_node_info_new_for_xml(kPortalXml, nullptr);
            static const GDBusInterfaceVTable kVTable = {
                .method_call  = &FakePortalImpl::onCall,
                .get_property = nullptr,
                .set_property = nullptr,
                .padding      = {nullptr},
            };
            regId_ = g_dbus_connection_register_object(conn_, "/org/freedesktop/portal/desktop",
                                                       nodeInfo_->interfaces[0], &kVTable, this, nullptr, nullptr);

            GVariant* res = g_dbus_connection_call_sync(
                conn_, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
                g_variant_new("(su)", "org.freedesktop.impl.portal.desktop.hyprland", 0x3u), G_VARIANT_TYPE("(u)"),
                G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
            if (res)
                g_variant_unref(res);

            ready.store(true);
            g_main_loop_run(loop_);

            if (conn_ && regId_ != 0)
                g_dbus_connection_unregister_object(conn_, regId_);
            if (nodeInfo_)
                g_dbus_node_info_unref(nodeInfo_);
            if (conn_) {
                g_dbus_connection_close_sync(conn_, nullptr, nullptr);
                g_object_unref(conn_);
            }
            g_main_context_pop_thread_default(ctx_);
            g_main_loop_unref(loop_);
            g_main_context_unref(ctx_);
        });

        while (!ready.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    ~FakePortalImpl() {
        if (loop_)
            g_main_loop_quit(loop_);
        if (ctx_)
            g_main_context_wakeup(ctx_);
        if (thread_.joinable())
            thread_.join();
    }

  private:
    static void onCall(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* method, GVariant*,
                       GDBusMethodInvocation* inv, gpointer userData) {
        auto* self = static_cast<FakePortalImpl*>(userData);
        GVariantBuilder results;
        g_variant_builder_init(&results, G_VARIANT_TYPE("a{sv}"));

        if (std::strcmp(method, "Start") == 0) {
            GVariantBuilder streams;
            g_variant_builder_init(&streams, G_VARIANT_TYPE("a(ua{sv})"));
            GVariantBuilder sprops;
            g_variant_builder_init(&sprops, G_VARIANT_TYPE("a{sv}"));
            g_variant_builder_add(&sprops, "{sv}", "size", g_variant_new("(ii)", 1920, 1080));
            g_variant_builder_add(&streams, "(ua{sv})", self->pwNodeId_, &sprops);
            g_variant_builder_add(&results, "{sv}", "streams", g_variant_builder_end(&streams));
        }

        g_dbus_method_invocation_return_value(inv, g_variant_new("(ua{sv})", 0u, &results));
    }

    std::string      busAddr_;
    GMainContext*    ctx_      = nullptr;
    GMainLoop*       loop_     = nullptr;
    std::thread      thread_;
    GDBusConnection* conn_     = nullptr;
    GDBusNodeInfo*   nodeInfo_ = nullptr;
    guint            regId_    = 0;
    uint32_t         pwNodeId_ = 0;
};

struct RealPwVideoHarness {
    pw_thread_loop* loop           = nullptr;
    pw_stream*      producer       = nullptr;
    pw_stream*      consumer       = nullptr;
    pw_stream*      cursorConsumer = nullptr;
    spa_hook        prodHook{};
    spa_hook        consHook{};
    std::atomic<uint32_t> nodeId{0};

    bool startProducer() {
        pw_init(nullptr, nullptr);
        loop = pw_thread_loop_new("uuyc-test-pw", nullptr);
        if (!loop || pw_thread_loop_start(loop) < 0)
            return false;

        pw_thread_loop_lock(loop);
        static pw_stream_events s_prodEvents{};
        s_prodEvents.version       = PW_VERSION_STREAM_EVENTS;
        s_prodEvents.state_changed = [](void* data, pw_stream_state, pw_stream_state state, const char*) {
            auto* h = static_cast<RealPwVideoHarness*>(data);
            if (state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING) {
                uint32_t id = pw_stream_get_node_id(h->producer);
                if (id != PW_ID_ANY && id != 0)
                    h->nodeId.store(id);
            }
            pw_thread_loop_signal(h->loop, false);
        };

        pw_properties* props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video",
                                                 PW_KEY_MEDIA_CATEGORY, "Source",
                                                 PW_KEY_MEDIA_CLASS, "Video/Source",
                                                 PW_KEY_NODE_NAME, "uuyc-bridge-test-video-source",
                                                 nullptr);
        producer = pw_stream_new_simple(pw_thread_loop_get_loop(loop), "uuyc-test-producer", props, &s_prodEvents, this);

        uint8_t            buf[512];
        spa_pod_builder    b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
        spa_video_info_raw info{};
        info.format    = SPA_VIDEO_FORMAT_BGRx;
        info.size      = {64, 64};
        info.framerate = {30, 1};
        const spa_pod* params[1] = {spa_format_video_raw_build(&b, SPA_PARAM_EnumFormat, &info)};

        pw_stream_connect(producer, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                          static_cast<pw_stream_flags>(PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS), params, 1);

        for (int i = 0; i < 30 && nodeId.load() == 0; ++i)
            pw_thread_loop_timed_wait(loop, 1);
        pw_thread_loop_unlock(loop);
        return nodeId.load() != 0;
    }

    bool connectConsumer() {
        if (!loop || nodeId.load() == 0)
            return false;
        pw_thread_loop_lock(loop);
        static pw_stream_events s_consEvents{};
        s_consEvents.version = PW_VERSION_STREAM_EVENTS;
        pw_properties* props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video",
                                                 PW_KEY_MEDIA_CATEGORY, "Capture",
                                                 nullptr);
        consumer = pw_stream_new_simple(pw_thread_loop_get_loop(loop), "uuyc-test-consumer", props, &s_consEvents, this);

        uint8_t            buf[512];
        spa_pod_builder    b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
        spa_video_info_raw info{};
        info.format    = SPA_VIDEO_FORMAT_BGRx;
        info.size      = {64, 64};
        info.framerate = {30, 1};
        const spa_pod* params[1] = {spa_format_video_raw_build(&b, SPA_PARAM_EnumFormat, &info)};

        int rc = pw_stream_connect(consumer, PW_DIRECTION_INPUT, nodeId.load(),
                                   static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
                                   params, 1);
        pw_thread_loop_unlock(loop);
        return rc == 0;
    }

    void disconnectConsumer() {
        if (!loop || !consumer)
            return;
        pw_thread_loop_lock(loop);
        pw_stream_destroy(consumer);
        consumer = nullptr;
        pw_thread_loop_unlock(loop);
    }

    bool connectPassiveCursorConsumer() {
        if (!loop || nodeId.load() == 0)
            return false;
        pw_thread_loop_lock(loop);
        static pw_stream_events s_curEvents{};
        s_curEvents.version  = PW_VERSION_STREAM_EVENTS;
        pw_properties* props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video",
                                                 PW_KEY_MEDIA_CATEGORY, "Capture",
                                                 PW_KEY_MEDIA_CLASS, "Stream/Input/Video",
                                                 PW_KEY_MEDIA_ROLE, "Screen",
                                                 PW_KEY_MEDIA_NAME, "nrd-wayland-cursor",
                                                 PW_KEY_NODE_NAME, "uuyc_server",
                                                 nullptr);
        cursorConsumer = pw_stream_new_simple(pw_thread_loop_get_loop(loop), "nrd-wayland-cursor", props, &s_curEvents, this);

        uint8_t            buf[512];
        spa_pod_builder    b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
        spa_video_info_raw info{};
        info.format              = SPA_VIDEO_FORMAT_BGRx;
        info.size                = {64, 64};
        info.framerate           = {30, 1};
        const spa_pod* params[1] = {spa_format_video_raw_build(&b, SPA_PARAM_EnumFormat, &info)};

        int rc = pw_stream_connect(cursorConsumer, PW_DIRECTION_INPUT, nodeId.load(),
                                   static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
                                   params, 1);
        pw_thread_loop_unlock(loop);
        return rc == 0;
    }

    void disconnectPassiveCursorConsumer() {
        if (!loop || !cursorConsumer)
            return;
        pw_thread_loop_lock(loop);
        pw_stream_destroy(cursorConsumer);
        cursorConsumer = nullptr;
        pw_thread_loop_unlock(loop);
    }

    ~RealPwVideoHarness() {
        if (loop) {
            pw_thread_loop_lock(loop);
            if (consumer) {
                pw_stream_destroy(consumer);
                consumer = nullptr;
            }
            if (cursorConsumer) {
                pw_stream_destroy(cursorConsumer);
                cursorConsumer = nullptr;
            }
            if (producer) {
                pw_stream_destroy(producer);
                producer = nullptr;
            }
            pw_thread_loop_unlock(loop);
            pw_thread_loop_stop(loop);
            pw_thread_loop_destroy(loop);
            loop = nullptr;
        }
    }
};

GVariant* callGetCurrentState(GDBusConnection* bus) {
    GError* err = nullptr;
    return g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig",
        "org.gnome.Mutter.DisplayConfig", "GetCurrentState", nullptr,
        G_VARIANT_TYPE("(ua((ssss)a(siiddada{sv})a{sv})a(iiduba(ssss)a{sv})a{sv})"),
        G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
}

} // namespace

int main() {
    // Preserve PipeWire socket location before pointing XDG_RUNTIME_DIR at an isolated test directory.
    const char* origRuntime = std::getenv("XDG_RUNTIME_DIR");
    std::string pwRuntime   = (origRuntime && *origRuntime) ? origRuntime : std::format("/run/user/{}", ::geteuid());
    ::setenv("PIPEWIRE_RUNTIME_DIR", pwRuntime.c_str(), 1);

    char tmpTemplate[] = "/tmp/uuyc-bridge-test-XXXXXX";
    char* tmpDirC      = ::mkdtemp(tmpTemplate);
    if (!tmpDirC) {
        std::perror("mkdtemp");
        return 1;
    }
    GTestDBus* testBus = g_test_dbus_new(G_TEST_DBUS_NONE);
    g_test_dbus_up(testBus);

    // g_test_dbus_up() overrides XDG_RUNTIME_DIR; set our isolated Hyprland runtime dir after it.
    std::string tmpRuntime = tmpDirC;
    std::string testSig    = "test_instance_sig";
    ::setenv("XDG_RUNTIME_DIR", tmpRuntime.c_str(), 1);
    ::setenv("HYPRLAND_INSTANCE_SIGNATURE", testSig.c_str(), 1);
    ::setenv("WAYLAND_DISPLAY", "/nonexistent-wayland-socket", 1);

    FakeHyprlandIpcServer fakeHypr(tmpRuntime, testSig);

    RealPwVideoHarness pwHarness;
    if (!pwHarness.startProducer()) {
        std::fprintf(stderr, "Failed to create real PipeWire test video source node\n");
        g_test_dbus_down(testBus);
        g_object_unref(testBus);
        std::filesystem::remove_all(tmpRuntime);
        return 1;
    }

    GDBusConnection* bus = g_dbus_connection_new_for_address_sync(
        g_test_dbus_get_bus_address(testBus),
        static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                          G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
        nullptr, nullptr, nullptr);
    auto fakePortal = std::make_unique<FakePortalImpl>(g_test_dbus_get_bus_address(testBus), pwHarness.nodeId.load());

    auto& svc = uuyc_bridge::BridgeService::instance();
    svc.start();

    // Wait for BridgeService to own DisplayConfig on the private test bus
    for (int i = 0; i < 50; ++i) {
        GVariant* probe = callGetCurrentState(bus);
        if (probe) {
            g_variant_unref(probe);
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    int failures = 0;
    auto check   = [&](bool cond, const char* name, const std::string& detail) {
        if (cond) {
            std::printf("[PASS] %s\n", name);
        } else {
            std::fprintf(stderr, "[FAIL] %s: %s\n", name, detail.c_str());
            ++failures;
        }
    };

    // Test 1: GetCurrentState wakes DPMS on Hyprland 0.57+ Lua dispatcher when active monitor is dpmsStatus=false
    {
        fakeHypr.setState(/*dpmsOn=*/false, /*rejectLuaDpms=*/false);
        GVariant* res = callGetCurrentState(bus);
        if (res)
            g_variant_unref(res);
        auto cmds = fakeHypr.dpmsCommands();
        check(fakeHypr.dpmsOn() && cmds.size() == 1 && cmds[0] == "dispatch hl.dsp.dpms({ action = \"enable\" })",
              "testGetCurrentStateWakesDpmsOnLuaHyprland",
              std::format("dpmsOn={} cmdCount={}", fakeHypr.dpmsOn(), cmds.size()));
    }

    // Test 2: GetCurrentState falls back to legacy `dispatch dpms on` when Lua dispatcher errors
    {
        fakeHypr.setState(/*dpmsOn=*/false, /*rejectLuaDpms=*/true);
        GVariant* res = callGetCurrentState(bus);
        if (res)
            g_variant_unref(res);
        auto cmds = fakeHypr.dpmsCommands();
        check(fakeHypr.dpmsOn() && cmds.size() == 2 && cmds[1] == "dispatch dpms on",
              "testGetCurrentStateFallsBackToLegacyDpmsOn",
              std::format("dpmsOn={} cmdCount={}", fakeHypr.dpmsOn(), cmds.size()));
    }

    // Test 3: GetCurrentState does NOT dispatch DPMS when all active monitors are already awake (even if a disabled monitor has dpmsStatus=false)
    {
        fakeHypr.setState(/*dpmsOn=*/true, /*rejectLuaDpms=*/false, /*includeDisabledOffMonitor=*/true);
        GVariant* res = callGetCurrentState(bus);
        if (res)
            g_variant_unref(res);
        auto cmds = fakeHypr.dpmsCommands();
        check(fakeHypr.monitorsQueryCount() >= 1 && fakeHypr.dpmsOn() && cmds.empty(),
              "testGetCurrentStateSkipsDispatchWhenAlreadyAwake",
              std::format("queries={} cmdCount={}", fakeHypr.monitorsQueryCount(), cmds.size()));
    }

    // Establish persistent RemoteDesktop + ScreenCast session (exact lifecycle of uuyc_server)
    GVariant* rdRes = g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.RemoteDesktop", "/org/gnome/Mutter/RemoteDesktop",
        "org.gnome.Mutter.RemoteDesktop", "CreateSession", nullptr, G_VARIANT_TYPE("(o)"),
        G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
    const char* rdPathC = nullptr;
    g_variant_get(rdRes, "(&o)", &rdPathC);
    std::string rdPath = rdPathC;
    g_variant_unref(rdRes);

    GVariant* sidRes = g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.RemoteDesktop", rdPath.c_str(),
        "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", "org.gnome.Mutter.RemoteDesktop.Session", "SessionId"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
    GVariant* sidV = nullptr;
    g_variant_get(sidRes, "(v)", &sidV);
    std::string rdSid = g_variant_get_string(sidV, nullptr);
    g_variant_unref(sidV);
    g_variant_unref(sidRes);

    GVariantBuilder scOpts;
    g_variant_builder_init(&scOpts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&scOpts, "{sv}", "remote-desktop-session-id", g_variant_new_string(rdSid.c_str()));
    GVariant* scRes = g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.ScreenCast", "/org/gnome/Mutter/ScreenCast",
        "org.gnome.Mutter.ScreenCast", "CreateSession",
        g_variant_new("(a{sv})", &scOpts), G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
    const char* scPathC = nullptr;
    g_variant_get(scRes, "(&o)", &scPathC);
    std::string scPath = scPathC;
    g_variant_unref(scRes);

    GVariantBuilder recOpts;
    g_variant_builder_init(&recOpts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&recOpts, "{sv}", "cursor-mode", g_variant_new_uint32(2));
    GVariant* stRes = g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.ScreenCast", scPath.c_str(),
        "org.gnome.Mutter.ScreenCast.Session", "RecordMonitor",
        g_variant_new("(sa{sv})", "eDP-1", &recOpts), G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
    const char* stPathC = nullptr;
    g_variant_get(stRes, "(&o)", &stPathC);
    std::string stPath = stPathC ? stPathC : "";
    g_variant_unref(stRes);

    GError*   startErr = nullptr;
    GVariant* startRes = g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.RemoteDesktop", rdPath.c_str(),
        "org.gnome.Mutter.RemoteDesktop.Session", "Start", nullptr, G_VARIANT_TYPE("()"),
        G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &startErr);
    check(startRes != nullptr, "testPortalSessionStartSucceeded",
          startErr ? startErr->message : "null reply");
    if (startErr)
        g_error_free(startErr);
    if (startRes)
        g_variant_unref(startRes);

    // Test 4: Remote input wakes DPMS when Omarchy's 5s lock blanker turns DPMS off mid-session
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        fakeHypr.setState(/*dpmsOn=*/false, /*rejectLuaDpms=*/false);
        GVariant* keyRes = g_dbus_connection_call_sync(
            bus, "org.gnome.Mutter.RemoteDesktop", rdPath.c_str(),
            "org.gnome.Mutter.RemoteDesktop.Session", "NotifyKeyboardKeycode",
            g_variant_new("(ub)", 28u, TRUE), G_VARIANT_TYPE("()"),
            G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
        if (keyRes)
            g_variant_unref(keyRes);
        auto cmds = fakeHypr.dpmsCommands();
        check(fakeHypr.dpmsOn() && !cmds.empty(),
              "testRemoteInputWakesDpmsMidSession",
              std::format("dpmsOn={} cmdCount={}", fakeHypr.dpmsOn(), cmds.size()));
    }

    // Test 5: Connecting a PipeWire consumer directly to the persistent portal node (without any new D-Bus call) wakes DPMS
    {
        fakeHypr.setState(/*dpmsOn=*/false, /*rejectLuaDpms=*/false);
        bool connected = pwHarness.connectConsumer();
        for (int i = 0; i < 40 && !fakeHypr.dpmsOn(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        auto cmds = fakeHypr.dpmsCommands();
        check(connected && fakeHypr.dpmsOn() && !cmds.empty(),
              "testPipeWireNodeRunningWakesDpmsWithoutNewDbusCall",
              std::format("connected={} dpmsOn={} cmdCount={}", connected, fakeHypr.dpmsOn(), cmds.size()));
        pwHarness.disconnectConsumer();
    }

    // Helper replicating uuyc_server MutterDesktopAccess::refreshStreamGeometry (0x2bcfb0)
    auto queryEffectiveTargetGeometry = [&](int32_t& outW, int32_t& outH, double& outScale, uint32_t& outLayoutMode) -> bool {
        GVariant* disp = callGetCurrentState(bus);
        if (!disp)
            return false;
        GVariant* logicalArr = g_variant_get_child_value(disp, 2);
        GVariant* dispProps  = g_variant_get_child_value(disp, 3);
        uint32_t  layoutMode = 0;
        g_variant_lookup(dispProps, "layout-mode", "u", &layoutMode);
        double logicalScale = 1.0;
        if (g_variant_n_children(logicalArr) > 0) {
            GVariant* firstLogical = g_variant_get_child_value(logicalArr, 0);
            GVariant* scaleV       = g_variant_get_child_value(firstLogical, 2);
            logicalScale           = g_variant_get_double(scaleV);
            g_variant_unref(scaleV);
            g_variant_unref(firstLogical);
        }
        g_variant_unref(dispProps);
        g_variant_unref(logicalArr);
        g_variant_unref(disp);

        GVariant* paramReply = g_dbus_connection_call_sync(
            bus, "org.gnome.Mutter.ScreenCast", stPath.c_str(),
            "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", "org.gnome.Mutter.ScreenCast.Stream", "Parameters"),
            G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
        if (!paramReply)
            return false;
        GVariant* paramDict = nullptr;
        g_variant_get(paramReply, "(v)", &paramDict);
        int32_t streamW = 0, streamH = 0;
        g_variant_lookup(paramDict, "size", "(ii)", &streamW, &streamH);
        g_variant_unref(paramDict);
        g_variant_unref(paramReply);

        double effScale = (layoutMode == 1) ? logicalScale : 1.0;
        outW            = static_cast<int32_t>(std::lround(static_cast<double>(streamW) * effScale));
        outH            = static_cast<int32_t>(std::lround(static_cast<double>(streamH) * effScale));
        outScale        = logicalScale;
        outLayoutMode   = layoutMode;
        return true;
    };

    // Test 5b: Dynamic fractional scaling (1.0 -> 1.25 -> 1366x768@1.5 -> scaled XWayland) matches XWayland ScreenInfo
    {
        fakeHypr.setGeometry(1920, 1080, 1.25, /*xwaylandForceZeroScaling=*/true);
        fakeHypr.emitHyprEvent("configreloaded>>\n");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        int32_t  tw = 0, th = 0;
        double   sc = 0.0;
        uint32_t lm = 0;
        bool     ok = queryEffectiveTargetGeometry(tw, th, sc, lm);
        check(ok && tw == 1920 && th == 1080 && std::abs(sc - 1.25) < 0.01,
              "testFractionalScale125MatchesUnscaledXWaylandGeometry",
              std::format("ok={} target={}x{} scale={} layoutMode={}", ok, tw, th, sc, lm));

        fakeHypr.setGeometry(1366, 768, 1.5, /*xwaylandForceZeroScaling=*/true);
        fakeHypr.emitHyprEvent("configreloaded>>\n");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        ok = queryEffectiveTargetGeometry(tw, th, sc, lm);
        check(ok && tw == 1366 && th == 768 && std::abs(sc - 1.5) < 0.01,
              "testFractionalScaleNonDivisible1366x768At15ExactMatch",
              std::format("ok={} target={}x{} scale={} layoutMode={}", ok, tw, th, sc, lm));

        fakeHypr.setGeometry(1920, 1080, 1.25, /*xwaylandForceZeroScaling=*/false);
        fakeHypr.emitHyprEvent("configreloaded>>\n");
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        ok = queryEffectiveTargetGeometry(tw, th, sc, lm);
        check(ok && tw == 1536 && th == 864 && std::abs(sc - 1.25) < 0.01,
              "testFractionalScale125MatchesScaledXWaylandGeometry",
              std::format("ok={} target={}x{} scale={} layoutMode={}", ok, tw, th, sc, lm));

        fakeHypr.setGeometry(1920, 1080, 1.0, /*xwaylandForceZeroScaling=*/true);
        fakeHypr.emitHyprEvent("configreloaded>>\n");

        // Verify pointer mapping from physical stream coordinates [0..1920)x[0..1080) to logical [0..1536)x[0..864)
        double lw = 0.0, lh = 0.0, lx = 0.0, ly = 0.0;
        uuyc_bridge::mapStreamCoordsToLogical(960.0, 540.0, 1920, 1080, 1.25, 0, true, lw, lh, lx, ly);
        check(std::abs(lw - 1536.0) < 0.01 && std::abs(lh - 864.0) < 0.01 &&
                  std::abs(lx - 768.0) < 0.01 && std::abs(ly - 432.0) < 0.01,
              "testFractionalScalePointerMappingPhysicalToLogical",
              std::format("logical={}x{} mapped=({},{})", lw, lh, lx, ly));
    }

    // Test 5c: Persistent passive nrd-wayland-cursor stream must NOT keep DPMS awake when idle,
    //          AND must NOT prevent real video consumers from waking DPMS (or recovering from 5s lock blanker)
    {
        bool cursorConnected = pwHarness.connectPassiveCursorConsumer();
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        fakeHypr.setState(/*dpmsOn=*/false, /*rejectLuaDpms=*/false);

        // Wait past the 2s keep-awake interval: passive nrd-wayland-cursor alone must allow DPMS to stay off
        std::this_thread::sleep_for(std::chrono::milliseconds(2300));
        check(cursorConnected && !fakeHypr.dpmsOn(),
              "testPassiveCursorStreamAllowsIdleDpmsOff",
              std::format("cursorConnected={} dpmsOn={} cmds={}", cursorConnected, fakeHypr.dpmsOn(),
                          fakeHypr.dpmsCommands().size()));

        // Now connect real video consumer while nrd-wayland-cursor is ALREADY holding the producer node RUNNING
        fakeHypr.setState(/*dpmsOn=*/false, /*rejectLuaDpms=*/false);
        bool videoConnected = pwHarness.connectConsumer();
        for (int i = 0; i < 40 && !fakeHypr.dpmsOn(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        check(videoConnected && fakeHypr.dpmsOn(),
              "testRealVideoConsumerWakesDpmsWhileCursorStreamAlreadyRunning",
              std::format("videoConnected={} dpmsOn={} cmds={}", videoConnected, fakeHypr.dpmsOn(),
                          fakeHypr.dpmsCommands().size()));

        // Simulate Omarchy's 5s lock-screen idle monitor firing dpms>>0 mid-stream: should wake immediately (<500ms)
        fakeHypr.setState(/*dpmsOn=*/false, /*rejectLuaDpms=*/false);
        fakeHypr.emitHyprEvent("dpms>>0,eDP-1\n");
        for (int i = 0; i < 15 && !fakeHypr.dpmsOn(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
        }
        check(fakeHypr.dpmsOn(),
              "testLockScreenDpmsBlankRewakesImmediatelyDuringActiveVideoStream",
              std::format("dpmsOn={} cmds={}", fakeHypr.dpmsOn(), fakeHypr.dpmsCommands().size()));

        // Disconnect real video consumer while keeping nrd-wayland-cursor attached: DPMS must be allowed to sleep again
        pwHarness.disconnectConsumer();
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        fakeHypr.setState(/*dpmsOn=*/false, /*rejectLuaDpms=*/false);
        std::this_thread::sleep_for(std::chrono::milliseconds(2300));
        check(!fakeHypr.dpmsOn(),
              "testDpmsAllowedToSleepAfterVideoConsumerDisconnectsWithCursorRemaining",
              std::format("dpmsOn={} cmds={}", fakeHypr.dpmsOn(), fakeHypr.dpmsCommands().size()));

        pwHarness.disconnectPassiveCursorConsumer();
    }

    svc.stop();

    // Test 6: Verify BridgeService survives full stop -> start -> GetCurrentState DPMS wake -> stop reload cycles cleanly
    {
        bool reloadOk = true;
        for (int cycle = 0; cycle < 2; ++cycle) {
            svc.start();
            fakeHypr.setState(/*dpmsOn=*/false, /*rejectLuaDpms=*/false);
            GVariant* probe = nullptr;
            for (int i = 0; i < 40 && !probe; ++i) {
                probe = callGetCurrentState(bus);
                if (!probe)
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (!probe || !fakeHypr.dpmsOn())
                reloadOk = false;
            if (probe)
                g_variant_unref(probe);
            svc.stop();
        }
        check(reloadOk, "testBridgeRestartCycles", "BridgeService stop/start reload cycle failed");
    }

    fakePortal.reset();
    g_dbus_connection_close_sync(bus, nullptr, nullptr);
    g_object_unref(bus);
    g_test_dbus_down(testBus);
    g_object_unref(testBus);
    std::filesystem::remove_all(tmpRuntime);

    return failures == 0 ? 0 : 1;
}
