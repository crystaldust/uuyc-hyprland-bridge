#include "bridge.hpp"

#include <glib-unix.h>
#include <pipewire/pipewire.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <format>
#include <set>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace uuyc_bridge {

namespace {

const char* kDisplayXml = R"XML(
<node>
  <interface name="org.gnome.Mutter.DisplayConfig">
    <method name="GetCurrentState">
      <arg name="serial" direction="out" type="u"/>
      <arg name="monitors" direction="out" type="a((ssss)a(siiddada{sv})a{sv})"/>
      <arg name="logical_monitors" direction="out" type="a(iiduba(ssss)a{sv})"/>
      <arg name="properties" direction="out" type="a{sv}"/>
    </method>
    <method name="ApplyMonitorsConfig">
      <arg name="serial" direction="in" type="u"/>
      <arg name="method" direction="in" type="u"/>
      <arg name="logical_monitors" direction="in" type="a(iiduba(ssa{sv}))"/>
      <arg name="properties" direction="in" type="a{sv}"/>
    </method>
    <signal name="MonitorsChanged"/>
    <property name="PowerSaveMode" type="i" access="read"/>
    <property name="ApplyMonitorsConfigAllowed" type="b" access="read"/>
  </interface>
</node>
)XML";

const char* kRdRootXml = R"XML(
<node>
  <interface name="org.gnome.Mutter.RemoteDesktop">
    <method name="CreateSession">
      <arg name="session_path" direction="out" type="o"/>
    </method>
    <property name="SupportedDeviceTypes" type="u" access="read"/>
    <property name="Version" type="i" access="read"/>
  </interface>
</node>
)XML";

const char* kRdSessionXml = R"XML(
<node>
  <interface name="org.gnome.Mutter.RemoteDesktop.Session">
    <method name="Start"/>
    <method name="Stop"/>
    <method name="SelectDevices">
      <arg name="types" direction="in" type="u"/>
    </method>
    <method name="NotifyKeyboardKeycode">
      <arg name="keycode" direction="in" type="u"/>
      <arg name="state" direction="in" type="b"/>
    </method>
    <method name="NotifyKeyboardKeysym">
      <arg name="keysym" direction="in" type="u"/>
      <arg name="state" direction="in" type="b"/>
    </method>
    <method name="NotifyPointerButton">
      <arg name="button" direction="in" type="i"/>
      <arg name="state" direction="in" type="b"/>
    </method>
    <method name="NotifyPointerMotionRelative">
      <arg name="dx" direction="in" type="d"/>
      <arg name="dy" direction="in" type="d"/>
    </method>
    <method name="NotifyPointerMotionAbsolute">
      <arg name="stream" direction="in" type="s"/>
      <arg name="x" direction="in" type="d"/>
      <arg name="y" direction="in" type="d"/>
    </method>
    <method name="NotifyPointerAxis">
      <arg name="dx" direction="in" type="d"/>
      <arg name="dy" direction="in" type="d"/>
      <arg name="flags" direction="in" type="u"/>
    </method>
    <method name="NotifyPointerAxisDiscrete">
      <arg name="axis" direction="in" type="u"/>
      <arg name="steps" direction="in" type="i"/>
    </method>
    <signal name="Closed"/>
    <property name="SessionId" type="s" access="read"/>
    <property name="CapsLockState" type="b" access="read"/>
    <property name="NumLockState" type="b" access="read"/>
  </interface>
</node>
)XML";

const char* kScRootXml = R"XML(
<node>
  <interface name="org.gnome.Mutter.ScreenCast">
    <method name="CreateSession">
      <arg name="properties" direction="in" type="a{sv}"/>
      <arg name="session_path" direction="out" type="o"/>
    </method>
    <property name="Version" type="i" access="read"/>
  </interface>
</node>
)XML";

const char* kScSessionXml = R"XML(
<node>
  <interface name="org.gnome.Mutter.ScreenCast.Session">
    <method name="Start"/>
    <method name="Stop"/>
    <method name="RecordMonitor">
      <arg name="connector" direction="in" type="s"/>
      <arg name="properties" direction="in" type="a{sv}"/>
      <arg name="stream_path" direction="out" type="o"/>
    </method>
    <signal name="Closed"/>
  </interface>
</node>
)XML";

const char* kScStreamXml = R"XML(
<node>
  <interface name="org.gnome.Mutter.ScreenCast.Stream">
    <method name="Start"/>
    <method name="Stop"/>
    <signal name="PipeWireStreamAdded">
      <arg name="node_id" type="u"/>
    </signal>
    <property name="Parameters" type="a{sv}" access="read"/>
  </interface>
</node>
)XML";

void onDisplayCall(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* method,
                   GVariant* params, GDBusMethodInvocation* inv, gpointer userData) {
    try {
        static_cast<BridgeService*>(userData)->handleDisplayMethod(inv, method, params);
    } catch (...) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.gnome.Mutter.DisplayConfig.Error", "Internal error");
    }
}

GVariant* onDisplayGetProp(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* prop,
                           GError**, gpointer userData) {
    try {
        return static_cast<BridgeService*>(userData)->handleDisplayGetProp(prop);
    } catch (...) {
        return nullptr;
    }
}

const GDBusInterfaceVTable kDisplayVTable = {
    .method_call  = onDisplayCall,
    .get_property = onDisplayGetProp,
    .set_property = nullptr,
    .padding      = {nullptr},
};

void onRdRootCall(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* method,
                  GVariant* params, GDBusMethodInvocation* inv, gpointer userData) {
    try {
        static_cast<BridgeService*>(userData)->handleRdRootMethod(inv, method, params);
    } catch (...) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.gnome.Mutter.RemoteDesktop.Error", "Internal error");
    }
}

GVariant* onRdRootGetProp(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* prop,
                          GError**, gpointer userData) {
    try {
        return static_cast<BridgeService*>(userData)->handleRdRootGetProp(prop);
    } catch (...) {
        return nullptr;
    }
}

const GDBusInterfaceVTable kRdRootVTable = {
    .method_call  = onRdRootCall,
    .get_property = onRdRootGetProp,
    .set_property = nullptr,
    .padding      = {nullptr},
};

void onRdSessionCall(GDBusConnection*, const gchar*, const gchar* objPath, const gchar*, const gchar* method,
                     GVariant* params, GDBusMethodInvocation* inv, gpointer userData) {
    try {
        static_cast<BridgeService*>(userData)->handleRdSessionMethod(objPath ? objPath : "", inv, method, params);
    } catch (...) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.gnome.Mutter.RemoteDesktop.Error", "Internal error");
    }
}

GVariant* onRdSessionGetProp(GDBusConnection*, const gchar*, const gchar* objPath, const gchar*, const gchar* prop,
                             GError**, gpointer userData) {
    try {
        return static_cast<BridgeService*>(userData)->handleRdSessionGetProp(objPath ? objPath : "", prop);
    } catch (...) {
        return nullptr;
    }
}

const GDBusInterfaceVTable kRdSessionVTable = {
    .method_call  = onRdSessionCall,
    .get_property = onRdSessionGetProp,
    .set_property = nullptr,
    .padding      = {nullptr},
};

void onScRootCall(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* method,
                  GVariant* params, GDBusMethodInvocation* inv, gpointer userData) {
    try {
        static_cast<BridgeService*>(userData)->handleScRootMethod(inv, method, params);
    } catch (...) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.gnome.Mutter.ScreenCast.Error", "Internal error");
    }
}

GVariant* onScRootGetProp(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar* prop,
                          GError**, gpointer userData) {
    try {
        return static_cast<BridgeService*>(userData)->handleScRootGetProp(prop);
    } catch (...) {
        return nullptr;
    }
}

const GDBusInterfaceVTable kScRootVTable = {
    .method_call  = onScRootCall,
    .get_property = onScRootGetProp,
    .set_property = nullptr,
    .padding      = {nullptr},
};

void onScSessionCall(GDBusConnection*, const gchar*, const gchar* objPath, const gchar*, const gchar* method,
                     GVariant* params, GDBusMethodInvocation* inv, gpointer userData) {
    try {
        static_cast<BridgeService*>(userData)->handleScSessionMethod(objPath ? objPath : "", inv, method, params);
    } catch (...) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.gnome.Mutter.ScreenCast.Error", "Internal error");
    }
}

const GDBusInterfaceVTable kScSessionVTable = {
    .method_call  = onScSessionCall,
    .get_property = nullptr,
    .set_property = nullptr,
    .padding      = {nullptr},
};

