#include "hypr_monitors.hpp"
#include "mini_json.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <string_view>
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

bool parseModeString(std::string_view mstr, int& mw, int& mh, double& mr) {
    auto xPos  = mstr.find('x');
    auto atPos = mstr.find('@', (xPos == std::string_view::npos) ? 0 : xPos + 1);
    if (xPos == std::string_view::npos || atPos == std::string_view::npos)
        return false;

    std::string_view wPart = mstr.substr(0, xPos);
    std::string_view hPart = mstr.substr(xPos + 1, atPos - (xPos + 1));
    std::string_view rPart = mstr.substr(atPos + 1);
    if (rPart.ends_with("Hz") || rPart.ends_with("hz"))
        rPart.remove_suffix(2);

    int w = 0, h = 0;
    double r = 0.0;
    auto [pw, ew] = std::from_chars(wPart.data(), wPart.data() + wPart.size(), w);
    auto [ph, eh] = std::from_chars(hPart.data(), hPart.data() + hPart.size(), h);
    auto [pr, er] = std::from_chars(rPart.data(), rPart.data() + rPart.size(), r);
    if (ew != std::errc{} || pw != wPart.data() + wPart.size() ||
        eh != std::errc{} || ph != hPart.data() + hPart.size() ||
        er != std::errc{} || pr != rPart.data() + rPart.size()) {
        return false;
    }
    if (w <= 0 || h <= 0 || r <= 0.0)
        return false;
    mw = w;
    mh = h;
    mr = r;
    return true;
}

} // namespace

