# libglass for KDE Plasma 6 (`kde-plugin`)

Turns **KDE Plasma 6 / KWin** into a real-time **Liquid Glass** macOS-inspired desktop environment using the exact same `libglass` optical shader and `/dev/shm/libglass-<euid>` client protocol as `libglass_hypr.so`.

## What It Includes

| Component | Installed Target | Purpose |
| --- | --- | --- |
| **KWin 6 Effect** (`effect/`) | `kwin/effects/plugins/libglass.so` | Real-time GPU Liquid Glass compositor engine: hosts `/dev/shm/libglass-<euid>` + legacy `/dev/shm/orion-glass-<euid>`, replaces Plasma taskbar/panel backgrounds with Liquid Glass, upgrades `org_kde_kwin_blur` & glass titlebars into Liquid Glass, and clips all eligible KDE windows to **Apple Core Animation continuous corners** (`CONTINUOUS_K = 1.52866483`) with a focus-aware 360° hairline rim. |
| **KDecoration3 Window Decoration** (`decoration/`) | `org.kde.kdecoration3/org.kde.libglass.so` | **Unified macOS Liquid Glass titlebar** (`36px`, translucent glass harmonized with window palette, zero side/bottom borders, centered caption, ambient+contact shadow) and **authentic macOS traffic lights** on the left (group-hover vector glyphs, unfocused graphite dimming). |
| **Plasma 6 Desktop Theme** (`plasma-theme/libglass-aurora/`) | `share/plasma/desktoptheme/libglass-aurora` | Transparent optical shell for Plasma panels/taskbars and popups (Kickoff, KRunner, System Tray, Calendar, Notifications) so KWin's `libglass` GPU shader renders the real glass surface cleanly without opaque gray bleed. |
| **KWin Window Rules** (`config/libglass-kwinrulesrc`) | `share/libglass-kde/libglass-kwinrulesrc` | Keeps our native CSD apps (**Activity Monitor**, **Passwords**, **Cirrus**, **Spotlight**, **Lyra**) borderless so they never get duplicate titlebars, while standard KDE/Qt/GTK/XWayland windows get the unified macOS titlebar. |
| **Configurator CLI** (`libglass-kde-apply`) | `bin/libglass-kde-apply` | One-command `apply`, `status`, and `revert` for `kwinrc`, `plasmarc`, and `kwinrulesrc`. |

## Seamless Integration with Our Apps

Because `kwin/effects/plugins/libglass.so` exposes `/dev/shm/libglass-<euid>` with `plugin_alive = 1` (and legacy `/dev/shm/orion-glass-<euid>`), **Activity Monitor**, **Passwords**, **Cirrus**, **Spotlight**, **Lyra**, and any `cupertino-kit` / `libglass` app automatically detect live compositor glass and render per-region optical frost + $C^2$ Snell refraction + continuous corners on KDE Plasma 6 with **zero code changes**.

## Build & Install

Requires KDE Plasma 6 / KWin 6 development packages (`extra-cmake-modules`, `kwin`, `kdecoration`, `qt6-base`, `libepoxy`, `ninja`, `cmake`).

```bash
# Build only (verify compilation)
./install.sh --build-only

# Build, install system-wide, and activate KDE Liquid Glass DE preset
./install.sh --apply
```

### Manage Configuration

```bash
libglass-kde-apply apply --corner-radius 14 --titlebar-height 36
libglass-kde-apply status
libglass-kde-apply revert
```

### Tuning (`~/.config/kwinrc`)

```ini
[Effect-libglass]
RoundWindows=true
CornerRadius=14
GlassPanels=true
PanelCornerRadius=14
BlurStrength=1.0
FocusHairlineRim=true
GlassBlurBehind=true
GlassWindowClasses=foot,footclient,lyra,konsole,krunner

[org.kde.libglass]
TitleBarHeight=36
GlassTitleBar=true
UnifiedTitleBar=true
```
