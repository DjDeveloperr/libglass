//! `libglass` — Thin Rust client SDK for the `libglass_hypr.so` real-time
//! Hyprland Liquid Glass compositor engine.
//!
//! Zero GPU or Wayland dependencies: link this crate into any GTK, Qt, Iced,
//! Slint, wgpu, or custom app to publish live Liquid Glass regions over
//! `/dev/shm/libglass-<euid>`.

pub mod shm;
pub mod theme;

pub use shm::{
    CAP_MULTI_REGION, CAP_PER_CORNER_SDF, CAP_UNIFORM_BLUR, CAP_WORKSPACE_SYNC, FLAG_ACTIVE,
    FLAG_EDGE_EXPAND, FLAG_FOCUS_RIM, FLAG_LIGHT, FLAG_MAGNIFY, FLAG_NO_RIM, FLAG_SHADOW,
    GlassBridge, GlassRegion, GlassSurface, LIBGLASS_MAGIC, LIBGLASS_MAX_REGIONS,
    LIBGLASS_VERSION, Material,
};
pub use theme::{Theme, parse_hex_rgb};
