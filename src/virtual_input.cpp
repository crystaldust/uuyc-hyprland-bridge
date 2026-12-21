#include "virtual_input.hpp"
#include "hypr_monitors.hpp"

#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

#include <glib-unix.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace uuyc_bridge {

namespace {

std::string resolveWaylandSocketPath() {
    const char* xdgRuntime = std::getenv("XDG_RUNTIME_DIR");
    std::string runtimeDir = (xdgRuntime && *xdgRuntime) ? xdgRuntime : std::format("/run/user/{}", ::geteuid());

    const char* wlEnv = std::getenv("WAYLAND_DISPLAY");
    if (wlEnv && *wlEnv) {
        std::filesystem::path p(wlEnv);
        if (p.is_relative())
            p = std::filesystem::path(runtimeDir) / p;
        std::error_code ec;
        if (std::filesystem::exists(p, ec))
            return p.string();
    }

    pid_t           selfPid = ::getpid();
    std::error_code ec;
    std::string     fallback;
    for (const auto& entry : std::filesystem::directory_iterator(runtimeDir, ec)) {
        std::string fname = entry.path().filename().string();
        if (!fname.starts_with("wayland-") || fname.ends_with(".lock"))
            continue;
        if (!entry.is_socket(ec))
            continue;

        std::string spath = entry.path().string();
        if (fallback.empty())
            fallback = spath;

        int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
            continue;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (spath.size() < sizeof(addr.sun_path)) {
            std::memcpy(addr.sun_path, spath.c_str(), spath.size() + 1);
            if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
                ucred cred{};
                socklen_t clen = sizeof(cred);
                if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) == 0 && cred.pid == selfPid) {
                    ::close(fd);
                    return spath;
                }
            }
        }
        ::close(fd);
    }
    return fallback;
}

void registryHandleGlobal(void* data, wl_registry* reg, uint32_t name, const char* iface, uint32_t version) {
    static_cast<VirtualInput*>(data)->onRegistryGlobal(reg, name, iface, version);
}

void registryHandleGlobalRemove(void* data, wl_registry*, uint32_t name) {
    static_cast<VirtualInput*>(data)->onRegistryGlobalRemove(name);
}

const wl_registry_listener kRegistryListener = {
    .global        = registryHandleGlobal,
    .global_remove = registryHandleGlobalRemove,
};

void outputHandleGeometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {}
void outputHandleMode(void*, wl_output*, uint32_t, int32_t, int32_t, int32_t) {}
void outputHandleDone(void*, wl_output*) {}
void outputHandleScale(void*, wl_output*, int32_t) {}
void outputHandleName(void* data, wl_output* out, const char* name) {
    static_cast<VirtualInput*>(data)->onOutputName(out, name);
}
void outputHandleDescription(void*, wl_output*, const char*) {}

const wl_output_listener kOutputListener = {
    .geometry    = outputHandleGeometry,
    .mode        = outputHandleMode,
    .done        = outputHandleDone,
    .scale       = outputHandleScale,
    .name        = outputHandleName,
    .description = outputHandleDescription,
};

gboolean waylandFdCallback(gint, GIOCondition cond, gpointer userData) {
    try {
        return static_cast<VirtualInput*>(userData)->onWaylandFdReady(cond) ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
    } catch (...) {
        return G_SOURCE_REMOVE;
    }
}

} // namespace

VirtualInput::~VirtualInput() {
    shutdownImmediate();
}

uint32_t VirtualInput::nowMs() const {
    using namespace std::chrono;
    return static_cast<uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

void VirtualInput::onRegistryGlobal(wl_registry* reg, uint32_t name, const char* iface, uint32_t version) {
    if (std::strcmp(iface, wl_seat_interface.name) == 0 && !seat_) {
        seat_ = static_cast<wl_seat*>(wl_registry_bind(reg, name, &wl_seat_interface, 1));
    } else if (std::strcmp(iface, wl_output_interface.name) == 0) {
        uint32_t ver = std::min<uint32_t>(version, 4);
        auto*    out = static_cast<wl_output*>(wl_registry_bind(reg, name, &wl_output_interface, ver));
        if (out) {
            OutputBinding b;
            b.output     = out;
            b.globalName = name;
            outputs_[out] = b;
            wl_output_add_listener(out, &kOutputListener, this);
        }
    } else if (std::strcmp(iface, zwlr_virtual_pointer_manager_v1_interface.name) == 0 && !vptrMgr_) {
        vptrMgrVer_ = std::min<uint32_t>(version, 2);
        vptrMgr_    = static_cast<zwlr_virtual_pointer_manager_v1*>(
            wl_registry_bind(reg, name, &zwlr_virtual_pointer_manager_v1_interface, vptrMgrVer_));
    } else if (std::strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name) == 0 && !vkbdMgr_) {
        vkbdMgr_ = static_cast<zwp_virtual_keyboard_manager_v1*>(
            wl_registry_bind(reg, name, &zwp_virtual_keyboard_manager_v1_interface, 1));
    }
}

