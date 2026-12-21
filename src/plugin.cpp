#include "bridge.hpp"

#include <hyprland/src/plugins/PluginAPI.hpp>

namespace {
HANDLE g_pluginHandle = nullptr;
}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    volatile auto keepHash = &__hyprland_api_get_client_hash;
    (void)keepHash;
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    g_pluginHandle = handle;
    try {
        uuyc_bridge::BridgeService::instance().start();
    } catch (...) {
    }
    return PLUGIN_DESCRIPTION_INFO{
        .name        = "uuyc-hyprland-bridge",
        .description = "D-Bus DisplayConfig/ScreenCast/RemoteDesktop adapter for UU Remote on Hyprland",
        .author      = "crystaldust",
        .version     = "0.1.2",
    };
}

APICALL EXPORT void PLUGIN_EXIT() {
    try {
        uuyc_bridge::BridgeService::instance().stop();
    } catch (...) {
    }
    g_pluginHandle = nullptr;
}