void onScStreamCall(GDBusConnection*, const gchar*, const gchar* objPath, const gchar*, const gchar* method,
                    GVariant* params, GDBusMethodInvocation* inv, gpointer userData) {
    try {
        static_cast<BridgeService*>(userData)->handleScStreamMethod(objPath ? objPath : "", inv, method, params);
    } catch (...) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.gnome.Mutter.ScreenCast.Error", "Internal error");
    }
}

GVariant* onScStreamGetProp(GDBusConnection*, const gchar*, const gchar* objPath, const gchar*, const gchar* prop,
                            GError**, gpointer userData) {
    try {
        return static_cast<BridgeService*>(userData)->handleScStreamGetProp(objPath ? objPath : "", prop);
    } catch (...) {
        return nullptr;
    }
}

const GDBusInterfaceVTable kScStreamVTable = {
    .method_call  = onScStreamCall,
    .get_property = onScStreamGetProp,
    .set_property = nullptr,
    .padding      = {nullptr},
};

gboolean hyprEventCallback(gint, GIOCondition cond, gpointer userData) {
    try {
        return static_cast<BridgeService*>(userData)->onHyprEventFd(cond) ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
    } catch (...) {
        return G_SOURCE_REMOVE;
    }
}

gboolean pipeWireFdCallback(gint, GIOCondition cond, gpointer userData) {
    try {
        return static_cast<BridgeService*>(userData)->onPipeWireFd(cond) ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
    } catch (...) {
        return G_SOURCE_REMOVE;
    }
}

gboolean pipeWireKeepAwakeCallback(gpointer userData) {
    try {
        static_cast<BridgeService*>(userData)->ensureMonitorsAwake(false);
    } catch (...) {
    }
    return G_SOURCE_CONTINUE;
}

gboolean quitMainLoopIdleCallback(gpointer userData) {
    g_main_loop_quit(static_cast<GMainLoop*>(userData));
    return G_SOURCE_REMOVE;
}