void VirtualInput::onRegistryGlobalRemove(uint32_t name) {
    for (auto it = outputs_.begin(); it != outputs_.end(); ++it) {
        if (it->second.globalName == name) {
            if (it->second.vptr)
                zwlr_virtual_pointer_v1_destroy(it->second.vptr);
            if (it->second.output)
                wl_output_destroy(it->second.output);
            outputs_.erase(it);
            break;
        }
    }
}

void VirtualInput::onOutputName(wl_output* out, const char* name) {
    auto it = outputs_.find(out);
    if (it != outputs_.end() && name) {
        it->second.name = name;
        if (vptrMgr_ && vptrMgrVer_ >= 2 && !it->second.vptr) {
            it->second.vptr = zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(vptrMgr_, seat_, out);
        }
    }
}

bool VirtualInput::onWaylandFdReady(GIOCondition cond) {
    if (!display_)
        return false;
    if (cond & (G_IO_ERR | G_IO_HUP)) {
        wlSource_ = nullptr;
        shutdownImmediate();
        return false;
    }
    if (wl_display_prepare_read(display_) == 0) {
        if (wl_display_read_events(display_) < 0) {
            wlSource_ = nullptr;
            shutdownImmediate();
            return false;
        }
    }
    if (wl_display_dispatch_pending(display_) < 0) {
        wlSource_ = nullptr;
        shutdownImmediate();
        return false;
    }
    return true;
}

bool VirtualInput::setupKeymap(const std::string& layout) {
    if (!vkbd_)
        return false;

    if (!xkbCtx_)
        xkbCtx_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!xkbCtx_)
        return false;

    if (xkbState_) {
        xkb_state_unref(xkbState_);
        xkbState_ = nullptr;
    }
    if (xkbKeymap_) {
        xkb_keymap_unref(xkbKeymap_);
        xkbKeymap_ = nullptr;
    }

    xkb_rule_names names{
        .rules   = "evdev",
        .model   = "pc105",
        .layout  = layout.c_str(),
        .variant = "",
        .options = "",
    };
    xkbKeymap_ = xkb_keymap_new_from_names(xkbCtx_, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!xkbKeymap_) {
        names.layout = "us";
        xkbKeymap_   = xkb_keymap_new_from_names(xkbCtx_, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    }
    if (!xkbKeymap_)
        return false;

    xkbState_   = xkb_state_new(xkbKeymap_);
    capsModIdx_ = xkb_keymap_mod_get_index(xkbKeymap_, XKB_MOD_NAME_CAPS);
    numModIdx_  = xkb_keymap_mod_get_index(xkbKeymap_, XKB_MOD_NAME_NUM);

    char* keymapStr = xkb_keymap_get_as_string(xkbKeymap_, XKB_KEYMAP_FORMAT_TEXT_V1);
    if (!keymapStr)
        return false;

    size_t sz = std::strlen(keymapStr) + 1;
    int    fd = ::memfd_create("uuyc-xkb-keymap", MFD_CLOEXEC);
    if (fd < 0) {
        std::free(keymapStr);
        return false;
    }
    if (::ftruncate(fd, static_cast<off_t>(sz)) < 0 || ::write(fd, keymapStr, sz) != static_cast<ssize_t>(sz)) {
        ::close(fd);
        std::free(keymapStr);
        return false;
    }
    std::free(keymapStr);

    zwp_virtual_keyboard_v1_keymap(vkbd_, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, static_cast<uint32_t>(sz));
    ::close(fd);
    lastModsDepressed_ = lastModsLatched_ = lastModsLocked_ = lastModsGroup_ = 0;
    return true;
}

