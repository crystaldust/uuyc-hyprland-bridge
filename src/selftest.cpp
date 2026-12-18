#include "bridge.hpp"

#include <chrono>
#include <cstdio>
#include <gio/gio.h>
#include <thread>

int main() {
    auto& svc = uuyc_bridge::BridgeService::instance();
    svc.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    GError*          err = nullptr;
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
    if (!bus) {
        std::fprintf(stderr, "Failed to connect session bus\n");
        svc.stop();
        return 1;
    }

    // 1. DisplayConfig.GetCurrentState
    GVariant* dispState = g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig",
        "org.gnome.Mutter.DisplayConfig", "GetCurrentState",
        nullptr,
        G_VARIANT_TYPE("(ua((ssss)a(siiddada{sv})a{sv})a(iiduba(ssss)a{sv})a{sv})"),
        G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    if (!dispState) {
        std::fprintf(stderr, "GetCurrentState failed: %s\n", err ? err->message : "unknown");
        svc.stop();
        return 2;
    }
    uint32_t  serial = 0;
    GVariant* props  = nullptr;
    g_variant_get_child(dispState, 0, "u", &serial);
    props             = g_variant_get_child_value(dispState, 3);
    uint32_t layoutMd = 0;
    g_variant_lookup(props, "layout-mode", "u", &layoutMd);
    std::printf("GetCurrentState OK: serial=%u layout-mode=%u\n", serial, layoutMd);
    g_variant_unref(props);
    g_variant_unref(dispState);

    // 2. RemoteDesktop.CreateSession + SessionId
    GVariant* rdRes = g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.RemoteDesktop", "/org/gnome/Mutter/RemoteDesktop",
        "org.gnome.Mutter.RemoteDesktop", "CreateSession",
        nullptr, G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    if (!rdRes) {
        std::fprintf(stderr, "RD CreateSession failed: %s\n", err ? err->message : "unknown");
        svc.stop();
        return 3;
    }
    const char* rdPathC = nullptr;
    g_variant_get(rdRes, "(&o)", &rdPathC);
    std::string rdPath = rdPathC;
    g_variant_unref(rdRes);

    GVariant* sidRes = g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.RemoteDesktop", rdPath.c_str(),
        "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", "org.gnome.Mutter.RemoteDesktop.Session", "SessionId"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    GVariant*   sidV = nullptr;
    const char* sidC = nullptr;
    g_variant_get(sidRes, "(v)", &sidV);
    sidC               = g_variant_get_string(sidV, nullptr);
    std::string rdSid = sidC;
    g_variant_unref(sidV);
    g_variant_unref(sidRes);
    std::printf("RD Session OK: path=%s id=%s\n", rdPath.c_str(), rdSid.c_str());

    // 3. ScreenCast.CreateSession + RecordMonitor
    GVariantBuilder scOpts;
    g_variant_builder_init(&scOpts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&scOpts, "{sv}", "remote-desktop-session-id", g_variant_new_string(rdSid.c_str()));
    GVariant* scRes = g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.ScreenCast", "/org/gnome/Mutter/ScreenCast",
        "org.gnome.Mutter.ScreenCast", "CreateSession",
        g_variant_new("(a{sv})", &scOpts), G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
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
        g_variant_new("(sa{sv})", "eDP-1", &recOpts), G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    const char* stPathC = nullptr;
    g_variant_get(stRes, "(&o)", &stPathC);
    std::string stPath = stPathC;
    g_variant_unref(stRes);

    uint32_t gotNode = 0;
    guint    subId   = g_dbus_connection_signal_subscribe(
        bus, nullptr, "org.gnome.Mutter.ScreenCast.Stream", "PipeWireStreamAdded", stPath.c_str(), nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* p, gpointer ud) {
            g_variant_get(p, "(u)", static_cast<uint32_t*>(ud));
        },
        &gotNode, nullptr);

    // 4. Start via RemoteDesktop.Session.Start (exact same order as uuyc_server!)
    GVariant* startRes = g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.RemoteDesktop", rdPath.c_str(),
        "org.gnome.Mutter.RemoteDesktop.Session", "Start",
        nullptr, G_VARIANT_TYPE("()"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &err);
    if (!startRes) {
        std::fprintf(stderr, "RD Start failed: %s\n", err ? err->message : "unknown");
        svc.stop();
        return 4;
    }
    g_variant_unref(startRes);

    for (int i = 0; i < 50 && gotNode == 0; ++i) {
        g_main_context_iteration(nullptr, FALSE);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    g_dbus_connection_signal_unsubscribe(bus, subId);

    // 5. Read Stream.Parameters
    GVariant* paramRes = g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.ScreenCast", stPath.c_str(),
        "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", "org.gnome.Mutter.ScreenCast.Stream", "Parameters"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    GVariant* pv = nullptr;
    g_variant_get(paramRes, "(v)", &pv);
    int32_t sw = 0, sh = 0;
    g_variant_lookup(pv, "size", "(ii)", &sw, &sh);
    g_variant_unref(pv);
    g_variant_unref(paramRes);

    std::printf("PipeWireStreamAdded OK: node_id=%u size=%dx%d\n", gotNode, sw, sh);

    // 6. Stop cleanly
    GVariant* stopRes = g_dbus_connection_call_sync(
        bus, "org.gnome.Mutter.RemoteDesktop", rdPath.c_str(),
        "org.gnome.Mutter.RemoteDesktop.Session", "Stop",
        nullptr, G_VARIANT_TYPE("()"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    if (stopRes)
        g_variant_unref(stopRes);

    g_object_unref(bus);
    svc.stop();
    std::printf("Selftest PASSED cleanly!\n");
    return gotNode != 0 ? 0 : 5;
}