void rearmOmarchyLockBlankAsync() {
    gchar* omarchyShell = g_find_program_in_path("omarchy-shell");
    if (!omarchyShell)
        return;
    gchar* argv[] = {
        omarchyShell,
        const_cast<gchar*>("-q"),
        const_cast<gchar*>("lock"),
        const_cast<gchar*>("wake"),
        nullptr,
    };
    g_spawn_async(nullptr, argv, nullptr,
                  static_cast<GSpawnFlags>(G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
                  nullptr, nullptr, nullptr, nullptr);
    g_free(omarchyShell);
}

gboolean pipeWireRearmLockBlankCallback(gpointer userData) {
    try {
        static_cast<BridgeService*>(userData)->onRearmLockBlankTimeout();
    } catch (...) {
    }
    return G_SOURCE_REMOVE;
}

bool isPassiveCursorHelperName(const char* name) {
    return name && std::strcmp(name, "nrd-wayland-cursor") == 0;
}

uint32_t parseSpaDictUint32(const spa_dict* dict, const char* key) {
    if (!dict || !key)
        return 0;
    const char* val = spa_dict_lookup(dict, key);
    if (!val || !*val)
        return 0;
    uint32_t out = 0;
    auto [ptr, ec] = std::from_chars(val, val + std::strlen(val), out);
    return (ec == std::errc{} && ptr == val + std::strlen(val)) ? out : 0;
}

bool requestBusName(GDBusConnection* conn, const char* busName) {
    GError*   err = nullptr;
    GVariant* res = g_dbus_connection_call_sync(
        conn, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
        g_variant_new("(su)", busName, 0x3u), G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    if (err) {
        g_error_free(err);
        return false;
    }
    uint32_t reply = 0;
    if (res) {
        g_variant_get(res, "(u)", &reply);
        g_variant_unref(res);
    }
    return reply == 1 || reply == 4;
}

void releaseBusName(GDBusConnection* conn, const char* busName) {
    GError*   err = nullptr;
    GVariant* res = g_dbus_connection_call_sync(
        conn, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "ReleaseName",
        g_variant_new("(s)", busName), G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, &err);
    if (err)
        g_error_free(err);
    if (res)
        g_variant_unref(res);
}

} // namespace

struct BridgeService::PwWatchState {
    struct NodeGlobalMeta {
        std::string nodeName;
        std::string mediaName;
    };

    struct LinkGlobalMeta {
        uint32_t outputNodeId = 0;
        uint32_t inputNodeId  = 0;
    };

    struct BoundConsumerNode {
        BridgeService* service        = nullptr;
        uint32_t       id             = 0;
        pw_proxy*      proxy          = nullptr;
        spa_hook       nodeListener{};
        spa_hook       proxyListener{};
        bool           hasInfo        = false;
        bool           isCursorHelper = false;
        bool           active         = false;
    };

    pw_loop*     loop                 = nullptr;
    pw_context*  context              = nullptr;
    pw_core*     core                 = nullptr;
    pw_registry* registry             = nullptr;
    spa_hook     registryListener{};
    GSource*     fdSource             = nullptr;
    GSource*     keepAwakeSource      = nullptr;
    GSource*     rearmLockBlankSource = nullptr;
    bool         needsFlush           = false;
    bool         pwInitialized        = false;

    std::set<uint32_t>                                     trackedNodes;
    std::map<uint32_t, NodeGlobalMeta>                     availableNodeGlobals;
    std::map<uint32_t, LinkGlobalMeta>                     availableLinks;
    std::map<uint32_t, std::unique_ptr<BoundConsumerNode>> boundConsumers;

    static void destroyBoundConsumer(BoundConsumerNode& bc) {
        if (bc.proxy) {
            pw_proxy* p = bc.proxy;
            bc.proxy    = nullptr;
            spa_hook_remove(&bc.nodeListener);
            spa_hook_remove(&bc.proxyListener);
            pw_proxy_destroy(p);
        }
    }
};

BridgeService& BridgeService::instance() {
    static BridgeService inst;
    return inst;
}

BridgeService::BridgeService() = default;

BridgeService::~BridgeService() {
    stop();
}

void BridgeService::ensureMonitorsAwake(bool throttled) {
    int64_t now = g_get_monotonic_time();
    if (throttled && (now - lastInputDpmsCheckUs_ < 500'000))
        return;
    lastInputDpmsCheckUs_ = now;
    wakeHyprlandMonitorsIfNeeded();
}

void BridgeService::initPipeWireWatch() {
    if (pwWatch_ || !mainCtx_)
        return;

    pw_init(nullptr, nullptr);

    auto state = std::make_unique<PwWatchState>();
    state->pwInitialized = true;
    state->loop          = pw_loop_new(nullptr);
    if (!state->loop) {
        pw_deinit();
        return;
    }

    state->context = pw_context_new(state->loop, nullptr, 0);
    if (!state->context) {
        pw_loop_destroy(state->loop);
        pw_deinit();
        return;
    }

    state->core = pw_context_connect(state->context, nullptr, 0);
    if (!state->core) {
        pw_context_destroy(state->context);
        pw_loop_destroy(state->loop);
        pw_deinit();
        return;
    }

    state->registry = pw_core_get_registry(state->core, PW_VERSION_REGISTRY, 0);
    if (!state->registry) {
        pw_core_disconnect(state->core);
        pw_context_destroy(state->context);
        pw_loop_destroy(state->loop);
        pw_deinit();
        return;
    }

    pwWatch_ = std::move(state);

    static pw_registry_events s_regEvents{};
    s_regEvents.version = PW_VERSION_REGISTRY_EVENTS;
    s_regEvents.global  = [](void* data, uint32_t id, uint32_t, const char* type, uint32_t, const spa_dict* props) {
        auto* self = static_cast<BridgeService*>(data);
        if (!self->pwWatch_ || !type)
            return;
        if (std::strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
            PwWatchState::NodeGlobalMeta meta;
            if (props) {
                if (const char* nn = spa_dict_lookup(props, PW_KEY_NODE_NAME))
                    meta.nodeName = nn;
                if (const char* mn = spa_dict_lookup(props, PW_KEY_MEDIA_NAME))
                    meta.mediaName = mn;
            }
            self->pwWatch_->availableNodeGlobals[id] = std::move(meta);
            self->syncPipeWireNodeBindings();
        } else if (std::strcmp(type, PW_TYPE_INTERFACE_Link) == 0) {
            uint32_t outNode = parseSpaDictUint32(props, PW_KEY_LINK_OUTPUT_NODE);
            uint32_t inNode  = parseSpaDictUint32(props, PW_KEY_LINK_INPUT_NODE);
            if (outNode != 0 && inNode != 0) {
                self->pwWatch_->availableLinks[id] = PwWatchState::LinkGlobalMeta{
                    .outputNodeId = outNode,
                    .inputNodeId  = inNode,
                };
                self->syncPipeWireNodeBindings();
            }
        }
    };
    s_regEvents.global_remove = [](void* data, uint32_t id) {
        auto* self = static_cast<BridgeService*>(data);
        if (!self->pwWatch_)
            return;
        size_t erasedNodes = self->pwWatch_->availableNodeGlobals.erase(id);
        size_t erasedLinks = self->pwWatch_->availableLinks.erase(id);
        if (erasedNodes > 0 || erasedLinks > 0) {
            self->syncPipeWireNodeBindings();
        }
    };

    pw_registry_add_listener(pwWatch_->registry, &pwWatch_->registryListener, &s_regEvents, this);

    pw_loop_enter(pwWatch_->loop);

    int pwFd = pw_loop_get_fd(pwWatch_->loop);
    if (pwFd >= 0) {
        pwWatch_->fdSource = g_unix_fd_source_new(pwFd, static_cast<GIOCondition>(G_IO_IN | G_IO_ERR | G_IO_HUP));
        g_source_set_callback(pwWatch_->fdSource, G_SOURCE_FUNC(pipeWireFdCallback), this, nullptr);
        g_source_attach(pwWatch_->fdSource, mainCtx_);
    }

    do {
        pwWatch_->needsFlush = false;
        pw_loop_iterate(pwWatch_->loop, 0);
    } while (pwWatch_ && pwWatch_->loop && pwWatch_->needsFlush);
}

void BridgeService::shutdownPipeWireWatch() {
    if (!pwWatch_)
        return;

    if (pwWatch_->rearmLockBlankSource) {
        g_source_destroy(pwWatch_->rearmLockBlankSource);
        g_source_unref(pwWatch_->rearmLockBlankSource);
        pwWatch_->rearmLockBlankSource = nullptr;
    }
    if (pwWatch_->keepAwakeSource) {
        g_source_destroy(pwWatch_->keepAwakeSource);
        g_source_unref(pwWatch_->keepAwakeSource);
        pwWatch_->keepAwakeSource = nullptr;
    }
    if (pwWatch_->fdSource) {
        g_source_destroy(pwWatch_->fdSource);
        g_source_unref(pwWatch_->fdSource);
        pwWatch_->fdSource = nullptr;
    }

    for (auto& [id, bc] : pwWatch_->boundConsumers)
        PwWatchState::destroyBoundConsumer(*bc);
    pwWatch_->boundConsumers.clear();

    if (pwWatch_->registry) {
        spa_hook_remove(&pwWatch_->registryListener);
        pw_proxy_destroy(reinterpret_cast<pw_proxy*>(pwWatch_->registry));
        pwWatch_->registry = nullptr;
    }
    if (pwWatch_->core) {
        pw_core_disconnect(pwWatch_->core);
        pwWatch_->core = nullptr;
    }
    if (pwWatch_->context) {
        pw_context_destroy(pwWatch_->context);
        pwWatch_->context = nullptr;
    }
    if (pwWatch_->loop) {
        pw_loop_leave(pwWatch_->loop);
        pw_loop_destroy(pwWatch_->loop);
        pwWatch_->loop = nullptr;
    }

    bool doDeinit = pwWatch_->pwInitialized;
    pwWatch_.reset();
    if (doDeinit)
        pw_deinit();
}

bool BridgeService::onPipeWireFd(GIOCondition cond) {
    if (!pwWatch_ || !pwWatch_->loop || (cond & (G_IO_ERR | G_IO_HUP))) {
        if (pwWatch_)
            pwWatch_->fdSource = nullptr;
        shutdownPipeWireWatch();
        return false;
    }
    do {
        pwWatch_->needsFlush = false;
        pw_loop_iterate(pwWatch_->loop, 0);
    } while (pwWatch_ && pwWatch_->loop && pwWatch_->needsFlush);
    return true;
}

void BridgeService::trackPipeWireNode(uint32_t nodeId) {
    if (!pwWatch_ || nodeId == 0)
        return;
    pwWatch_->trackedNodes.insert(nodeId);
    syncPipeWireNodeBindings();
    while (pwWatch_ && pwWatch_->loop && pwWatch_->needsFlush) {
        pwWatch_->needsFlush = false;
        pw_loop_iterate(pwWatch_->loop, 0);
    }
}

void BridgeService::untrackPipeWireNode(uint32_t nodeId) {
    if (!pwWatch_ || nodeId == 0)
        return;
    pwWatch_->trackedNodes.erase(nodeId);
    syncPipeWireNodeBindings();
    while (pwWatch_ && pwWatch_->loop && pwWatch_->needsFlush) {
        pwWatch_->needsFlush = false;
        pw_loop_iterate(pwWatch_->loop, 0);
    }
}

bool BridgeService::hasActiveVideoConsumer() const {
    if (!pwWatch_)
        return false;
    for (const auto& [id, bc] : pwWatch_->boundConsumers) {
        if (bc->active)
            return true;
    }
    return false;
}

void BridgeService::onRearmLockBlankTimeout() {
    if (pwWatch_ && pwWatch_->rearmLockBlankSource) {
        g_source_unref(pwWatch_->rearmLockBlankSource);
        pwWatch_->rearmLockBlankSource = nullptr;
    }
    if (!hasActiveVideoConsumer()) {
        rearmOmarchyLockBlankAsync();
    }
}

void BridgeService::updatePipeWireKeepAwake() {
    if (!pwWatch_)
        return;

    bool anyActive = hasActiveVideoConsumer();

    if (anyActive) {
        if (pwWatch_->rearmLockBlankSource) {
            g_source_destroy(pwWatch_->rearmLockBlankSource);
            g_source_unref(pwWatch_->rearmLockBlankSource);
            pwWatch_->rearmLockBlankSource = nullptr;
        }
        if (!pwWatch_->keepAwakeSource && mainCtx_) {
            pwWatch_->keepAwakeSource = g_timeout_source_new_seconds(2);
            g_source_set_callback(pwWatch_->keepAwakeSource, pipeWireKeepAwakeCallback, this, nullptr);
            g_source_attach(pwWatch_->keepAwakeSource, mainCtx_);
        }
    } else if (pwWatch_->keepAwakeSource) {
        g_source_destroy(pwWatch_->keepAwakeSource);
        g_source_unref(pwWatch_->keepAwakeSource);
        pwWatch_->keepAwakeSource = nullptr;

        if (!pwWatch_->rearmLockBlankSource && mainCtx_) {
            pwWatch_->rearmLockBlankSource = g_timeout_source_new(1200);
            g_source_set_callback(pwWatch_->rearmLockBlankSource, pipeWireRearmLockBlankCallback, this, nullptr);
            g_source_attach(pwWatch_->rearmLockBlankSource, mainCtx_);
        }
    }
}

void BridgeService::syncPipeWireNodeBindings() {
    if (!pwWatch_ || !pwWatch_->registry)
        return;

    std::set<uint32_t> desiredConsumers;
    for (const auto& [linkId, link] : pwWatch_->availableLinks) {
        if (pwWatch_->trackedNodes.contains(link.outputNodeId) &&
            pwWatch_->availableNodeGlobals.contains(link.inputNodeId)) {
            desiredConsumers.insert(link.inputNodeId);
        }
    }

    bool removedActive = false;
    for (auto it = pwWatch_->boundConsumers.begin(); it != pwWatch_->boundConsumers.end();) {
        uint32_t id = it->first;
        if (!desiredConsumers.contains(id)) {
            if (it->second->active)
                removedActive = true;
            PwWatchState::destroyBoundConsumer(*it->second);
            it                   = pwWatch_->boundConsumers.erase(it);
            pwWatch_->needsFlush = true;
        } else {
            ++it;
        }
    }
    if (removedActive)
        updatePipeWireKeepAwake();

    static pw_node_events s_consumerNodeEvents{};
    s_consumerNodeEvents.version = PW_VERSION_NODE_EVENTS;
    s_consumerNodeEvents.info    = [](void* data, const pw_node_info* info) {
        auto* bc = static_cast<PwWatchState::BoundConsumerNode*>(data);
        if (!bc || !bc->service || !info)
            return;

        if (info->props) {
            if (isPassiveCursorHelperName(spa_dict_lookup(info->props, PW_KEY_MEDIA_NAME)) ||
                isPassiveCursorHelperName(spa_dict_lookup(info->props, PW_KEY_NODE_NAME))) {
                bc->isCursorHelper = true;
            }
        }
        bc->hasInfo = true;

        bool nowActive = !bc->isCursorHelper &&
                         (info->state != PW_NODE_STATE_SUSPENDED && info->state != PW_NODE_STATE_ERROR);
        if (nowActive && !bc->active) {
            bc->active = true;
            bc->service->ensureMonitorsAwake(false);
            bc->service->updatePipeWireKeepAwake();
        } else if (!nowActive && bc->active) {
            bc->active = false;
            bc->service->updatePipeWireKeepAwake();
        }
    };

    static pw_proxy_events s_consumerProxyEvents{};
    s_consumerProxyEvents.version = PW_VERSION_PROXY_EVENTS;
    s_consumerProxyEvents.destroy = [](void* data) {
        auto* bc = static_cast<PwWatchState::BoundConsumerNode*>(data);
        if (!bc || !bc->proxy)
            return;
        bc->proxy = nullptr;
        spa_hook_remove(&bc->nodeListener);
        spa_hook_remove(&bc->proxyListener);
    };

    for (uint32_t cid : desiredConsumers) {
        if (pwWatch_->boundConsumers.contains(cid))
            continue;

        auto* proxy = static_cast<pw_proxy*>(
            pw_registry_bind(pwWatch_->registry, cid, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0));
        if (!proxy)
            continue;

        auto bc     = std::make_unique<PwWatchState::BoundConsumerNode>();
        bc->service = this;
        bc->id      = cid;
        bc->proxy   = proxy;

        auto metaIt = pwWatch_->availableNodeGlobals.find(cid);
        if (metaIt != pwWatch_->availableNodeGlobals.end()) {
            if (isPassiveCursorHelperName(metaIt->second.nodeName.c_str()) ||
                isPassiveCursorHelperName(metaIt->second.mediaName.c_str())) {
                bc->isCursorHelper = true;
            }
        }

        pw_node_add_listener(reinterpret_cast<pw_node*>(proxy), &bc->nodeListener, &s_consumerNodeEvents, bc.get());
        pw_proxy_add_listener(proxy, &bc->proxyListener, &s_consumerProxyEvents, bc.get());
        pwWatch_->boundConsumers[cid] = std::move(bc);
        pwWatch_->needsFlush          = true;
    }
}

void BridgeService::start() {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true))
        return;

    {
        std::lock_guard<std::mutex> lk(loopMtx_);
        stopRequested_ = false;
    }

    worker_ = std::thread([this]() {
        try {
            workerLoop();
        } catch (...) {
        }
    });
}

void BridgeService::stop() {
    bool expected = true;
    if (!running_.compare_exchange_strong(expected, false))
        return;

    {
        std::lock_guard<std::mutex> lk(loopMtx_);
        stopRequested_ = true;
        if (mainLoop_ && mainCtx_) {
            GSource* quitSrc = g_idle_source_new();
            g_source_set_priority(quitSrc, G_PRIORITY_HIGH);
            g_source_set_callback(quitSrc, quitMainLoopIdleCallback, g_main_loop_ref(mainLoop_),
                                  reinterpret_cast<GDestroyNotify>(g_main_loop_unref));
            g_source_attach(quitSrc, mainCtx_);
            g_source_unref(quitSrc);
        } else if (mainCtx_) {
            g_main_context_wakeup(mainCtx_);
        }
    }

    if (worker_.joinable())
        worker_.join();
}

void BridgeService::syncStreamsFromMonitors() {
    if (cachedMonitors_.empty())
        return;

    for (auto& [spath, st] : streams_) {
        if (!st)
            continue;
        const MonitorInfo* targetMon = nullptr;
        for (const auto& m : cachedMonitors_) {
            if (m.connector == st->connector) {
                targetMon = &m;
                break;
            }
        }
        if (!targetMon)
            targetMon = &cachedMonitors_.front();

        st->posX      = targetMon->x;
        st->posY      = targetMon->y;
        st->width     = targetMon->width;
        st->height    = targetMon->height;
        st->scale     = targetMon->scale;
        st->transform = targetMon->transform;
    }
}

void BridgeService::refreshCachedMonitors() {
    xwaylandForceZeroScaling_ = queryHyprlandXWaylandForceZeroScaling();
    auto fresh                = queryHyprlandMonitors();
    if (!fresh.empty()) {
        cachedMonitors_ = std::move(fresh);
    } else if (cachedMonitors_.empty()) {
        MonitorInfo fallback;
        fallback.connector   = "eDP-1";
        fallback.vendor      = "Generic";
        fallback.product     = "Display";
        fallback.serial      = "0";
        fallback.description = "Default Display";
        fallback.width       = 1920;
        fallback.height      = 1080;
        fallback.refreshRate = 60.0;
        fallback.scale       = 1.0;
        fallback.isBuiltin   = true;
        fallback.modes.push_back(MonitorMode{
            .id          = "1920x1080@60.00",
            .width       = 1920,
            .height      = 1080,
            .refreshRate = 60.0,
            .isCurrent   = true,
            .isPreferred = true,
        });
        cachedMonitors_.push_back(std::move(fallback));
    }
    syncStreamsFromMonitors();
}

void BridgeService::connectHyprEventSocket() {
    std::string dir = resolveHyprlandSocketDir();
    if (dir.empty())
        return;
    std::string sockPath = dir + "/.socket2.sock";
    if (sockPath.size() >= sizeof(sockaddr_un::sun_path))
        return;

    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return;

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, sockPath.c_str(), sockPath.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        ::close(fd);
        return;
    }

    hyprEventFd_     = fd;
    hyprEventSource_ = g_unix_fd_source_new(fd, static_cast<GIOCondition>(G_IO_IN | G_IO_ERR | G_IO_HUP));
    g_source_set_callback(hyprEventSource_, G_SOURCE_FUNC(hyprEventCallback), this, nullptr);
    g_source_attach(hyprEventSource_, mainCtx_);
}