bool VirtualInput::ensureConnected(GMainContext* ctx) {
    if (display_ && globalVptr_ && vkbd_)
        return true;

    shutdownImmediate();

    std::string sock = resolveWaylandSocketPath();
    if (sock.empty())
        return false;

    display_ = wl_display_connect(sock.c_str());
    if (!display_)
        return false;

    registry_ = wl_display_get_registry(display_);
    wl_registry_add_listener(registry_, &kRegistryListener, this);
    wl_display_roundtrip(display_);
    wl_display_roundtrip(display_);

    if (!vptrMgr_ || !vkbdMgr_ || !seat_) {
        shutdownImmediate();
        return false;
    }

    globalVptr_ = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(vptrMgr_, seat_);
    if (vptrMgrVer_ >= 2) {
        for (auto& [out, binding] : outputs_) {
            if (!binding.vptr)
                binding.vptr = zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(vptrMgr_, seat_, out);
        }
    }

    vkbd_ = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(vkbdMgr_, seat_);
    if (!globalVptr_ || !vkbd_ || !setupKeymap(queryActiveXkbLayout())) {
        shutdownImmediate();
        return false;
    }

    wl_display_flush(display_);

    if (ctx) {
        int wlFd  = wl_display_get_fd(display_);
        wlSource_ = g_unix_fd_source_new(wlFd, static_cast<GIOCondition>(G_IO_IN | G_IO_ERR | G_IO_HUP));
        g_source_set_callback(wlSource_, G_SOURCE_FUNC(waylandFdCallback), this, nullptr);
        g_source_attach(wlSource_, ctx);
    }

    return true;
}

void VirtualInput::syncModifiers() {
    if (!xkbState_ || !vkbd_)
        return;

    uint32_t depressed = xkb_state_serialize_mods(xkbState_, XKB_STATE_MODS_DEPRESSED);
    uint32_t latched   = xkb_state_serialize_mods(xkbState_, XKB_STATE_MODS_LATCHED);
    uint32_t locked    = xkb_state_serialize_mods(xkbState_, XKB_STATE_MODS_LOCKED);
    uint32_t group     = xkb_state_serialize_layout(xkbState_, XKB_STATE_LAYOUT_EFFECTIVE);

    if (capsModIdx_ != XKB_MOD_INVALID)
        capsLocked_ = (locked & (1u << capsModIdx_)) != 0;
    if (numModIdx_ != XKB_MOD_INVALID)
        numLocked_ = (locked & (1u << numModIdx_)) != 0;

    if (depressed != lastModsDepressed_ || latched != lastModsLatched_ || locked != lastModsLocked_ || group != lastModsGroup_) {
        lastModsDepressed_ = depressed;
        lastModsLatched_   = latched;
        lastModsLocked_    = locked;
        lastModsGroup_     = group;
        zwp_virtual_keyboard_v1_modifiers(vkbd_, depressed, latched, locked, group);
    }
}

void VirtualInput::key(uint32_t evdevKeycode, bool pressed) {
    if (!display_ || !vkbd_)
        return;

    if (pressed)
        pressedKeys_.insert(evdevKeycode);
    else
        pressedKeys_.erase(evdevKeycode);

    zwp_virtual_keyboard_v1_key(vkbd_, nowMs(), evdevKeycode,
                                pressed ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
    if (xkbState_) {
        xkb_state_update_key(xkbState_, evdevKeycode + 8, pressed ? XKB_KEY_DOWN : XKB_KEY_UP);
        syncModifiers();
    }
    wl_display_flush(display_);
}

void VirtualInput::pointerButton(int32_t evdevButton, bool pressed) {
    if (!display_ || !globalVptr_ || evdevButton <= 0)
        return;

    uint32_t btn = static_cast<uint32_t>(evdevButton);
    if (pressed)
        pressedButtons_.insert(btn);
    else
        pressedButtons_.erase(btn);

    zwlr_virtual_pointer_v1_button(globalVptr_, nowMs(), btn,
                                   pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(globalVptr_);
    wl_display_flush(display_);
}

void VirtualInput::pointerMotionRelative(double dx, double dy) {
    if (!display_ || !globalVptr_)
        return;

    zwlr_virtual_pointer_v1_motion(globalVptr_, nowMs(), wl_fixed_from_double(dx), wl_fixed_from_double(dy));
    zwlr_virtual_pointer_v1_frame(globalVptr_);
    wl_display_flush(display_);
}

void VirtualInput::pointerMotionAbsolute(const std::string& connector, double x, double y, double logicalW, double logicalH,
                                         double globalX, double globalY, double globalW, double globalH) {
    if (!display_)
        return;

    zwlr_virtual_pointer_v1* targetPtr = nullptr;
    for (const auto& [out, binding] : outputs_) {
        if (binding.name == connector && binding.vptr) {
            targetPtr = binding.vptr;
            break;
        }
    }

    if (targetPtr && logicalW > 1.0 && logicalH > 1.0) {
        double   cx   = std::clamp(x, 0.0, logicalW);
        double   cy   = std::clamp(y, 0.0, logicalH);
        uint32_t extX = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(logicalW * 100.0)));
        uint32_t extY = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(logicalH * 100.0)));
        uint32_t ux   = std::min<uint32_t>(extX, static_cast<uint32_t>(std::lround(cx * 100.0)));
        uint32_t uy   = std::min<uint32_t>(extY, static_cast<uint32_t>(std::lround(cy * 100.0)));

        zwlr_virtual_pointer_v1_motion_absolute(targetPtr, nowMs(), ux, uy, extX, extY);
        zwlr_virtual_pointer_v1_frame(targetPtr);
        wl_display_flush(display_);
        return;
    }

    if (globalVptr_ && globalW > 1.0 && globalH > 1.0) {
        double   cx   = std::clamp(globalX, 0.0, globalW);
        double   cy   = std::clamp(globalY, 0.0, globalH);
        uint32_t extX = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(globalW * 100.0)));
        uint32_t extY = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(globalH * 100.0)));
        uint32_t ux   = std::min<uint32_t>(extX, static_cast<uint32_t>(std::lround(cx * 100.0)));
        uint32_t uy   = std::min<uint32_t>(extY, static_cast<uint32_t>(std::lround(cy * 100.0)));

        zwlr_virtual_pointer_v1_motion_absolute(globalVptr_, nowMs(), ux, uy, extX, extY);
        zwlr_virtual_pointer_v1_frame(globalVptr_);
        wl_display_flush(display_);
    }
}

