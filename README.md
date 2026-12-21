# uuyc-hyprland-bridge

In-process **Hyprland C++ plugin** that enables the official **NetEase UU Remote (`uuyc` / 网易UU远程)** Linux client to host remote desktop sessions natively on **Hyprland**.

## Why an In-Process Hyprland Plugin?

On Wayland, the official `uuyc_server` daemon only implements GNOME/Mutter's private remote-desktop D-Bus protocol and verifies compositor identity by comparing `SO_PEERCRED` on `$WAYLAND_DISPLAY` against the PID owning the Mutter D-Bus bus names. Because standalone helper processes run under a different PID, `uuyc_server` rejects them.

`uuyc-hyprland-bridge` loads directly into the `Hyprland` compositor process—satisfying `SO_PEERCRED` natively—and translates Mutter's D-Bus APIs to Hyprland/wlroots protocols:

- **`org.gnome.Mutter.DisplayConfig`** (`/org/gnome/Mutter/DisplayConfig`)
  - Reports live monitor topology, modes, refresh rates, scales, transforms, and physical dimensions from Hyprland IPC (`.socket.sock`).
  - Subscribes to Hyprland event socket (`.socket2.sock`) and emits `MonitorsChanged` dynamically on monitor hotplug, scale, or config reloads.
- **`org.gnome.Mutter.ScreenCast`** (`/org/gnome/Mutter/ScreenCast`)
  - Creates non-interactive PipeWire screen-capture streams per monitor via `xdg-desktop-portal-hyprland` (`restore_data` v3) without repeated share-picker prompts, with embedded cursor support.
  - Automatically wakes DPMS-blanked displays (and keeps them awake while a remote PipeWire stream is active) so remote sessions never stall waiting for an initial frame when the screen is locked and powered off.
- **`org.gnome.Mutter.RemoteDesktop`** (`/org/gnome/Mutter/RemoteDesktop`)
  - Injects keyboard keycodes/keysyms (with live XKB layout & CapsLock/NumLock tracking), mouse buttons, relative & multi-monitor absolute pointer motion, and smooth/discrete scroll events via `zwp_virtual_keyboard_v1` and `zwlr_virtual_pointer_v1`.

## Installation (Arch Linux / AUR)

Two AUR packages are available:

1. **All-in-one package** (bundles the official NetEase UU Remote Linux client + this Hyprland bridge plugin):
   ```bash
   yay -S uu-remote-official-bin-hyprland
   ```
2. **Companion plugin package** (if you already have `uu-remote-official-bin` installed):
   ```bash
   yay -S uu-remote-official-bin-hyprland-patch
   ```

Both install the plugin to `/usr/lib/uuyc-hyprland-bridge/uuyc-hyprland-bridge.so`.

## Loading the Plugin in Hyprland

### Standard `hyprland.conf`

Add to `~/.config/hypr/hyprland.conf`:

```ini
plugin = /usr/lib/uuyc-hyprland-bridge/uuyc-hyprland-bridge.so
```

### Omarchy (`hyprland.lua`)

Add to `~/.config/hypr/hyprland.lua`:

```lua
do
  local uuyc_bridge = "/usr/lib/uuyc-hyprland-bridge/uuyc-hyprland-bridge.so"
  local f = io.open(uuyc_bridge, "r")
  if f then
    f:close()
    hl.plugin.load(uuyc_bridge)
  end
end
```

To load immediately in a running session without logging out:

```bash
hyprctl plugin load /usr/lib/uuyc-hyprland-bridge/uuyc-hyprland-bridge.so
```

> **Note on Hyprland upgrades:** Hyprland enforces strict C++ ABI version matching for plugins. Whenever the `hyprland` package is upgraded, rebuild the AUR package (`yay -S --rebuild uu-remote-official-bin-hyprland` or `uu-remote-official-bin-hyprland-patch`) and reload Hyprland (`hyprctl reload`).

## Building from Source

### Dependencies

- `hyprland` (headers & `hyprland.pc`)
- `xdg-desktop-portal-hyprland` & `pipewire` / `libpipewire` (`libpipewire-0.3.pc`, screen capture & stream-state DPMS wake)
- `glib2`, `json-glib`, `wayland`, `libxkbcommon`
- `cmake`, `pkgconf`

### Build & Install

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build -j$(nproc)
sudo cmake --install build
```

## License

MIT