bool BridgeService::onHyprEventFd(GIOCondition cond) {
    if (hyprEventFd_ < 0 || (cond & (G_IO_ERR | G_IO_HUP))) {
        if (hyprEventFd_ >= 0) {
            ::close(hyprEventFd_);
            hyprEventFd_ = -1;
        }
        hyprEventSource_ = nullptr;
        return false;
    }

    char    buf[4096];
    ssize_t n = ::recv(hyprEventFd_, buf, sizeof(buf) - 1, 0);
    if (n <= 0)
        return true;
    buf[n] = '\0';

    if (std::strstr(buf, "dpms>>0") && hasActiveVideoConsumer()) {
        ensureMonitorsAwake(false);
    }

    if (std::strstr(buf, "monitoradded>>") || std::strstr(buf, "monitoraddedv2>>") ||
        std::strstr(buf, "monitorremoved>>") || std::strstr(buf, "monitorremovedv2>>") ||
        std::strstr(buf, "configreloaded>>")) {
        ++displaySerial_;
        refreshCachedMonitors();
        if (conn_) {
            g_dbus_connection_emit_signal(conn_, nullptr, "/org/gnome/Mutter/DisplayConfig",
                                          "org.gnome.Mutter.DisplayConfig", "MonitorsChanged", nullptr, nullptr);
        }
    }
    return true;
}

bool BridgeService::registerRootObjects() {
    auto parseXml = [](const char* xml) -> GDBusNodeInfo* {
        GError*        err  = nullptr;
        GDBusNodeInfo* info = g_dbus_node_info_new_for_xml(xml, &err);
        if (err)
            g_error_free(err);
        return info;
    };

    displayNode_   = parseXml(kDisplayXml);
    rdRootNode_    = parseXml(kRdRootXml);
    rdSessionNode_ = parseXml(kRdSessionXml);
    scRootNode_    = parseXml(kScRootXml);
    scSessionNode_ = parseXml(kScSessionXml);
    scStreamNode_  = parseXml(kScStreamXml);

    if (!displayNode_ || !rdRootNode_ || !rdSessionNode_ || !scRootNode_ || !scSessionNode_ || !scStreamNode_)
        return false;

    displayRegId_ = g_dbus_connection_register_object(
        conn_, "/org/gnome/Mutter/DisplayConfig", displayNode_->interfaces[0], &kDisplayVTable, this, nullptr, nullptr);
    rdRootRegId_ = g_dbus_connection_register_object(
        conn_, "/org/gnome/Mutter/RemoteDesktop", rdRootNode_->interfaces[0], &kRdRootVTable, this, nullptr, nullptr);
    scRootRegId_ = g_dbus_connection_register_object(
        conn_, "/org/gnome/Mutter/ScreenCast", scRootNode_->interfaces[0], &kScRootVTable, this, nullptr, nullptr);

    return displayRegId_ != 0 && rdRootRegId_ != 0 && scRootRegId_ != 0;
}

