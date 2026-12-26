//! Theme definitions and live Omarchy theme loader (`colors.toml`).

#[derive(Debug, Clone)]
pub struct Theme {
    pub is_light: bool,
    pub glass_tint: [f32; 4],
    pub fg: [f32; 4],
    pub fg_secondary: [f32; 4],
    pub fg_muted: [f32; 4],
    pub accent: [f32; 4],
    pub selection: [f32; 4],
    pub pill_fill: [f32; 4],
    pub pill_active: [f32; 4],
    pub divider: [f32; 4],
    pub green: [f32; 4],
}

impl Default for Theme {
    fn default() -> Self {
        Self::dark_default([0.902, 0.557, 0.051])
    }
}

impl Theme {
    pub fn dark_default(accent_rgb: [f32; 3]) -> Self {
        Self {
            is_light: false,
            glass_tint: [0.0, 0.0, 0.0, 0.44],
            fg: [0.97, 0.975, 0.99, 1.0],
            fg_secondary: [0.80, 0.82, 0.87, 0.95],
            fg_muted: [0.68, 0.71, 0.78, 0.90],
            accent: [accent_rgb[0], accent_rgb[1], accent_rgb[2], 1.0],
            selection: [1.0, 1.0, 1.0, 0.11],
            pill_fill: [1.0, 1.0, 1.0, 0.075],
            pill_active: [1.0, 1.0, 1.0, 0.16],
            divider: [1.0, 1.0, 1.0, 0.075],
            green: [0.30, 0.85, 0.52, 1.0],
        }
    }

    pub fn light_default(accent_rgb: [f32; 3]) -> Self {
        Self {
            is_light: true,
            glass_tint: [0.96, 0.97, 0.99, 0.48],
            fg: [0.09, 0.095, 0.11, 1.0],
            fg_secondary: [0.28, 0.30, 0.34, 0.92],
            fg_muted: [0.42, 0.44, 0.49, 0.85],
            accent: [accent_rgb[0], accent_rgb[1], accent_rgb[2], 1.0],
            selection: [0.0, 0.0, 0.0, 0.075],
            pill_fill: [1.0, 1.0, 1.0, 0.38],
            pill_active: [1.0, 1.0, 1.0, 0.78],
            divider: [0.0, 0.0, 0.0, 0.075],
            green: [0.12, 0.66, 0.36, 1.0],
        }
    }

    /// Load the active Omarchy theme from `~/.local/state/omarchy/current/theme/colors.toml`
    /// (falling back to `~/.config/omarchy/current/theme/colors.toml` and `Theme::default()`).
    pub fn load_omarchy() -> Self {
        let Some(home) = dirs::home_dir() else {
            return Self::default();
        };
        let candidates = [
            home.join(".local/state/omarchy/current/theme/colors.toml"),
            home.join(".config/omarchy/current/theme/colors.toml"),
        ];
        for path in candidates {
            if let Ok(content) = std::fs::read_to_string(&path)
                && let Ok(val) = content.parse::<toml::Value>()
            {
                let mode = val
                    .get("mode")
                    .and_then(|v| v.as_str())
                    .unwrap_or("dark")
                    .to_ascii_lowercase();
                let accent = val
                    .get("accent")
                    .and_then(|v| v.as_str())
                    .and_then(parse_hex_rgb)
                    .unwrap_or([0.36, 0.64, 1.0]);
                let bg = val
                    .get("background")
                    .and_then(|v| v.as_str())
                    .and_then(parse_hex_rgb);
                let fg = val
                    .get("foreground")
                    .and_then(|v| v.as_str())
                    .and_then(parse_hex_rgb);
                let green = val
                    .get("green")
                    .and_then(|v| v.as_str())
                    .and_then(parse_hex_rgb);

                let mut theme = if mode == "light" {
                    Self::light_default(accent)
                } else {
                    Self::dark_default(accent)
                };
                if theme.is_light
                    && let Some(bg) = bg
                {
                    let mix = 0.45;
                    theme.glass_tint[0] = theme.glass_tint[0] * (1.0 - mix) + bg[0] * mix;
                    theme.glass_tint[1] = theme.glass_tint[1] * (1.0 - mix) + bg[1] * mix;
                    theme.glass_tint[2] = theme.glass_tint[2] * (1.0 - mix) + bg[2] * mix;
                }
                if let Some(fg) = fg {
                    let boost = if theme.is_light { 0.15 } else { 0.45 };
                    let target = if theme.is_light { 0.05 } else { 0.98 };
                    theme.fg = [
                        fg[0] * (1.0 - boost) + target * boost,
                        fg[1] * (1.0 - boost) + target * boost,
                        fg[2] * (1.0 - boost) + target * boost,
                        1.0,
                    ];
                }
                if let Some(g) = green {
                    theme.green = [g[0], g[1], g[2], 1.0];
                }
                return theme;
            }
        }
        Self::default()
    }
}

pub fn parse_hex_rgb(s: &str) -> Option<[f32; 3]> {
    let hex = s.trim().trim_start_matches('#');
    if hex.len() != 6 {
        return None;
    }
    let r = u8::from_str_radix(&hex[0..2], 16).ok()? as f32 / 255.0;
    let g = u8::from_str_radix(&hex[2..4], 16).ok()? as f32 / 255.0;
    let b = u8::from_str_radix(&hex[4..6], 16).ok()? as f32 / 255.0;
    Some([r, g, b])
}
