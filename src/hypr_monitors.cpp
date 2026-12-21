#include "hypr_monitors.hpp"

#include <json-glib/json-glib.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace uuyc_bridge {

namespace {

std::string requestHyprSocket(const std::string& sockPath, const std::string& cmd) {
    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return {};

    timeval tv{.tv_sec = 1, .tv_usec = 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (sockPath.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        return {};
    }
    std::memcpy(addr.sun_path, sockPath.c_str(), sockPath.size() + 1);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return {};
    }

    ssize_t written = ::send(fd, cmd.data(), cmd.size(), MSG_NOSIGNAL);
    if (written < 0) {
        ::close(fd);
        return {};
    }

    std::string out;
    char        buf[4096];
    while (true) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        out.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return out;
}

bool isBuiltinConnector(const std::string& name) {
    return name.starts_with("eDP") || name.starts_with("LVDS") || name.starts_with("DSI");
}

} // namespace

std::string resolveHyprlandSocketDir() {
    const char* xdgRuntime = std::getenv("XDG_RUNTIME_DIR");
    std::string runtimeDir = (xdgRuntime && *xdgRuntime) ? xdgRuntime : std::format("/run/user/{}", ::geteuid());
    const char* sig        = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");

    if (sig && *sig) {
        std::string candidate = std::format("{}/hypr/{}", runtimeDir, sig);
        if (std::filesystem::exists(candidate + "/.socket.sock"))
            return candidate;
    }

    std::error_code ec;
    std::string     hyprBase = runtimeDir + "/hypr";
    std::filesystem::file_time_type newestTime{};
    std::string                     best;
    for (const auto& entry : std::filesystem::directory_iterator(hyprBase, ec)) {
        if (!entry.is_directory(ec))
            continue;
        auto sock = entry.path() / ".socket.sock";
        if (std::filesystem::exists(sock, ec)) {
            auto t = std::filesystem::last_write_time(entry.path(), ec);
            if (best.empty() || t > newestTime) {
                newestTime = t;
                best       = entry.path().string();
            }
        }
    }
    return best;
}

std::vector<MonitorInfo> queryHyprlandMonitors() {
    std::vector<MonitorInfo> result;
    std::string              dir = resolveHyprlandSocketDir();
    if (dir.empty())
        return result;

    std::string raw = requestHyprSocket(dir + "/.socket.sock", "j/monitors");
    if (raw.empty())
        return result;

    GError*     err    = nullptr;
    JsonParser* parser = json_parser_new();
    if (!json_parser_load_from_data(parser, raw.c_str(), static_cast<gssize>(raw.size()), &err)) {
        if (err)
            g_error_free(err);
        g_object_unref(parser);
        return result;
    }

    JsonNode* root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_ARRAY(root)) {
        g_object_unref(parser);
        return result;
    }

    JsonArray* arr = json_node_get_array(root);
    guint      len = json_array_get_length(arr);
    for (guint i = 0; i < len; ++i) {
        JsonObject* obj = json_array_get_object_element(arr, i);
        if (!obj)
            continue;
        if (json_object_has_member(obj, "disabled") && json_object_get_boolean_member(obj, "disabled"))
            continue;

        MonitorInfo info;
        auto        getStr = [&](const char* key, const char* fallback) -> std::string {
            if (!json_object_has_member(obj, key))
                return fallback;
            const char* v = json_object_get_string_member(obj, key);
            return (v && *v) ? std::string(v) : std::string(fallback);
        };

        info.connector   = getStr("name", "eDP-1");
        info.vendor      = getStr("make", "Unknown");
        info.product     = getStr("model", "Monitor");
        info.serial      = getStr("serial", "0");
        info.description = getStr("description", info.connector.c_str());
        info.x           = json_object_has_member(obj, "x") ? static_cast<int32_t>(json_object_get_int_member(obj, "x")) : 0;
        info.y           = json_object_has_member(obj, "y") ? static_cast<int32_t>(json_object_get_int_member(obj, "y")) : 0;
        info.width       = json_object_has_member(obj, "width") ? static_cast<int32_t>(json_object_get_int_member(obj, "width")) : 1920;
        info.height      = json_object_has_member(obj, "height") ? static_cast<int32_t>(json_object_get_int_member(obj, "height")) : 1080;
        info.refreshRate = json_object_has_member(obj, "refreshRate") ? json_object_get_double_member(obj, "refreshRate") : 60.0;
        info.scale       = json_object_has_member(obj, "scale") ? json_object_get_double_member(obj, "scale") : 1.0;
        if (info.scale <= 0.1)
            info.scale = 1.0;
        info.transform  = json_object_has_member(obj, "transform") ? static_cast<uint32_t>(json_object_get_int_member(obj, "transform")) : 0;
        info.focused    = json_object_has_member(obj, "focused") ? (json_object_get_boolean_member(obj, "focused") != FALSE) : false;
        info.dpmsStatus = json_object_has_member(obj, "dpmsStatus") ? (json_object_get_boolean_member(obj, "dpmsStatus") != FALSE) : true;
        info.isBuiltin  = isBuiltinConnector(info.connector);

        MonitorMode cur;
        cur.width       = info.width;
        cur.height      = info.height;
        cur.refreshRate = info.refreshRate;
        cur.id          = std::format("{}x{}@{:.2f}", cur.width, cur.height, cur.refreshRate);
        cur.isCurrent   = true;
        cur.isPreferred = true;
        info.modes.push_back(cur);

        if (json_object_has_member(obj, "availableModes")) {
            JsonArray* modesArr = json_object_get_array_member(obj, "availableModes");
            if (modesArr) {
                guint mlen = json_array_get_length(modesArr);
                for (guint m = 0; m < mlen; ++m) {
                    const char* mstr = json_array_get_string_element(modesArr, m);
                    if (!mstr)
                        continue;
                    int    mw = 0, mh = 0;
                    double mr = 0.0;
                    if (std::sscanf(mstr, "%dx%d@%lf", &mw, &mh, &mr) == 3 && mw > 0 && mh > 0 && mr > 0.0) {
                        bool dup = false;
                        for (const auto& existing : info.modes) {
                            if (existing.width == mw && existing.height == mh && std::fabs(existing.refreshRate - mr) < 0.05) {
                                dup = true;
                                break;
                            }
                        }
                        if (!dup) {
                            MonitorMode mm;
                            mm.width       = mw;
                            mm.height      = mh;
                            mm.refreshRate = mr;
                            mm.id          = std::format("{}x{}@{:.2f}", mw, mh, mr);
                            mm.isCurrent   = false;
                            mm.isPreferred = false;
                            info.modes.push_back(mm);
                        }
                    }
                }
            }
        }

        result.push_back(std::move(info));
    }

    g_object_unref(parser);
    return result;
}