void BridgeService::unregisterAllObjects(bool closingFromUnload) {
    for (auto& [path, st] : streams_) {
        closeStreamPortal(*st);
        if (conn_ && st->regId != 0) {
            g_dbus_connection_unregister_object(conn_, st->regId);
            st->regId = 0;
        }
    }
    streams_.clear();

    for (auto& [path, sc] : scSessions_) {
        if (conn_ && !sc->closed) {
            g_dbus_connection_emit_signal(conn_, nullptr, sc->objectPath.c_str(),
                                          "org.gnome.Mutter.ScreenCast.Session", "Closed", nullptr, nullptr);
        }
        if (conn_ && sc->regId != 0) {
            g_dbus_connection_unregister_object(conn_, sc->regId);
            sc->regId = 0;
        }
    }
    scSessions_.clear();

    for (auto& [path, rd] : rdSessions_) {
        if (conn_ && !rd->closed) {
            g_dbus_connection_emit_signal(conn_, nullptr, rd->objectPath.c_str(),
                                          "org.gnome.Mutter.RemoteDesktop.Session", "Closed", nullptr, nullptr);
        }
        if (conn_ && rd->regId != 0) {
            g_dbus_connection_unregister_object(conn_, rd->regId);
            rd->regId = 0;
        }
    }
    rdSessions_.clear();

    if (!closingFromUnload)
        virtualInput_.releaseAll();
    virtualInput_.shutdownImmediate();

    if (conn_) {
        if (displayRegId_) {
            g_dbus_connection_unregister_object(conn_, displayRegId_);
            displayRegId_ = 0;
        }
        if (rdRootRegId_) {
            g_dbus_connection_unregister_object(conn_, rdRootRegId_);
            rdRootRegId_ = 0;
        }
        if (scRootRegId_) {
            g_dbus_connection_unregister_object(conn_, scRootRegId_);
            scRootRegId_ = 0;
        }
    }

    auto freeNode = [](GDBusNodeInfo*& n) {
        if (n) {
            g_dbus_node_info_unref(n);
            n = nullptr;
        }
    };
    freeNode(displayNode_);
    freeNode(rdRootNode_);
    freeNode(rdSessionNode_);
    freeNode(scRootNode_);
    freeNode(scSessionNode_);
    freeNode(scStreamNode_);
}

void BridgeService::workerLoop() {
    GMainContext* ctx  = g_main_context_new();
    GMainLoop*    loop = g_main_loop_new(ctx, FALSE);
    g_main_context_push_thread_default(ctx);

    {
        std::lock_guard<std::mutex> lk(loopMtx_);
        mainCtx_  = ctx;
        mainLoop_ = loop;
    }

    if (running_.load()) {
        GError* err  = nullptr;
        gchar*  addr = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, nullptr, &err);
        if (err) {
            g_error_free(err);
            err = nullptr;
        }
        std::string busAddr;
        if (addr && *addr) {
            busAddr = addr;
            g_free(addr);
        } else {
            const char* envAddr = std::getenv("DBUS_SESSION_BUS_ADDRESS");
            if (envAddr && *envAddr)
                busAddr = envAddr;
            else
                busAddr = std::format("unix:path=/run/user/{}/bus", ::geteuid());
        }

        conn_ = g_dbus_connection_new_for_address_sync(
            busAddr.c_str(),
            static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                              G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
            nullptr, nullptr, &err);
        if (err) {
            g_error_free(err);
            err = nullptr;
        }

        if (conn_) {
            g_dbus_connection_set_exit_on_close(conn_, FALSE);
            refreshCachedMonitors();
            if (registerRootObjects()) {
                requestBusName(conn_, "org.gnome.Mutter.DisplayConfig");
                requestBusName(conn_, "org.gnome.Mutter.RemoteDesktop");
                requestBusName(conn_, "org.gnome.Mutter.ScreenCast");
                connectHyprEventSocket();
                initPipeWireWatch();
                bool shouldRun = false;
                {
                    std::lock_guard<std::mutex> lk(loopMtx_);
                    shouldRun = !stopRequested_;
                }
                if (shouldRun)
                    g_main_loop_run(loop);
                releaseBusName(conn_, "org.gnome.Mutter.ScreenCast");
                releaseBusName(conn_, "org.gnome.Mutter.RemoteDesktop");
                releaseBusName(conn_, "org.gnome.Mutter.DisplayConfig");
            }
        }
    }

    if (hyprEventSource_) {
        g_source_destroy(hyprEventSource_);
        g_source_unref(hyprEventSource_);
        hyprEventSource_ = nullptr;
    }
    if (hyprEventFd_ >= 0) {
        ::close(hyprEventFd_);
        hyprEventFd_ = -1;
    }

    unregisterAllObjects(true);
    shutdownPipeWireWatch();

    if (conn_) {
        g_dbus_connection_flush_sync(conn_, nullptr, nullptr);
        g_dbus_connection_close_sync(conn_, nullptr, nullptr);
        g_object_unref(conn_);
        conn_ = nullptr;
    }

    {
        std::lock_guard<std::mutex> lk(loopMtx_);
        mainLoop_ = nullptr;
        mainCtx_  = nullptr;
    }

    g_main_context_pop_thread_default(ctx);
    g_main_loop_unref(loop);
    g_main_context_unref(ctx);
}

void BridgeService::handleDisplayMethod(GDBusMethodInvocation* inv, const char* method, GVariant* params) {
    if (std::strcmp(method, "GetCurrentState") == 0) {
        ensureMonitorsAwake(false);
        refreshCachedMonitors();

        GVariantBuilder monitorsBuilder;
        g_variant_builder_init(&monitorsBuilder, G_VARIANT_TYPE("a((ssss)a(siiddada{sv})a{sv})"));

        GVariantBuilder logicalBuilder;
        g_variant_builder_init(&logicalBuilder, G_VARIANT_TYPE("a(iiduba(ssss)a{sv})"));

        for (size_t idx = 0; idx < cachedMonitors_.size(); ++idx) {
            const auto& m = cachedMonitors_[idx];

            GVariantBuilder modesBuilder;
            g_variant_builder_init(&modesBuilder, G_VARIANT_TYPE("a(siiddada{sv})"));

            std::vector<double> baseScales = {1.0, 1.25, 1.5, 1.75, 2.0};
            bool                hasScale   = false;
            for (double s : baseScales) {
                if (std::fabs(s - m.scale) < 0.01) {
                    hasScale = true;
                    break;
                }
            }
            if (!hasScale) {
                baseScales.push_back(m.scale);
                std::sort(baseScales.begin(), baseScales.end());
            }

            for (const auto& mode : m.modes) {
                GVariantBuilder scalesBuilder;
                g_variant_builder_init(&scalesBuilder, G_VARIANT_TYPE("ad"));
                for (double s : baseScales)
                    g_variant_builder_add(&scalesBuilder, "d", s);

                GVariantBuilder modePropsBuilder;
                g_variant_builder_init(&modePropsBuilder, G_VARIANT_TYPE("a{sv}"));
                if (mode.isCurrent)
                    g_variant_builder_add(&modePropsBuilder, "{sv}", "is-current", g_variant_new_boolean(TRUE));
                if (mode.isPreferred)
                    g_variant_builder_add(&modePropsBuilder, "{sv}", "is-preferred", g_variant_new_boolean(TRUE));

                g_variant_builder_add(&modesBuilder, "(siiddada{sv})",
                                      mode.id.c_str(),
                                      mode.width,
                                      mode.height,
                                      mode.refreshRate,
                                      m.scale,
                                      &scalesBuilder,
                                      &modePropsBuilder);
            }

            GVariantBuilder monPropsBuilder;
            g_variant_builder_init(&monPropsBuilder, G_VARIANT_TYPE("a{sv}"));
            g_variant_builder_add(&monPropsBuilder, "{sv}", "display-name", g_variant_new_string(m.description.c_str()));
            g_variant_builder_add(&monPropsBuilder, "{sv}", "is-builtin", g_variant_new_boolean(m.isBuiltin ? TRUE : FALSE));

            g_variant_builder_add(&monitorsBuilder, "((ssss)a(siiddada{sv})a{sv})",
                                  m.connector.c_str(),
                                  m.vendor.c_str(),
                                  m.product.c_str(),
                                  m.serial.c_str(),
                                  &modesBuilder,
                                  &monPropsBuilder);

            GVariantBuilder logicalMonsList;
            g_variant_builder_init(&logicalMonsList, G_VARIANT_TYPE("a(ssss)"));
            g_variant_builder_add(&logicalMonsList, "(ssss)",
                                  m.connector.c_str(),
                                  m.vendor.c_str(),
                                  m.product.c_str(),
                                  m.serial.c_str());

            GVariantBuilder logicalProps;
            g_variant_builder_init(&logicalProps, G_VARIANT_TYPE("a{sv}"));

            g_variant_builder_add(&logicalBuilder, "(iiduba(ssss)a{sv})",
                                  m.x,
                                  m.y,
                                  m.scale,
                                  m.transform,
                                  idx == 0 ? TRUE : FALSE,
                                  &logicalMonsList,
                                  &logicalProps);
        }

        GVariantBuilder propsBuilder;
        g_variant_builder_init(&propsBuilder, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&propsBuilder, "{sv}", "layout-mode", g_variant_new_uint32(2));
        g_variant_builder_add(&propsBuilder, "{sv}", "supports-changing-layout-mode", g_variant_new_boolean(FALSE));
        g_variant_builder_add(&propsBuilder, "{sv}", "global-scale-required", g_variant_new_boolean(FALSE));

        g_dbus_method_invocation_return_value(
            inv, g_variant_new("(ua((ssss)a(siiddada{sv})a{sv})a(iiduba(ssss)a{sv})a{sv})",
                               displaySerial_, &monitorsBuilder, &logicalBuilder, &propsBuilder));
        return;
    }

    if (std::strcmp(method, "ApplyMonitorsConfig") == 0) {
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        return;
    }

    g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", "Unknown method");
}