void VirtualInput::pointerAxis(double dx, double dy, uint32_t flags) {
    if (!display_ || !globalVptr_)
        return;

    uint32_t t = nowMs();
    zwlr_virtual_pointer_v1_axis_source(globalVptr_, WL_POINTER_AXIS_SOURCE_WHEEL);
    bool sent = false;
    if (std::fabs(dy) > 1e-6) {
        zwlr_virtual_pointer_v1_axis(globalVptr_, t, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(dy * 1.5));
        sent = true;
    }
    if (std::fabs(dx) > 1e-6) {
        zwlr_virtual_pointer_v1_axis(globalVptr_, t, WL_POINTER_AXIS_HORIZONTAL_SCROLL, wl_fixed_from_double(dx * 1.5));
        sent = true;
    }
    if (!sent && (flags & 1u)) {
        zwlr_virtual_pointer_v1_axis_stop(globalVptr_, t, WL_POINTER_AXIS_VERTICAL_SCROLL);
    }
    zwlr_virtual_pointer_v1_frame(globalVptr_);
    wl_display_flush(display_);
}

void VirtualInput::releaseAll() {
    if (!display_)
        return;

    auto keys = pressedKeys_;
    for (uint32_t k : keys)
        key(k, false);

    auto btns = pressedButtons_;
    for (uint32_t b : btns)
        pointerButton(static_cast<int32_t>(b), false);

    wl_display_flush(display_);
}

void VirtualInput::shutdownImmediate() {
    if (wlSource_) {
        g_source_destroy(wlSource_);
        g_source_unref(wlSource_);
        wlSource_ = nullptr;
    }

    pressedKeys_.clear();
    pressedButtons_.clear();

    if (xkbState_) {
        xkb_state_unref(xkbState_);
        xkbState_ = nullptr;
    }
    if (xkbKeymap_) {
        xkb_keymap_unref(xkbKeymap_);
        xkbKeymap_ = nullptr;
    }
    if (xkbCtx_) {
        xkb_context_unref(xkbCtx_);
        xkbCtx_ = nullptr;
    }

    for (auto& [out, b] : outputs_) {
        if (b.vptr)
            zwlr_virtual_pointer_v1_destroy(b.vptr);
        if (b.output)
            wl_output_destroy(b.output);
    }
    outputs_.clear();
    if (globalVptr_) {
        zwlr_virtual_pointer_v1_destroy(globalVptr_);
        globalVptr_ = nullptr;
    }
    if (vptrMgr_) {
        zwlr_virtual_pointer_manager_v1_destroy(vptrMgr_);
        vptrMgr_ = nullptr;
    }
    if (vkbd_) {
        zwp_virtual_keyboard_v1_destroy(vkbd_);
        vkbd_ = nullptr;
    }
    if (vkbdMgr_) {
        zwp_virtual_keyboard_manager_v1_destroy(vkbdMgr_);
        vkbdMgr_ = nullptr;
    }
    if (seat_) {
        wl_seat_destroy(seat_);
        seat_ = nullptr;
    }
    if (registry_) {
        wl_registry_destroy(registry_);
        registry_ = nullptr;
    }

    if (display_) {
        wl_display_disconnect(display_);
        display_ = nullptr;
    }
}

} // namespace uuyc_bridge
