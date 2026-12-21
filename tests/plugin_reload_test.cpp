#include "hypr_monitors.hpp"
#include "mini_json.hpp"

#include <dlfcn.h>
#include <gio/gio.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <thread>
#include <vector>

// Minimal host stubs for inline global initializers pulled in by <hyprland/src/plugins/PluginAPI.hpp>
// so the actual production uuyc-hyprland-bridge.so can be dlopen(RTLD_NOW)'d in an isolated test host
// matching /usr/bin/Hyprland (which links libgio/libgobject/libglib, not json-glib or libpipewire).
class CHyprColor {
  public:
    CHyprColor(float, float, float, float);
};
CHyprColor::CHyprColor(float, float, float, float) {}

namespace Log {
class CLogger {
  public:
    CLogger();
};
CLogger::CLogger() {}
} // namespace Log

namespace Hyprutils::CLI {
class CLogger {
  public:
    ~CLogger();
};
CLogger::~CLogger() {}
} // namespace Hyprutils::CLI

namespace {

struct PluginDesc {
    std::string name;
    std::string description;
    std::string author;
    std::string version;
};

using PluginInitFn = PluginDesc (*)(void*);
using PluginExitFn = void (*)();

std::string buildMonitorsPayload() {
    return R"JSON([
  {
    "id": 0,
    "name": "eDP-1",
    "description": "BOE \"0x07B6\" \\ Builtin",
    "make": "BOE",
    "model": "0x07B6",
    "serial": "",
    "width": 1920,
    "height": 1080,
    "physicalWidth": 380,
    "physicalHeight": 210,
    "refreshRate": 144.00000,
    "x": -1920,
    "y": 0,
    "activeWorkspace": { "address": "0x1", "id": 1, "type": "normal", "name": "1" },
    "specialWorkspace": { "address": "", "type": "", "name": "" },
    "reserved": [0, 26, 0, 0],
    "scale": 1.25,
    "transform": 0,
    "focused": true,
    "dpmsStatus": true,
    "vrr": false,
    "disabled": false,
    "availableModes": ["1920x1080@144.00Hz", "1920x1080@60.00Hz"]
  },
  {
    "id": 1,
    "name": "DP-2",
    "description": "Disabled Monitor",
    "make": "Dell",
    "model": "U2723QE",
    "serial": "SN123",
    "width": 3840,
    "height": 2160,
    "refreshRate": 60.0,
    "x": 0,
    "y": 0,
    "scale": 1.5,
    "transform": 0,
    "focused": false,
    "dpmsStatus": false,
    "disabled": true,
    "availableModes": ["3840x2160@60.00Hz"]
  }
])JSON";
}

std::string buildDevicesPayload() {
    return R"JSON({
  "mice": [],
  "keyboards": [
    {
      "address": "0x111",
      "name": "secondary-kb",
      "layout": "de",
      "main": false
    },
    {
      "address": "0x222",
      "name": "at-translated-set-2-keyboard",
      "layout": "fr,us",
      "main": true
    }
  ]
})JSON";
}

class FakeHyprSocket {
  public:
    explicit FakeHyprSocket(const std::string& runtimeDir, const std::string& sig) {
        dir_ = std::format("{}/hypr/{}", runtimeDir, sig);
        std::filesystem::create_directories(dir_);
        cmdPath_ = dir_ + "/.socket.sock";
        evtPath_ = dir_ + "/.socket2.sock";

        cmdFd_ = createListenSocket(cmdPath_);
        evtFd_ = createListenSocket(evtPath_);
        running_.store(true);
        worker_ = std::thread([this]() { loop(); });
    }

    ~FakeHyprSocket() {
        running_.store(false);
        if (worker_.joinable())
            worker_.join();
        if (cmdFd_ >= 0)
            ::close(cmdFd_);
        if (evtFd_ >= 0)
            ::close(evtFd_);
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    int monitorsQueries() const {
        return monitorsQueries_.load();
    }

  private:
    static int createListenSocket(const std::string& path) {
        ::unlink(path.c_str());
        int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 || ::listen(fd, 16) < 0) {
            ::close(fd);
            return -1;
        }
        return fd;
    }

    void loop() {
        std::vector<int> evtClients;
        while (running_.load()) {
            pollfd pfds[2] = {
                {.fd = cmdFd_, .events = POLLIN, .revents = 0},
                {.fd = evtFd_, .events = POLLIN, .revents = 0},
            };
            int r = ::poll(pfds, 2, 20);
            if (r <= 0)
                continue;

            if (pfds[1].revents & POLLIN) {
                int c = ::accept4(evtFd_, nullptr, nullptr, SOCK_CLOEXEC);
                if (c >= 0)
                    evtClients.push_back(c);
            }
            if (pfds[0].revents & POLLIN) {
                int c = ::accept4(cmdFd_, nullptr, nullptr, SOCK_CLOEXEC);
                if (c >= 0) {
                    char    buf[512]{};
                    ssize_t n = ::recv(c, buf, sizeof(buf) - 1, 0);
                    std::string req = (n > 0) ? std::string(buf, static_cast<size_t>(n)) : std::string();
                    std::string resp = "ok";
                    if (req.find("j/monitors") != std::string::npos) {
                        ++monitorsQueries_;
                        resp = buildMonitorsPayload();
                    } else if (req.find("j/devices") != std::string::npos) {
                        resp = buildDevicesPayload();
                    }
                    ::send(c, resp.data(), resp.size(), MSG_NOSIGNAL);
                    ::close(c);
                }
            }
        }
        for (int c : evtClients)
            ::close(c);
    }