GVariant* BridgeService::handleDisplayGetProp(const char* prop) {
    if (std::strcmp(prop, "PowerSaveMode") == 0)
        return g_variant_new_int32(0);
    if (std::strcmp(prop, "ApplyMonitorsConfigAllowed") == 0)
        return g_variant_new_boolean(TRUE);
    return nullptr;
}

void BridgeService::handleRdRootMethod(GDBusMethodInvocation* inv, const char* method, GVariant*) {
    if (std::strcmp(method, "CreateSession") == 0) {
        uint64_t id   = nextId_++;
        auto     sess = std::make_unique<RdSessionState>();
        sess->objectPath = std::format("/org/gnome/Mutter/RemoteDesktop/Session/u{}", id);
        sess->sessionId  = std::format("uuyc-rd-{}", id);
        sess->regId      = g_dbus_connection_register_object(
            conn_, sess->objectPath.c_str(), rdSessionNode_->interfaces[0], &kRdSessionVTable, this, nullptr, nullptr);
        std::string path = sess->objectPath;
        rdSessions_[path] = std::move(sess);

        g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", path.c_str()));
        return;
    }

    g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", "Unknown method");
}

GVariant* BridgeService::handleRdRootGetProp(const char* prop) {
    if (std::strcmp(prop, "SupportedDeviceTypes") == 0)
        return g_variant_new_uint32(7);
    if (std::strcmp(prop, "Version") == 0)
        return g_variant_new_int32(1);
    return nullptr;
}

bool BridgeService::startStreamPortal(StreamState& st) {
    if (st.started && st.pwNodeId != 0)
        return true;

    uint64_t    id       = nextId_++;
    uint64_t    ts       = static_cast<uint64_t>(g_get_monotonic_time());
    pid_t       pid      = ::getpid();
    std::string tag      = std::format("p{}_{}_{}", pid, ts, id);
    std::string reqPath  = std::format("/org/freedesktop/portal/desktop/request/uuyc/r_{}", tag);
    std::string sessPath = std::format("/org/freedesktop/portal/desktop/session/uuyc/s_{}", tag);

    GVariantBuilder emptyOpts;
    g_variant_builder_init(&emptyOpts, G_VARIANT_TYPE("a{sv}"));

    GError*   err = nullptr;
    GVariant* r1  = g_dbus_connection_call_sync(
        conn_,
        "org.freedesktop.impl.portal.desktop.hyprland",
        "/org/freedesktop/portal/desktop",
        "org.freedesktop.impl.portal.ScreenCast",
        "CreateSession",
        g_variant_new("(oosa{sv})", reqPath.c_str(), sessPath.c_str(), "uuyc.hyprland.bridge", &emptyOpts),
        G_VARIANT_TYPE("(ua{sv})"),
        G_DBUS_CALL_FLAGS_NONE,
        5000,
        nullptr,
        &err);
    if (err || !r1) {
        if (err)
            g_error_free(err);
        return false;
    }
    uint32_t resp1 = 1;
    g_variant_get_child(r1, 0, "u", &resp1);
    g_variant_unref(r1);
    if (resp1 != 0)
        return false;

    st.xdphSessionPath = sessPath;

    // Embedded cursor (2) unless caller explicitly asked for hidden (0 -> 1)
    uint32_t xdphCursor = (st.cursorMode == 0) ? 1u : 2u;

    GVariantBuilder restoreDict;
    g_variant_builder_init(&restoreDict, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&restoreDict, "{sv}", "output", g_variant_new_string(st.connector.c_str()));
    g_variant_builder_add(&restoreDict, "{sv}", "withCursor", g_variant_new_uint32(xdphCursor));
    g_variant_builder_add(&restoreDict, "{sv}", "timeIssued", g_variant_new_uint64(static_cast<uint64_t>(std::time(nullptr))));
    g_variant_builder_add(&restoreDict, "{sv}", "token", g_variant_new_string("uuyc-hyprland-bridge"));

    GVariant* restoreVariant = g_variant_new("(suv)", "hyprland", 3u, g_variant_builder_end(&restoreDict));

    GVariantBuilder selectOpts;
    g_variant_builder_init(&selectOpts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&selectOpts, "{sv}", "restore_data", restoreVariant);

    std::string reqPath2 = std::format("/org/freedesktop/portal/desktop/request/uuyc/r_{}_sel", tag);
    GVariant*   r2       = g_dbus_connection_call_sync(
        conn_,
        "org.freedesktop.impl.portal.desktop.hyprland",
        "/org/freedesktop/portal/desktop",
        "org.freedesktop.impl.portal.ScreenCast",
        "SelectSources",
        g_variant_new("(oosa{sv})", reqPath2.c_str(), sessPath.c_str(), "uuyc.hyprland.bridge", &selectOpts),
        G_VARIANT_TYPE("(ua{sv})"),
        G_DBUS_CALL_FLAGS_NONE,
        5000,
        nullptr,
        &err);
    if (err || !r2) {
        if (err)
            g_error_free(err);
        closeStreamPortal(st);
        return false;
    }
    uint32_t resp2 = 1;
    g_variant_get_child(r2, 0, "u", &resp2);
    g_variant_unref(r2);
    if (resp2 != 0) {
        closeStreamPortal(st);
        return false;
    }

    GVariantBuilder startOpts;
    g_variant_builder_init(&startOpts, G_VARIANT_TYPE("a{sv}"));
    std::string reqPath3 = std::format("/org/freedesktop/portal/desktop/request/uuyc/r_{}_start", tag);
    GVariant*   r3       = g_dbus_connection_call_sync(
        conn_,
        "org.freedesktop.impl.portal.desktop.hyprland",
        "/org/freedesktop/portal/desktop",
        "org.freedesktop.impl.portal.ScreenCast",
        "Start",
        g_variant_new("(oossa{sv})", reqPath3.c_str(), sessPath.c_str(), "uuyc.hyprland.bridge", "", &startOpts),
        G_VARIANT_TYPE("(ua{sv})"),
        G_DBUS_CALL_FLAGS_NONE,
        5000,
        nullptr,
        &err);
    if (err || !r3) {
        if (err)
            g_error_free(err);
        closeStreamPortal(st);
        return false;
    }

    uint32_t  resp3   = 1;
    GVariant* results = nullptr;
    g_variant_get(r3, "(u@a{sv})", &resp3, &results);
    g_variant_unref(r3);
    if (resp3 != 0 || !results) {
        if (results)
            g_variant_unref(results);
        closeStreamPortal(st);
        return false;
    }

    uint32_t  foundNode = 0;
    GVariant* streamsV  = g_variant_lookup_value(results, "streams", G_VARIANT_TYPE("a(ua{sv})"));
    if (streamsV && g_variant_n_children(streamsV) > 0) {
        GVariant* first = g_variant_get_child_value(streamsV, 0);
        GVariant* sdict = nullptr;
        g_variant_get(first, "(u@a{sv})", &foundNode, &sdict);
        if (sdict) {
            int32_t sw = 0, sh = 0;
            if (g_variant_lookup(sdict, "size", "(ii)", &sw, &sh) && sw > 0 && sh > 0) {
                st.width  = sw;
                st.height = sh;
            }
            g_variant_unref(sdict);
        }
        g_variant_unref(first);
    }
    if (streamsV)
        g_variant_unref(streamsV);
    g_variant_unref(results);

    if (foundNode == 0) {
        closeStreamPortal(st);
        return false;
    }

    st.pwNodeId = foundNode;
    st.started  = true;
    trackPipeWireNode(foundNode);
    return true;
}