std::string resolveHyprlandSocketDir() {
    const char* xdgRuntime = std::getenv("XDG_RUNTIME_DIR");
    std::string runtimeDir = (xdgRuntime && *xdgRuntime) ? xdgRuntime : std::format("/run/user/{}", ::geteuid());
    const char* sig        = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");

    if (sig && *sig) {
        std::string     candidate = std::format("{}/hypr/{}", runtimeDir, sig);
        std::error_code ec;
        if (std::filesystem::exists(candidate + "/.socket.sock", ec))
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

    auto parsed = mini_json::parse(raw);
    if (!parsed)
        return result;

    const auto* arr = parsed->asArray();
    if (!arr)
        return result;

    for (const auto& elem : *arr) {
        if (!elem.isObject())
            continue;
        if (const auto* dis = elem.find("disabled"); dis && dis->asBool(false))
            continue;

        MonitorInfo info;
        auto        getStr = [&](std::string_view key, std::string_view fallback) -> std::string {
            const auto* v = elem.find(key);
            if (!v)
                return std::string(fallback);
            const auto* s = v->asStringPtr();
            return (s && !s->empty()) ? *s : std::string(fallback);
        };
        auto getInt = [&](std::string_view key, int32_t fallback) -> int32_t {
            const auto* v = elem.find(key);
            return (v && v->isNumber()) ? static_cast<int32_t>(v->asInt(fallback)) : fallback;
        };
        auto getDouble = [&](std::string_view key, double fallback) -> double {
            const auto* v = elem.find(key);
            return (v && v->isNumber()) ? v->asDouble(fallback) : fallback;
        };
        auto getBool = [&](std::string_view key, bool fallback) -> bool {
            const auto* v = elem.find(key);
            return (v && v->isBool()) ? v->asBool(fallback) : fallback;
        };

        info.connector   = getStr("name", "eDP-1");
        info.vendor      = getStr("make", "Unknown");
        info.product     = getStr("model", "Monitor");
        info.serial      = getStr("serial", "0");
        info.description = getStr("description", info.connector);
        info.x           = getInt("x", 0);
        info.y           = getInt("y", 0);
        info.width       = getInt("width", 1920);
        info.height      = getInt("height", 1080);
        info.refreshRate = getDouble("refreshRate", 60.0);
        info.scale       = getDouble("scale", 1.0);
        if (info.scale <= 0.1)
            info.scale = 1.0;
        info.transform  = static_cast<uint32_t>(std::max<int32_t>(0, getInt("transform", 0)));
        info.focused    = getBool("focused", false);
        info.dpmsStatus = getBool("dpmsStatus", true);
        info.isBuiltin  = isBuiltinConnector(info.connector);

        MonitorMode cur;
        cur.width       = info.width;
        cur.height      = info.height;
        cur.refreshRate = info.refreshRate;
        cur.id          = std::format("{}x{}@{:.2f}", cur.width, cur.height, cur.refreshRate);
        cur.isCurrent   = true;
        cur.isPreferred = true;
        info.modes.push_back(cur);

        if (const auto* modesVal = elem.find("availableModes")) {
            if (const auto* modesArr = modesVal->asArray()) {
                for (const auto& mval : *modesArr) {
                    const auto* mstr = mval.asStringPtr();
                    if (!mstr)
                        continue;
                    int    mw = 0, mh = 0;
                    double mr = 0.0;
                    if (parseModeString(*mstr, mw, mh, mr)) {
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

    return result;
}

bool queryHyprlandXWaylandForceZeroScaling() {
    std::string dir = resolveHyprlandSocketDir();
    if (dir.empty())
        return true;

    std::string raw = requestHyprSocket(dir + "/.socket.sock", "j/getoption xwayland:force_zero_scaling");
    if (raw.empty())
        return true;

    auto parsed = mini_json::parse(raw);
    if (!parsed || !parsed->isObject())
        return true;

    if (const auto* intVal = parsed->find("int"); intVal && intVal->isNumber())
        return intVal->asInt(1) != 0;

    if (const auto* boolVal = parsed->find("bool"); boolVal && boolVal->isBool())
        return boolVal->asBool(true);

    return true;
}

void computeMonitorStreamTargetSize(int32_t physWidth, int32_t physHeight, double scale, uint32_t transform,
                                    bool xwaylandForceZeroScaling, int32_t& outWidth, int32_t& outHeight) {
    bool    rotated = (transform % 2u) == 1u;
    int32_t effW    = std::max<int32_t>(1, rotated ? physHeight : physWidth);
    int32_t effH    = std::max<int32_t>(1, rotated ? physWidth : physHeight);

    if (xwaylandForceZeroScaling) {
        outWidth  = effW;
        outHeight = effH;
        return;
    }

    double sc = (scale > 0.1) ? scale : 1.0;
    outWidth  = std::max<int32_t>(1, static_cast<int32_t>(std::lround(static_cast<double>(effW) / sc)));
    outHeight = std::max<int32_t>(1, static_cast<int32_t>(std::lround(static_cast<double>(effH) / sc)));
}

void mapStreamCoordsToLogical(double streamX, double streamY, int32_t physWidth, int32_t physHeight, double scale,
                              uint32_t transform, bool xwaylandForceZeroScaling, double& outLogicalW,
                              double& outLogicalH, double& outLocalLogicalX, double& outLocalLogicalY) {
    bool    rotated = (transform % 2u) == 1u;
    int32_t effW    = std::max<int32_t>(1, rotated ? physHeight : physWidth);
    int32_t effH    = std::max<int32_t>(1, rotated ? physWidth : physHeight);
    double  sc      = (scale > 0.1) ? scale : 1.0;

    outLogicalW = static_cast<double>(effW) / sc;
    outLogicalH = static_cast<double>(effH) / sc;

    int32_t targetW = effW;
    int32_t targetH = effH;
    computeMonitorStreamTargetSize(physWidth, physHeight, sc, transform, xwaylandForceZeroScaling, targetW, targetH);

    outLocalLogicalX = (targetW > 0) ? (streamX * outLogicalW / static_cast<double>(targetW)) : streamX;
    outLocalLogicalY = (targetH > 0) ? (streamY * outLogicalH / static_cast<double>(targetH)) : streamY;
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

    auto parsed = mini_json::parse(raw);
    if (!parsed || !parsed->isObject())
        return "us";

    std::string layout = "us";
    if (const auto* kbsVal = parsed->find("keyboards")) {
        if (const auto* kbs = kbsVal->asArray()) {
            for (const auto& kb : *kbs) {
                if (!kb.isObject())
                    continue;
                const auto* mainVal = kb.find("main");
                if (mainVal && mainVal->asBool(false)) {
                    if (const auto* lVal = kb.find("layout")) {
                        if (const auto* lStr = lVal->asStringPtr(); lStr && !lStr->empty()) {
                            layout     = *lStr;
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
    return layout.empty() ? "us" : layout;
}

} // namespace uuyc_bridge