bool wakeHyprlandMonitorsIfNeeded() {
    std::string dir = resolveHyprlandSocketDir();
    if (dir.empty())
        return false;

    auto monitors = queryHyprlandMonitors();
    if (monitors.empty())
        return false;

    bool anyOff = false;
    for (const auto& m : monitors) {
        if (!m.dpmsStatus) {
            anyOff = true;
            break;
        }
    }
    if (!anyOff)
        return false;

    std::string sockPath = dir + "/.socket.sock";
    auto        isOk     = [](const std::string& reply) {
        size_t pos = reply.find_first_not_of(" \t\r\n");
        return pos != std::string::npos && reply.compare(pos, 2, "ok") == 0;
    };

    if (isOk(requestHyprSocket(sockPath, "dispatch hl.dsp.dpms({ action = \"enable\" })")))
        return true;

    return isOk(requestHyprSocket(sockPath, "dispatch dpms on"));
}

std::string queryActiveXkbLayout() {
    std::string dir = resolveHyprlandSocketDir();
    if (dir.empty())
        return "us";
    std::string raw = requestHyprSocket(dir + "/.socket.sock", "j/devices");
    if (raw.empty())
        return "us";

    GError*     err    = nullptr;
    JsonParser* parser = json_parser_new();
    if (!json_parser_load_from_data(parser, raw.c_str(), static_cast<gssize>(raw.size()), &err)) {
        if (err)
            g_error_free(err);
        g_object_unref(parser);
        return "us";
    }

    std::string layout = "us";
    JsonNode*   root   = json_parser_get_root(parser);
    if (root && JSON_NODE_HOLDS_OBJECT(root)) {
        JsonObject* robj = json_node_get_object(root);
        if (robj && json_object_has_member(robj, "keyboards")) {
            JsonArray* kbs = json_object_get_array_member(robj, "keyboards");
            if (kbs) {
                guint klen = json_array_get_length(kbs);
                for (guint i = 0; i < klen; ++i) {
                    JsonObject* kb = json_array_get_object_element(kbs, i);
                    if (!kb)
                        continue;
                    bool isMain = json_object_has_member(kb, "main") && json_object_get_boolean_member(kb, "main");
                    if (isMain && json_object_has_member(kb, "layout")) {
                        const char* l = json_object_get_string_member(kb, "layout");
                        if (l && *l) {
                            layout = l;
                            auto comma = layout.find(',');
                            if (comma != std::string::npos)
                                layout = layout.substr(0, comma);
                            break;
                        }
                    }
                }
            }
        }
    }
    g_object_unref(parser);
    return layout.empty() ? "us" : layout;
}

} // namespace uuyc_bridge