void BridgeService::closeStreamPortal(StreamState& st) {
    if (st.pwNodeId != 0)
        untrackPipeWireNode(st.pwNodeId);
    if (!st.xdphSessionPath.empty() && conn_) {
        GError*   err = nullptr;
        GVariant* res = g_dbus_connection_call_sync(
            conn_,
            "org.freedesktop.impl.portal.desktop.hyprland",
            st.xdphSessionPath.c_str(),
            "org.freedesktop.impl.portal.Session",
            "Close",
            nullptr,
            nullptr,
            G_DBUS_CALL_FLAGS_NONE,
            2000,
            nullptr,
            &err);
        if (err)
            g_error_free(err);
        if (res)
            g_variant_unref(res);
    }
    st.xdphSessionPath.clear();
    st.started  = false;
    st.stopped  = true;
    st.pwNodeId = 0;
}

void BridgeService::stopScSession(const std::string& scPath, bool emitClosed) {
    auto it = scSessions_.find(scPath);
    if (it == scSessions_.end())
        return;

    auto sc = std::move(it->second);
    scSessions_.erase(it);

    for (const auto& spath : sc->streamPaths) {
        auto sit = streams_.find(spath);
        if (sit != streams_.end()) {
            closeStreamPortal(*sit->second);
            if (conn_ && sit->second->regId != 0)
                g_dbus_connection_unregister_object(conn_, sit->second->regId);
            streams_.erase(sit);
        }
    }

    if (emitClosed && conn_ && !sc->closed) {
        sc->closed = true;
        g_dbus_connection_emit_signal(conn_, nullptr, sc->objectPath.c_str(),
                                      "org.gnome.Mutter.ScreenCast.Session", "Closed", nullptr, nullptr);
    }
    if (conn_ && sc->regId != 0)
        g_dbus_connection_unregister_object(conn_, sc->regId);
}

void BridgeService::stopRdSession(const std::string& rdPath, bool emitClosed) {
    auto it = rdSessions_.find(rdPath);
    if (it == rdSessions_.end())
        return;

    auto rd = std::move(it->second);
    rdSessions_.erase(it);

    // Stop any linked ScreenCast session(s)
    std::vector<std::string> linkedSc;
    for (const auto& [scPath, sc] : scSessions_) {
        if (sc->linkedRdSessionId == rd->sessionId)
            linkedSc.push_back(scPath);
    }
    for (const auto& scPath : linkedSc)
        stopScSession(scPath, true);

    virtualInput_.releaseAll();

    if (emitClosed && conn_ && !rd->closed) {
        rd->closed = true;
        g_dbus_connection_emit_signal(conn_, nullptr, rd->objectPath.c_str(),
                                      "org.gnome.Mutter.RemoteDesktop.Session", "Closed", nullptr, nullptr);
    }
    if (conn_ && rd->regId != 0)
        g_dbus_connection_unregister_object(conn_, rd->regId);
}

void BridgeService::handleRdSessionMethod(const std::string& objPath, GDBusMethodInvocation* inv, const char* method, GVariant* params) {
    auto it = rdSessions_.find(objPath);
    if (it == rdSessions_.end()) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.gnome.Mutter.RemoteDesktop.Error", "No such session");
        return;
    }

    if (std::strcmp(method, "Start") == 0) {
        ensureMonitorsAwake(false);
        virtualInput_.ensureConnected(mainCtx_);
        it->second->started = true;

        std::vector<StreamState*> toEmit;
        for (auto& [scPath, sc] : scSessions_) {
            if (sc->linkedRdSessionId == it->second->sessionId) {
                sc->started = true;
                for (const auto& spath : sc->streamPaths) {
                    auto sit = streams_.find(spath);
                    if (sit != streams_.end() && !sit->second->started) {
                        if (!startStreamPortal(*sit->second)) {
                            g_dbus_method_invocation_return_dbus_error(
                                inv, "org.gnome.Mutter.ScreenCast.Error", "Failed to start portal ScreenCast stream");
                            return;
                        }
                        toEmit.push_back(sit->second.get());
                    }
                }
            }
        }

        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));

        for (StreamState* st : toEmit) {
            g_dbus_connection_emit_signal(conn_, nullptr, st->objectPath.c_str(),
                                          "org.gnome.Mutter.ScreenCast.Stream", "PipeWireStreamAdded",
                                          g_variant_new("(u)", st->pwNodeId), nullptr);
        }
        return;
    }

    if (std::strcmp(method, "Stop") == 0) {
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        stopRdSession(objPath, true);
        return;
    }

    if (std::strcmp(method, "SelectDevices") == 0) {
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        return;
    }

    if (std::strcmp(method, "NotifyKeyboardKeycode") == 0) {
        ensureMonitorsAwake(true);
        uint32_t keycode = 0;
        gboolean state   = FALSE;
        g_variant_get(params, "(ub)", &keycode, &state);
        virtualInput_.ensureConnected(mainCtx_);
        virtualInput_.key(keycode, state != FALSE);
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        return;
    }

    if (std::strcmp(method, "NotifyKeyboardKeysym") == 0) {
        ensureMonitorsAwake(true);
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        return;
    }

    if (std::strcmp(method, "NotifyPointerButton") == 0) {
        ensureMonitorsAwake(true);
        int32_t  button = 0;
        gboolean state  = FALSE;
        g_variant_get(params, "(ib)", &button, &state);
        virtualInput_.ensureConnected(mainCtx_);
        virtualInput_.pointerButton(button, state != FALSE);
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        return;
    }

    if (std::strcmp(method, "NotifyPointerMotionRelative") == 0) {
        ensureMonitorsAwake(true);
        double dx = 0.0, dy = 0.0;
        g_variant_get(params, "(dd)", &dx, &dy);
        virtualInput_.ensureConnected(mainCtx_);
        virtualInput_.pointerMotionRelative(dx, dy);
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        return;
    }

    if (std::strcmp(method, "NotifyPointerMotionAbsolute") == 0) {
        ensureMonitorsAwake(true);
        const char* streamArg = nullptr;
        double      x = 0.0, y = 0.0;
        g_variant_get(params, "(&sdd)", &streamArg, &x, &y);

        virtualInput_.ensureConnected(mainCtx_);

        std::string connector = "eDP-1";
        double      monX      = 0.0;
        double      monY      = 0.0;
        int32_t     physW     = 1920;
        int32_t     physH     = 1080;
        double      scale     = 1.0;
        uint32_t    transform = 0;

        StreamState* matched = nullptr;
        if (streamArg && *streamArg) {
            auto sit = streams_.find(streamArg);
            if (sit != streams_.end()) {
                matched = sit->second.get();
            } else {
                for (auto& [sp, st] : streams_) {
                    if (st->connector == streamArg) {
                        matched = st.get();
                        break;
                    }
                }
            }
        }
        if (!matched && !streams_.empty())
            matched = streams_.begin()->second.get();

        if (matched) {
            connector = matched->connector;
            monX      = matched->posX;
            monY      = matched->posY;
            physW     = matched->width;
            physH     = matched->height;
            scale     = matched->scale;
            transform = matched->transform;
        } else if (!cachedMonitors_.empty()) {
            const auto& m = cachedMonitors_.front();
            connector     = m.connector;
            monX          = m.x;
            monY          = m.y;
            physW         = m.width;
            physH         = m.height;
            scale         = m.scale;
            transform     = m.transform;
        }

        double logicalW      = 1920.0;
        double logicalH      = 1080.0;
        double localLogicalX = x;
        double localLogicalY = y;
        mapStreamCoordsToLogical(x, y, physW, physH, scale, transform, xwaylandForceZeroScaling_,
                                 logicalW, logicalH, localLogicalX, localLogicalY);

        double minX = monX, minY = monY, maxX = monX + logicalW, maxY = monY + logicalH;
        for (const auto& m : cachedMonitors_) {
            bool   rot = (m.transform % 2u) == 1u;
            double sc  = (m.scale > 0.1) ? m.scale : 1.0;
            double lw  = static_cast<double>(rot ? m.height : m.width) / sc;
            double lh  = static_cast<double>(rot ? m.width : m.height) / sc;
            minX       = std::min<double>(minX, m.x);
            minY       = std::min<double>(minY, m.y);
            maxX       = std::max<double>(maxX, m.x + lw);
            maxY       = std::max<double>(maxY, m.y + lh);
        }

        virtualInput_.pointerMotionAbsolute(connector, localLogicalX, localLogicalY, logicalW, logicalH,
                                            (monX + localLogicalX) - minX, (monY + localLogicalY) - minY,
                                            std::max(1.0, maxX - minX), std::max(1.0, maxY - minY));
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        return;
    }

    if (std::strcmp(method, "NotifyPointerAxis") == 0) {
        ensureMonitorsAwake(true);
        double   dx = 0.0, dy = 0.0;
        uint32_t flags = 0;
        g_variant_get(params, "(ddu)", &dx, &dy, &flags);
        virtualInput_.ensureConnected(mainCtx_);
        virtualInput_.pointerAxis(dx, dy, flags);
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        return;
    }

    if (std::strcmp(method, "NotifyPointerAxisDiscrete") == 0) {
        ensureMonitorsAwake(true);
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        return;
    }

    g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", "Unknown method");
}

