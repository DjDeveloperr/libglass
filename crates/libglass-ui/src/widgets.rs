//! Ergonomic immediate-mode Liquid Glass UI widgets built on `GpuRenderer` + `DrawList`.

use crate::artwork::DecodedImage;
use crate::renderer::text::{FontFace, FontWeight};
use crate::renderer::{DrawList, GpuRenderer, RectInstance, TexInstance};
use crate::text_input::TextInput;
use libglass::{GlassRegion, Material, Theme};

/// Immediate-mode drawing helper wrapping a `DrawList`, `GpuRenderer`, and `Theme`.
pub struct GlassCanvas<'a> {
    pub draw: &'a mut DrawList,
    pub renderer: &'a mut GpuRenderer,
    pub theme: &'a Theme,
    pub clip: [f32; 4],
}

impl<'a> GlassCanvas<'a> {
    pub fn new(draw: &'a mut DrawList, renderer: &'a mut GpuRenderer, theme: &'a Theme) -> Self {
        Self {
            draw,
            renderer,
            theme,
            clip: [0.0; 4],
        }
    }

    pub fn set_clip(&mut self, clip: [f32; 4]) {
        self.clip = clip;
    }

    pub fn clear_clip(&mut self) {
        self.clip = [0.0; 4];
    }

    /// Configure the primary Liquid Glass surface uniform AND return a matching
    /// `libglass::GlassRegion` ready to publish to `libglass_hypr.so`!
    pub fn set_glass_card(
        &mut self,
        canvas_w: f32,
        canvas_h: f32,
        x: f32,
        y: f32,
        w: f32,
        h: f32,
        radius: f32,
        material: Material,
    ) -> GlassRegion {
        let shape_n = if (radius - h * 0.5).abs() < 1.5 {
            2.0
        } else {
            2.32
        };
        let region = GlassRegion::preset(material, self.theme.is_light)
            .with_window_size(canvas_w, canvas_h)
            .with_rect(x, y, w, h)
            .with_radius(radius)
            .with_shape_n(shape_n)
            .with_tint(self.theme.glass_tint);

        self.draw.glass.canvas_size = [canvas_w, canvas_h];
        self.draw.glass.glass_pos = [x, y];
        self.draw.glass.glass_size = [w, h];
        self.draw.glass.radii = region.radii;
        self.draw.glass.shape_n = region.shape_n;
        self.draw.glass.opacity = region.opacity;
        self.draw.glass.scale = region.scale;
        self.draw.glass.dpi_scale = self.renderer.dpi_scale;
        self.draw.glass.is_light = if self.theme.is_light { 1.0 } else { 0.0 };
        self.draw.glass.has_backdrop = if self.renderer.has_backdrop { 1.0 } else { 0.0 };
        self.draw.glass.shadow_strength = region.shadow_strength;
        self.draw.glass.spec_power = region.spec_power;
        self.draw.glass.tint = region.tint;
        self.draw.glass.accent = self.theme.accent;
        region
    }

    /// Draw a continuous-corner rectangle or frosted glass pill.
    pub fn rect(
        &mut self,
        x: f32,
        y: f32,
        w: f32,
        h: f32,
        radius: f32,
        color: [f32; 4],
        border_color: [f32; 4],
        border_width: f32,
        spec_alpha: f32,
    ) {
        self.draw.rects.push(RectInstance {
            rect: [x, y, w, h],
            color,
            border_color,
            clip_rect: self.clip,
            params: [radius, border_width, spec_alpha, 2.32],
        });
    }

    /// Draw a frosted hairline divider.
    pub fn divider(&mut self, x: f32, y: f32, w: f32) {
        self.rect(x, y, w, 1.0, 0.0, self.theme.divider, [0.0; 4], 0.0, 0.0);
    }

    /// Draw single-line text and return its measured width in logical px.
    pub fn text(
        &mut self,
        x: f32,
        y: f32,
        text: &str,
        size: f32,
        face: FontFace,
        weight: FontWeight,
        color: [f32; 4],
        max_width: Option<f32>,
    ) -> f32 {
        let (glyphs, w, _) =
            self.renderer
                .text
                .layout_line(&self.renderer.queue, text, size, face, weight, max_width);
        let gamma = if self.theme.is_light { 0.85 } else { 0.78 };
        for g in glyphs {
            self.draw.glyphs.push(TexInstance {
                rect: [x + g.x, y + g.y, g.w, g.h],
                uv_rect: g.uv,
                color,
                clip_rect: self.clip,
                params: [0.0, 0.0, gamma, 0.0],
            });
        }
        w
    }

    /// Draw a rounded RGBA image / artwork quad from the icon atlas.
    pub fn image(&mut self, key: &str, img: &DecodedImage, x: f32, y: f32, w: f32, h: f32, radius: f32) {
        let entry = self
            .renderer
            .icons
            .insert(&self.renderer.queue, key.to_string(), img);
        if let Some(e) = entry {
            self.draw.icons.push(TexInstance {
                rect: [x, y, w, h],
                uv_rect: e.uv,
                color: [1.0, 1.0, 1.0, 1.0],
                clip_rect: self.clip,
                params: [1.0, radius, 1.0, 0.0],
            });
        }
    }

