#pragma once

#include <cstdint>
#include <glib.h>
#include <map>
#include <set>
#include <string>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

struct zwlr_virtual_pointer_manager_v1;
struct zwlr_virtual_pointer_v1;
struct zwp_virtual_keyboard_manager_v1;
struct zwp_virtual_keyboard_v1;

namespace uuyc_bridge {

class VirtualInput {
  public:
    VirtualInput() = default;
    ~VirtualInput();

    VirtualInput(const VirtualInput&)            = delete;
    VirtualInput& operator=(const VirtualInput&) = delete;

    bool ensureConnected(GMainContext* ctx);
    void releaseAll();
    void shutdownImmediate();

    void key(uint32_t evdevKeycode, bool pressed);
    void pointerButton(int32_t evdevButton, bool pressed);
    void pointerMotionRelative(double dx, double dy);
    void pointerMotionAbsolute(const std::string& connector, double x, double y, double logicalW, double logicalH,
                               double globalX, double globalY, double globalW, double globalH);
    void pointerAxis(double dx, double dy, uint32_t flags);

    bool capsLockState() const { return capsLocked_; }
    bool numLockState() const { return numLocked_; }

    struct OutputBinding {
        wl_output*               output  = nullptr;
        uint32_t                 globalName = 0;
        std::string              name;
        zwlr_virtual_pointer_v1* vptr = nullptr;
    };

    // Internal callbacks for wl_registry / wl_output
    void onRegistryGlobal(wl_registry* reg, uint32_t name, const char* iface, uint32_t version);
    void onRegistryGlobalRemove(uint32_t name);
    void onOutputName(wl_output* out, const char* name);
    bool onWaylandFdReady(GIOCondition cond);

  private:
    uint32_t nowMs() const;
    bool     setupKeymap(const std::string& layout);
    void     syncModifiers();

    wl_display*                      display_ = nullptr;
    wl_registry*                     registry_ = nullptr;
    wl_seat*                         seat_ = nullptr;
    zwlr_virtual_pointer_manager_v1* vptrMgr_ = nullptr;
    uint32_t                         vptrMgrVer_ = 0;
    zwlr_virtual_pointer_v1*         globalVptr_ = nullptr;
    zwp_virtual_keyboard_manager_v1* vkbdMgr_ = nullptr;
    zwp_virtual_keyboard_v1*         vkbd_ = nullptr;

    std::map<wl_output*, OutputBinding> outputs_;
    GSource*                            wlSource_ = nullptr;

    xkb_context*  xkbCtx_ = nullptr;
    xkb_keymap*   xkbKeymap_ = nullptr;
    xkb_state*    xkbState_ = nullptr;
    xkb_mod_index_t capsModIdx_ = XKB_MOD_INVALID;
    xkb_mod_index_t numModIdx_  = XKB_MOD_INVALID;

    uint32_t lastModsDepressed_ = 0;
    uint32_t lastModsLatched_   = 0;
    uint32_t lastModsLocked_    = 0;
    uint32_t lastModsGroup_     = 0;
    bool     capsLocked_        = false;
    bool     numLocked_         = false;

    std::set<uint32_t> pressedKeys_;
    std::set<uint32_t> pressedButtons_;
};

} // namespace uuyc_bridge