GVariant* BridgeService::handleRdSessionGetProp(const std::string& objPath, const char* prop) {
    auto it = rdSessions_.find(objPath);
    if (it == rdSessions_.end())
        return nullptr;

    if (std::strcmp(prop, "SessionId") == 0)
        return g_variant_new_string(it->second->sessionId.c_str());
    if (std::strcmp(prop, "CapsLockState") == 0)
        return g_variant_new_boolean(virtualInput_.capsLockState() ? TRUE : FALSE);
    if (std::strcmp(prop, "NumLockState") == 0)
        return g_variant_new_boolean(virtualInput_.numLockState() ? TRUE : FALSE);
    return nullptr;
}

void BridgeService::handleScRootMethod(GDBusMethodInvocation* inv, const char* method, GVariant* params) {
    if (std::strcmp(method, "CreateSession") == 0) {
        std::string linkedRdId;
        if (params) {
            GVariant*   props = g_variant_get_child_value(params, 0);
            const char* rdId  = nullptr;
            if (props && g_variant_lookup(props, "remote-desktop-session-id", "&s", &rdId) && rdId)
                linkedRdId = rdId;
            if (props)
                g_variant_unref(props);
        }

        uint64_t id   = nextId_++;
        auto     sess = std::make_unique<ScSessionState>();
        sess->objectPath        = std::format("/org/gnome/Mutter/ScreenCast/Session/u{}", id);
        sess->linkedRdSessionId = linkedRdId;
        sess->regId             = g_dbus_connection_register_object(
            conn_, sess->objectPath.c_str(), scSessionNode_->interfaces[0], &kScSessionVTable, this, nullptr, nullptr);

        std::string path  = sess->objectPath;
        scSessions_[path] = std::move(sess);

        g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", path.c_str()));
        return;
    }

    g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", "Unknown method");
}

GVariant* BridgeService::handleScRootGetProp(const char* prop) {
    if (std::strcmp(prop, "Version") == 0)
        return g_variant_new_int32(4);
    return nullptr;
}

void BridgeService::handleScSessionMethod(const std::string& objPath, GDBusMethodInvocation* inv, const char* method, GVariant* params) {
    auto it = scSessions_.find(objPath);
    if (it == scSessions_.end()) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.gnome.Mutter.ScreenCast.Error", "No such session");
        return;
    }

    if (std::strcmp(method, "RecordMonitor") == 0) {
        const char* connectorArg = nullptr;
        GVariant*   props        = nullptr;
        g_variant_get(params, "(&s@a{sv})", &connectorArg, &props);

        uint32_t cursorMode = 2;
        if (props) {
            g_variant_lookup(props, "cursor-mode", "u", &cursorMode);
            g_variant_unref(props);
        }

        refreshCachedMonitors();
        const MonitorInfo* targetMon = nullptr;
        if (connectorArg && *connectorArg) {
            for (const auto& m : cachedMonitors_) {
                if (m.connector == connectorArg) {
                    targetMon = &m;
                    break;
                }
            }
        }
        if (!targetMon && !cachedMonitors_.empty())
            targetMon = &cachedMonitors_.front();

        uint64_t id = nextId_++;
        auto     st = std::make_unique<StreamState>();
        st->objectPath    = std::format("/org/gnome/Mutter/ScreenCast/Stream/u{}", id);
        st->scSessionPath = objPath;
        st->cursorMode    = cursorMode;
        if (targetMon) {
            st->connector = targetMon->connector;
            st->posX      = targetMon->x;
            st->posY      = targetMon->y;
            st->width     = targetMon->width;
            st->height    = targetMon->height;
            st->scale     = targetMon->scale;
            st->transform = targetMon->transform;
        } else {
            st->connector = (connectorArg && *connectorArg) ? connectorArg : "eDP-1";
        }

        st->regId = g_dbus_connection_register_object(
            conn_, st->objectPath.c_str(), scStreamNode_->interfaces[0], &kScStreamVTable, this, nullptr, nullptr);

        std::string spath = st->objectPath;
        it->second->streamPaths.push_back(spath);
        streams_[spath] = std::move(st);

        g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", spath.c_str()));
        return;
    }

    if (std::strcmp(method, "Start") == 0) {
        ensureMonitorsAwake(false);
        it->second->started = true;
        std::vector<StreamState*> toEmit;
        for (const auto& spath : it->second->streamPaths) {
            auto sit = streams_.find(spath);
            if (sit != streams_.end() && !sit->second->started) {
                if (!startStreamPortal(*sit->second)) {
                    g_dbus_method_invocation_return_dbus_error(
                        inv, "org.gnome.Mutter.ScreenCast.Error", "Failed to start portal ScreenCast stream");
                    return;
                }
                toEmit.push_back(sit->second.get());
            }
        }

        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        for (StreamState* st : toEmit) {
            g_dbus_connection_emit_signal(conn_, nullptr, st->objectPath.c_str(),
                                          "org.gnome.Mutter.ScreenCast.Stream", "PipeWireStreamAdded",
                                          g_variant_new("(u)", st->pwNodeId), nullptr);
        }
        return;
    }

    if (std::strcmp(method, "Stop") == 0) {
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        stopScSession(objPath, true);
        return;
    }

    g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", "Unknown method");
}

void BridgeService::handleScStreamMethod(const std::string& objPath, GDBusMethodInvocation* inv, const char* method, GVariant*) {
    auto it = streams_.find(objPath);
    if (it == streams_.end()) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.gnome.Mutter.ScreenCast.Error", "No such stream");
        return;
    }

    if (std::strcmp(method, "Start") == 0) {
        ensureMonitorsAwake(false);
        bool wasStarted = it->second->started;
        if (!startStreamPortal(*it->second)) {
            g_dbus_method_invocation_return_dbus_error(
                inv, "org.gnome.Mutter.ScreenCast.Error", "Failed to start portal ScreenCast stream");
            return;
        }
        uint32_t nodeId = it->second->pwNodeId;
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        if (!wasStarted && nodeId != 0) {
            g_dbus_connection_emit_signal(conn_, nullptr, objPath.c_str(),
                                          "org.gnome.Mutter.ScreenCast.Stream", "PipeWireStreamAdded",
                                          g_variant_new("(u)", nodeId), nullptr);
        }
        return;
    }

    if (std::strcmp(method, "Stop") == 0) {
        closeStreamPortal(*it->second);
        g_dbus_method_invocation_return_value(inv, g_variant_new("()"));
        return;
    }

    g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", "Unknown method");
}

GVariant* BridgeService::handleScStreamGetProp(const std::string& objPath, const char* prop) {
    auto it = streams_.find(objPath);
    if (it == streams_.end())
        return nullptr;

    if (std::strcmp(prop, "Parameters") == 0) {
        ensureMonitorsAwake(false);
        refreshCachedMonitors();
        int32_t targetW = it->second->width;
        int32_t targetH = it->second->height;
        computeMonitorStreamTargetSize(it->second->width, it->second->height, it->second->scale,
                                       it->second->transform, xwaylandForceZeroScaling_, targetW, targetH);
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&b, "{sv}", "position", g_variant_new("(ii)", it->second->posX, it->second->posY));
        g_variant_builder_add(&b, "{sv}", "size", g_variant_new("(ii)", targetW, targetH));
        g_variant_builder_add(&b, "{sv}", "mapping-id", g_variant_new_string(it->second->connector.c_str()));
        return g_variant_builder_end(&b);
    }
    return nullptr;
}

} // namespace uuyc_bridge