    std::string       dir_;
    std::string       cmdPath_;
    std::string       evtPath_;
    int               cmdFd_ = -1;
    int               evtFd_ = -1;
    std::atomic<bool> running_{false};
    std::atomic<int>  monitorsQueries_{0};
    std::thread       worker_;
};

void onAlarmTimeout(int) {
    const char msg[] = "FAIL: plugin_reload_test timed out (deadlocked during plugin reload)!\n";
    (void)::write(STDERR_FILENO, msg, sizeof(msg) - 1);
    _exit(124);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s </path/to/uuyc-hyprland-bridge.so>\n", argv[0]);
        return 2;
    }
    const char* pluginPath = argv[1];

    ::signal(SIGALRM, onAlarmTimeout);
    ::alarm(8);

    // Ensure GObject type system is initialized in the host process before dlopen(), just like Hyprland.
    GObject* dummyObj = static_cast<GObject*>(g_object_new(G_TYPE_OBJECT, nullptr));
    g_object_unref(dummyObj);

    GTestDBus* testBus = g_test_dbus_new(G_TEST_DBUS_NONE);
    g_test_dbus_up(testBus);

    std::string tmpRuntime = std::format("/tmp/uuyc-reload-test-{}", ::getpid());
    std::filesystem::create_directories(tmpRuntime);
    ::setenv("XDG_RUNTIME_DIR", tmpRuntime.c_str(), 1);
    ::setenv("HYPRLAND_INSTANCE_SIGNATURE", "reload_sig", 1);

    {
        // Unit-check RFC 8259 parser edge cases (UTF-16 surrogate pairs, escapes, numbers, rejection of invalid JSON)
        auto okVal = uuyc_bridge::mini_json::parse(
            R"({"str":"hello \"world\" \u4E2D\u6587 \uD83D\uDE80","neg":-42.5e1,"b":true,"n":null,"arr":[1,2]})");
        if (!okVal || !okVal->isObject()) {
            std::fprintf(stderr, "mini_json failed valid payload\n");
            return 1;
        }
        if (okVal->find("str")->asString() != "hello \"world\" 中文 🚀" ||
            okVal->find("neg")->asInt() != -425 ||
            !okVal->find("b")->asBool() ||
            !okVal->find("n")->isNull()) {
            std::fprintf(stderr, "mini_json decoded wrong values\n");
            return 1;
        }
        if (uuyc_bridge::mini_json::parse(R"({"unterminated": "abc)") ||
            uuyc_bridge::mini_json::parse(R"([1, 2,])") ||
            uuyc_bridge::mini_json::parse(std::string(80, '[') + std::string(80, ']'))) {
            std::fprintf(stderr, "mini_json accepted malformed or over-deep JSON\n");
            return 1;
        }

        FakeHyprSocket fakeHypr(tmpRuntime, "reload_sig");

        if (uuyc_bridge::queryActiveXkbLayout() != "fr") {
            std::fprintf(stderr, "queryActiveXkbLayout expected 'fr', got '%s'\n",
                         uuyc_bridge::queryActiveXkbLayout().c_str());
            return 1;
        }

        GError*          err = nullptr;
        GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
        if (!bus) {
            std::fprintf(stderr, "Failed to connect test session bus: %s\n", err ? err->message : "unknown");
            return 1;
        }

        for (int cycle = 1; cycle <= 5; ++cycle) {
            std::printf("=== Reload cycle %d ===\n", cycle);
            std::fflush(stdout);

            void* handle = ::dlopen(pluginPath, RTLD_NOW | RTLD_LOCAL);
            if (!handle) {
                std::fprintf(stderr, "dlopen failed on cycle %d: %s\n", cycle, ::dlerror());
                return 1;
            }

            auto initFn = reinterpret_cast<PluginInitFn>(::dlsym(handle, "pluginInit"));
            auto exitFn = reinterpret_cast<PluginExitFn>(::dlsym(handle, "pluginExit"));
            if (!initFn || !exitFn) {
                std::fprintf(stderr, "Missing PLUGIN_INIT/PLUGIN_EXIT symbols\n");
                ::dlclose(handle);
                return 1;
            }

            PluginDesc desc = initFn(nullptr);
            if (desc.name != "uuyc-hyprland-bridge") {
                std::fprintf(stderr, "Unexpected plugin name: %s\n", desc.name.c_str());
                exitFn();
                ::dlclose(handle);
                return 1;
            }

            // Wait until org.gnome.Mutter.DisplayConfig has an owner on the bus
            bool owned = false;
            for (int attempt = 0; attempt < 100; ++attempt) {
                GError*   nameErr = nullptr;
                GVariant* ownerRes = g_dbus_connection_call_sync(
                    bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                    "NameHasOwner", g_variant_new("(s)", "org.gnome.Mutter.DisplayConfig"),
                    G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, 500, nullptr, &nameErr);
                if (ownerRes) {
                    gboolean has = FALSE;
                    g_variant_get(ownerRes, "(b)", &has);
                    g_variant_unref(ownerRes);
                    if (has) {
                        owned = true;
                        break;
                    }
                }
                if (nameErr)
                    g_error_free(nameErr);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (!owned) {
                std::fprintf(stderr, "DisplayConfig bus name never acquired on cycle %d\n", cycle);
                exitFn();
                ::dlclose(handle);
                return 1;
            }

            int beforeQueries = fakeHypr.monitorsQueries();

            // Call GetCurrentState twice per cycle to exercise real JSON parsing (not fallback!)
            for (int callIdx = 0; callIdx < 2; ++callIdx) {
                GError*   callErr = nullptr;
                GVariant* state   = g_dbus_connection_call_sync(
                    bus, "org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig",
                    "org.gnome.Mutter.DisplayConfig", "GetCurrentState", nullptr,
                    G_VARIANT_TYPE("(ua((ssss)a(siiddada{sv})a{sv})a(iiduba(ssss)a{sv})a{sv})"),
                    G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, &callErr);
                if (!state) {
                    std::fprintf(stderr, "GetCurrentState failed on cycle %d call %d: %s\n",
                                 cycle, callIdx, callErr ? callErr->message : "unknown");
                    if (callErr)
                        g_error_free(callErr);
                    exitFn();
                    ::dlclose(handle);
                    return 1;
                }

                // Verify live monitor metadata was parsed (not fallback "Generic" / "Default Display")
                GVariant* monitors = g_variant_get_child_value(state, 1);
                if (g_variant_n_children(monitors) != 1) {
                    std::fprintf(stderr, "Expected 1 enabled monitor, got %zu\n", g_variant_n_children(monitors));
                    return 1;
                }
                GVariant* mon0     = g_variant_get_child_value(monitors, 0);
                GVariant* idTuple  = g_variant_get_child_value(mon0, 0);
                GVariant* monProps = g_variant_get_child_value(mon0, 2);

                const char* connector = nullptr;
                const char* vendor    = nullptr;
                const char* product   = nullptr;
                const char* serial    = nullptr;
                g_variant_get(idTuple, "(&s&s&s&s)", &connector, &vendor, &product, &serial);

                const char* dispName = nullptr;
                g_variant_lookup(monProps, "display-name", "&s", &dispName);

                if (std::strcmp(vendor, "BOE") != 0 || std::strcmp(product, "0x07B6") != 0 ||
                    !dispName || std::strcmp(dispName, "BOE \"0x07B6\" \\ Builtin") != 0) {
                    std::fprintf(stderr,
                                 "Cycle %d parsed wrong monitor data (fallback used?): vendor=%s product=%s dispName=%s\n",
                                 cycle, vendor, product, dispName ? dispName : "(null)");
                    return 1;
                }

                g_variant_unref(monProps);
                g_variant_unref(idTuple);
                g_variant_unref(mon0);
                g_variant_unref(monitors);
                g_variant_unref(state);
            }

            if (fakeHypr.monitorsQueries() <= beforeQueries) {
                std::fprintf(stderr, "Expected j/monitors IPC query during cycle %d\n", cycle);
                return 1;
            }

            exitFn();
            if (::dlclose(handle) != 0) {
                std::fprintf(stderr, "dlclose failed on cycle %d: %s\n", cycle, ::dlerror());
                return 1;
            }
        }

        // Rapid back-to-back load/unload stress test (0ms..4ms delay) to catch GMainLoop start/stop races
        void* rapidHandle = ::dlopen(pluginPath, RTLD_NOW | RTLD_LOCAL);
        if (!rapidHandle) {
            std::fprintf(stderr, "dlopen failed for rapid test: %s\n", ::dlerror());
            return 1;
        }
        auto rapidInit = reinterpret_cast<PluginInitFn>(::dlsym(rapidHandle, "pluginInit"));
        auto rapidExit = reinterpret_cast<PluginExitFn>(::dlsym(rapidHandle, "pluginExit"));
        for (int i = 0; i < 15; ++i) {
            rapidInit(nullptr);
            if (i % 3 == 1)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            else if (i % 3 == 2)
                std::this_thread::sleep_for(std::chrono::milliseconds(3));
            rapidExit();
        }
        ::dlclose(rapidHandle);

        g_dbus_connection_close_sync(bus, nullptr, nullptr);
        g_object_unref(bus);
    }

    g_test_dbus_down(testBus);
    g_object_unref(testBus);

    std::error_code ec;
    std::filesystem::remove_all(tmpRuntime, ec);
    ::alarm(0);
    std::printf("All 5 dlopen/dlclose plugin reload cycles PASSED!\n");
    return 0;
}
