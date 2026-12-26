//! Runnable showcase for `libglass` + `libglass-ui`.
//!
//! Renders a crisp Liquid Glass palette card using `GlassCanvas` over a synthetic
//! high-contrast dark/vibrant backdrop and saves a PNG (`--output <path>`, default `glass-demo.png`).

use libglass::{Material, Theme};
use libglass_ui::{DrawList, FontFace, FontWeight, GlassCanvas, GpuRenderer, TextInput};

fn make_synthetic_backdrop(w: u32, h: u32) -> Vec<u8> {
    let mut out = vec![0u8; (w * h * 4) as usize];
    for y in 0..h {
        let ny = y as f32 / h as f32;
        for x in 0..w {
            let nx = x as f32 / w as f32;
            // Deep obsidian desktop with vibrant sunset + cyan light blooms
            let d1 = ((nx - 0.24).powi(2) + (ny - 0.35).powi(2)).sqrt();
            let d2 = ((nx - 0.78).powi(2) + (ny - 0.62).powi(2)).sqrt();
            let d3 = ((nx - 0.52).powi(2) + (ny - 0.18).powi(2)).sqrt();
            let b1 = (-d1 * d1 * 9.5).exp();
            let b2 = (-d2 * d2 * 8.0).exp();
            let b3 = (-d3 * d3 * 12.0).exp();

            let r = (0.04 + b1 * 0.85 + b3 * 0.22).clamp(0.0, 1.0);
            let g = (0.045 + b1 * 0.28 + b2 * 0.42 + b3 * 0.52).clamp(0.0, 1.0);
            let b = (0.065 + b1 * 0.14 + b2 * 0.88 + b3 * 0.90).clamp(0.0, 1.0);

            let idx = ((y * w + x) * 4) as usize;
            out[idx] = (r * 255.0) as u8;
            out[idx + 1] = (g * 255.0) as u8;
            out[idx + 2] = (b * 255.0) as u8;
            out[idx + 3] = 255;
        }
    }
    out
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().collect();
    let out_path = args
        .windows(2)
        .find(|w| w[0] == "--output" || w[0] == "-o")
        .map(|w| w[1].clone())
        .unwrap_or_else(|| "glass-demo.png".to_string());

    let dpi = 2.0_f32;
    let canvas_w = 760.0_f32;
    let canvas_h = 460.0_f32;
    let phys_w = (canvas_w * dpi) as u32;
    let phys_h = (canvas_h * dpi) as u32;

    let theme = Theme::load_omarchy();
    let mut renderer = GpuRenderer::new_offscreen(dpi)?;
    let backdrop = make_synthetic_backdrop(phys_w, phys_h);

    let mut input = TextInput::with_text("Liquid Glass Toolkit");
    input.selection_anchor = Some(7);
    input.cursor = 12;

    let mut draw = DrawList::default();
    let card_x = 40.0;
    let card_y = 36.0;
    let card_w = canvas_w - 80.0;
    let card_h = canvas_h - 72.0;

    {
        let mut ui = GlassCanvas::new(&mut draw, &mut renderer, &theme);
        ui.set_glass_card(
            canvas_w,
            canvas_h,
            card_x,
            card_y,
            card_w,
            card_h,
            26.0,
            Material::Hud,
        );
        ui.draw.glass.has_backdrop = 1.0;

        // Top input bar
        ui.text_field(
            card_x + 22.0,
            card_y + 12.0,
            card_w - 160.0,
            40.0,
            19.0,
            &input,
            "Type a command...",
        );
        ui.pill(card_x + card_w - 122.0, card_y + 18.0, 28.0, "libglass v0.1", true);
        ui.divider(card_x + 16.0, card_y + 62.0, card_w - 32.0);

        // Material tabs
        ui.tab_strip(
            card_x + 20.0,
            card_y + 74.0,
            &["HUD", "Popover", "Sidebar", "Window"],
            0,
        );

        // Selectable list rows
        let rows = [
            (
                "Unified Hyprland Compositor Engine",
                "Uniform Gaussian frost · per-corner continuous SDF · 240 Hz zero-copy",
                Some("GLES3"),
                true,
            ),
            (
                "Header-Only C99 / C++20 & Rust SHM SDK",
                "Lock-free /dev/shm/libglass-<uid> multi-region protocol",
                Some("ABI v1"),
                false,
            ),
            (
                "wgpu + cosmic-text UI Toolkit",
                "Critically-damped springs · native text selection · async artwork cache",
                Some("Rust"),
                false,
            ),
        ];
        for (i, (title, sub, badge, sel)) in rows.iter().enumerate() {
            ui.list_row(
                card_x + 14.0,
                card_y + 116.0 + i as f32 * 58.0,
                card_w - 28.0,
                52.0,
                title,
                sub,
                *badge,
                *sel,
            );
        }

        // Bottom live status / progress bar
        ui.divider(card_x + 16.0, card_y + card_h - 68.0, card_w - 32.0);
        ui.text(
            card_x + 22.0,
            card_y + card_h - 54.0,
            "Optical Refraction · C² Bevel · Focus-Aware Hairline Rim",
            12.0,
            FontFace::Mono,
            FontWeight::Regular,
            theme.fg_muted,
            Some(card_w - 44.0),
        );
        ui.progress_bar(card_x + 22.0, card_y + card_h - 26.0, card_w - 44.0, 6.0, 0.72);
    }

    let rgba = renderer.render_offscreen_rgba(phys_w, phys_h, Some(&backdrop), &draw)?;
    image::save_buffer(&out_path, &rgba, phys_w, phys_h, image::ColorType::Rgba8)?;
    println!("Saved {out_path} ({phys_w}x{phys_h})");
    Ok(())
}
