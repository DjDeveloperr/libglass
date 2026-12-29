# libglass

Real-time 240 Hz **Liquid Glass** compositor engine for Hyprland, thin C99/C++20 & Rust client SDK, and reusable `wgpu` UI toolkit.

`libglass` unifies compositor-native Liquid Glass across launchers, browsers, terminals, music players, OSD flyouts, and custom desktop apps into a single optical engine and clean client protocol.

![libglass UI toolkit showcase](assets/showcase.png)

---

## Architecture

```
┌──────────────────────────────────────────────────────────────────────────────┐
│ Layer 3 · libglass-ui (Rust + wgpu + cosmic-text)                           │
│   Spring physics · Native TextInput · Continuous SDF Renderer · Widgets     │
│   Async ArtworkCache · Matching WGSL fallback shader                        │
├──────────────────────────────────────────────────────────────────────────────┤
│ Layer 2 · libglass Client SDK (include/libglass.h · crates/libglass)        │
│   Zero-dependency lock-free POSIX SHM client (`/dev/shm/libglass-<euid>`)   │
│   Material presets (Hud, Popover, Sidebar, Window) · Omarchy live Theme     │
├──────────────────────────────────────────────────────────────────────────────┤
│ Layer 1 · libglass_hypr.so (Hyprland 0.56.2 GLES3 Compositor Engine)        │
│   Single uniform separable Gaussian optical frost (zero inner blur cutoff!) │
│   Per-corner Apple Core Animation continuous SDF + semicircular capsule SDF │
│   C² curved-lip Snell refraction + chromatic dispersion + 360° hairline rim │
│   Workspace-slide (`m_renderOffset` + `m_floatingOffset`) & damage tracking │
└──────────────────────────────────────────────────────────────────────────────┘
```

### Optical Design

- **Zero Inner Blur Cutoff**: Single uniform separable Gaussian blur across 100% of the glass face, paired with smooth $C^2$ cubic-Hermite curved-lip Snell refraction + subtle prismatic RGB dispersion (`1/1.485`, `1/1.500`, `1/1.515`).
- **Per-Corner Continuous SDF**: One analytic SDF supports exact semicircular capsules (`shape_n = 2.0`), Apple Core Animation continuous corners (`CONTINUOUS_K = 1.52866483`), and mixed per-corner radii `[TL, TR, BR, BL]` (e.g. rounded outer window corners with a flush square inner sidebar divider).
- **Pure Smoked Crystal Absorption**: Dark mode absorbs bright light cleanly (`RGB = (0, 0, 0)`) without emitting gray haze over OLED black, with an adaptive bright-backdrop legibility guard.
- **Focus-Aware Hairline Rim**: 360° anisotropic Fresnel hairline rim with bright-backdrop damping and automatic unfocused dimming (`LIBGLASS_FLAG_FOCUS_RIM`).
- **Auto-Attach for Any App**: Any mapped window whose PID publishes an active region in `/dev/shm/libglass-<euid>` automatically receives compositor-native Liquid Glass—no per-app Hyprland rules required.

---

## Quick Start

### 1. Build & Install the Hyprland Plugin (`libglass_hypr.so`)

Requires Hyprland headers (`pkg-config hyprland`), `g++` (C++23), and GLESv2/EGL libraries.

```bash
make -C hypr-plugin
make -C hypr-plugin install   # installs to ~/.local/lib/libglass/libglass_hypr.so
hyprctl plugin load ~/.local/lib/libglass/libglass_hypr.so
```

To load automatically on startup (e.g. in `~/.config/hypr/autostart.lua` or `hyprland.conf`):

```lua
-- ~/.config/hypr/autostart.lua
exec-once = hyprctl plugin load ~/.local/lib/libglass/libglass_hypr.so
```

Built-in declarative rules are included out of the box for `foot`, `lyra`, `omarchy-osd`, and legacy `/dev/shm/orion-glass-<euid>` clients, alongside the generic `/dev/shm/libglass-<euid>` protocol.

### 2. Use the C99 / C++20 Header-Only SDK (`include/libglass.h`)

Drop `include/libglass.h` into any GTK, Qt, Electron, or native C/C++ app and link `-lrt`:

```c
#include "libglass.h"

LibGlassClient glass;
if (libglass_open(&glass)) {
    int slot = libglass_alloc_slot(&glass, /*surface_id=*/1);

    LibGlassRegion reg = libglass_region_preset(LIBGLASS_MATERIAL_SIDEBAR, /*is_light=*/false);
    reg.surface_id = 1;
    reg.win_w = 1440.0f;
    reg.win_h = 900.0f;
    reg.x = 0.0f;
    reg.y = 0.0f;
    reg.w = 240.0f;
    reg.h = 900.0f;
    libglass_update_slot(&glass, slot, &reg);

    // Query whether Hyprland is driving real-time glass:
    bool live = libglass_plugin_alive(&glass);
}
```

### 3. Use the Rust SDK (`crates/libglass`)

```rust
use libglass::{GlassRegion, GlassSurface, Material, Theme};

let theme = Theme::load_omarchy();
let glass = GlassSurface::open(1).expect("open /dev/shm/libglass-<uid>");

let region = GlassRegion::preset(Material::Hud, theme.is_light)
    .with_window_size(1040.0, 660.0)
    .with_rect(180.0, 18.0, 680.0, 56.0)
    .with_radius(28.0)
    .with_shape_n(2.0);

glass.update(&region);
```

### 4. Build a Full GPU UI with `crates/libglass-ui`

```bash
cargo test --workspace
cargo run --release -p glass-demo -- --output glass-demo.png
```

---

## Repository Layout

| Path | Description |
| --- | --- |
| `include/libglass.h` | Header-only C99 / C++20 SHM ABI & presets |
| `hypr-plugin/libglass_hypr.cpp` | Unified Hyprland GLES3 compositor engine |
| `kde-plugin/` | KDE Plasma 6 / KWin Liquid Glass effect, macOS KDecoration3 traffic-light titlebar, Plasma glass theme & CLI |
| `crates/libglass/` | Zero-GPU Rust client SDK & Omarchy theme loader |
| `crates/libglass-ui/` | Reusable `wgpu` + `cosmic-text` Liquid Glass UI toolkit |
| `examples/glass-demo/` | Offscreen Liquid Glass UI showcase |
| `tests/abi_test.cpp` | C++20 ABI layout & SHM roundtrip test |

## License

MIT — see [LICENSE](LICENSE).