    /// Draw a frosted Liquid Glass pill badge and return its width.
    pub fn pill(&mut self, x: f32, y: f32, h: f32, label: &str, active: bool) -> f32 {
        let font_size = 12.5;
        let tw = self
            .renderer
            .text
            .measure_line(label, font_size, FontFace::Sans, FontWeight::Medium);
        let w = tw + 22.0;
        let fill = if active {
            self.theme.pill_active
        } else {
            self.theme.pill_fill
        };
        let spec = if active { 0.42 } else { 0.16 };
        self.rect(x, y, w, h, h * 0.5, fill, [0.0; 4], 0.0, spec);
        let text_color = if active {
            self.theme.fg
        } else {
            self.theme.fg_secondary
        };
        let ty = y + (h - font_size * 1.25) * 0.5;
        self.text(
            x + 11.0,
            ty,
            label,
            font_size,
            FontFace::Sans,
            FontWeight::Medium,
            text_color,
            None,
        );
        w
    }

    /// Draw a horizontal tab strip and return the total width consumed.
    pub fn tab_strip(&mut self, x: f32, y: f32, labels: &[&str], active_idx: usize) -> f32 {
        let mut cx = x;
        for (i, label) in labels.iter().enumerate() {
            let w = self.pill(cx, y, 28.0, label, i == active_idx);
            cx += w + 6.0;
        }
        cx - x
    }

    /// Draw a native single-line `TextInput` with selection highlight, blinking caret, and placeholder.
    pub fn text_field(
        &mut self,
        x: f32,
        y: f32,
        w: f32,
        h: f32,
        font_size: f32,
        input: &TextInput,
        placeholder: &str,
    ) {
        let ty = y + (h - font_size * 1.25) * 0.5;
        if input.text.is_empty() {
            self.text(
                x,
                ty,
                placeholder,
                font_size,
                FontFace::Sans,
                FontWeight::Regular,
                self.theme.fg_muted,
                Some(w),
            );
        } else {
            if let Some((a, b)) = input.selection_range() {
                let x0 = self.renderer.text.measure_line(
                    &input.text[..a],
                    font_size,
                    FontFace::Sans,
                    FontWeight::Regular,
                );
                let x1 = self.renderer.text.measure_line(
                    &input.text[..b],
                    font_size,
                    FontFace::Sans,
                    FontWeight::Regular,
                );
                let sel_w = (x1 - x0).max(2.0).min((w - x0).max(0.0));
                let sel_color = [
                    self.theme.accent[0],
                    self.theme.accent[1],
                    self.theme.accent[2],
                    if self.theme.is_light { 0.28 } else { 0.34 },
                ];
                self.rect(x + x0, y + (h - font_size * 1.35) * 0.5, sel_w, font_size * 1.35, 4.0, sel_color, [0.0; 4], 0.0, 0.0);
            }
            self.text(
                x,
                ty,
                &input.text,
                font_size,
                FontFace::Sans,
                FontWeight::Regular,
                self.theme.fg,
                Some(w),
            );
        }

        if input.cursor_visible() {
            let prefix = &input.text[..input.cursor.min(input.text.len())];
            let cx = x + self
                .renderer
                .text
                .measure_line(prefix, font_size, FontFace::Sans, FontWeight::Regular)
                .min(w);
            let ch = font_size * 1.25;
            self.rect(
                cx,
                y + (h - ch) * 0.5,
                2.0,
                ch,
                1.0,
                self.theme.accent,
                [0.0; 4],
                0.0,
                0.0,
            );
        }
    }

    /// Draw a sleek selectable list row with title, subtitle, and optional right badge.
    pub fn list_row(
        &mut self,
        x: f32,
        y: f32,
        w: f32,
        h: f32,
        title: &str,
        subtitle: &str,
        badge: Option<&str>,
        selected: bool,
    ) {
        if selected {
            self.rect(x, y, w, h, 12.0, self.theme.selection, [0.0; 4], 0.0, 0.26);
        }
        let mut right_pad = 14.0;
        if let Some(b) = badge {
            let bw = self
                .renderer
                .text
                .measure_line(b, 11.5, FontFace::Sans, FontWeight::Medium)
                + 18.0;
            let bx = x + w - bw - 12.0;
            let by = y + (h - 22.0) * 0.5;
            self.rect(bx, by, bw, 22.0, 11.0, self.theme.pill_fill, [0.0; 4], 0.0, 0.14);
            self.text(
                bx + 9.0,
                by + 3.5,
                b,
                11.5,
                FontFace::Sans,
                FontWeight::Medium,
                self.theme.fg_secondary,
                None,
            );
            right_pad = bw + 24.0;
        }
        let text_w = (w - 28.0 - right_pad).max(40.0);
        self.text(
            x + 14.0,
            y + 9.0,
            title,
            14.5,
            FontFace::Sans,
            FontWeight::Medium,
            self.theme.fg,
            Some(text_w),
        );
        self.text(
            x + 14.0,
            y + 28.5,
            subtitle,
            12.0,
            FontFace::Sans,
            FontWeight::Regular,
            self.theme.fg_muted,
            Some(text_w),
        );
    }

    /// Draw a smooth Liquid Glass progress bar (`progress` in `0.0..=1.0`).
    pub fn progress_bar(&mut self, x: f32, y: f32, w: f32, h: f32, progress: f32) {
        let p = progress.clamp(0.0, 1.0);
        self.rect(x, y, w, h, h * 0.5, self.theme.pill_fill, [0.0; 4], 0.0, 0.0);
        if p > 0.005 {
            self.rect(
                x,
                y,
                (w * p).max(h),
                h,
                h * 0.5,
                self.theme.accent,
                [0.0; 4],
                0.0,
                0.20,
            );
        }
    }
}
