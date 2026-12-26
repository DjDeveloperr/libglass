//! `libglass-ui` — Reusable `wgpu` + `cosmic-text` Liquid Glass UI toolkit.
//!
//! Pairs directly with the `libglass` SHM client SDK and `libglass_hypr.so`
//! Hyprland compositor engine, with a matching WGSL fallback shader for
//! offscreen rendering or non-Hyprland compositors.

pub mod artwork;
pub mod renderer;
pub mod spring;
pub mod text_input;
pub mod widgets;

pub use artwork::{ArtworkCache, DecodedImage, decode_image_file, rasterize_svg};
pub use libglass::{GlassBridge, GlassRegion, GlassSurface, Material, Theme};
pub use renderer::text::{FontFace, FontWeight, TextEngine};
pub use renderer::{DrawList, GlassUniform, GpuRenderer, IconAtlas, RectInstance, TexInstance};
pub use spring::Spring;
pub use text_input::TextInput;
pub use widgets::GlassCanvas;
