//! Local, SVG, and non-blocking async URL artwork loader with disk caching.

use std::collections::{HashMap, HashSet};
use std::io::Read;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::Duration;

#[derive(Debug, Clone)]
pub struct DecodedImage {
    pub width: u32,
    pub height: u32,
    pub rgba: Vec<u8>,
}

pub struct ArtworkCache {
    cache_dir: PathBuf,
    decoded: HashMap<String, Option<DecodedImage>>,
    in_flight: Arc<Mutex<HashSet<String>>>,
    failed: Arc<Mutex<HashSet<String>>>,
    wakeup: Option<Arc<dyn Fn() + Send + Sync>>,
}

impl Default for ArtworkCache {
    fn default() -> Self {
        Self::new()
    }
}

impl ArtworkCache {
    pub fn new() -> Self {
        let cache_dir = dirs::cache_dir()
            .unwrap_or_else(|| PathBuf::from(".cache"))
            .join("libglass")
            .join("art");
        Self {
            cache_dir,
            decoded: HashMap::new(),
            in_flight: Arc::new(Mutex::new(HashSet::new())),
            failed: Arc::new(Mutex::new(HashSet::new())),
            wakeup: None,
        }
    }

    pub fn with_cache_dir(mut self, dir: PathBuf) -> Self {
        self.cache_dir = dir;
        self
    }

    pub fn set_wakeup_callback(&mut self, cb: Arc<dyn Fn() + Send + Sync>) {
        self.wakeup = Some(cb);
    }

    pub fn load_svg(&mut self, key: &str, svg_bytes: &[u8], px: u32) -> Option<DecodedImage> {
        let full_key = format!("svg:{key}:{px}");
        if let Some(cached) = self.decoded.get(&full_key) {
            return cached.clone();
        }
        let img = rasterize_svg(svg_bytes, px);
        self.decoded.insert(full_key, img.clone());
        img
    }

    pub fn load_file(&mut self, path: &Path, max_px: u32) -> Option<DecodedImage> {
        let key = format!("file:{}:{}", path.display(), max_px);
        if let Some(cached) = self.decoded.get(&key) {
            return cached.clone();
        }
        let img = decode_image_file(path, max_px);
        if self.decoded.len() > 256 {
            self.decoded.clear();
        }
        self.decoded.insert(key, img.clone());
        img
    }

    /// Non-blocking remote URL image loader. Returns immediately if already cached
    /// in memory or on disk; otherwise downloads asynchronously and fires `wakeup`.
    pub fn load_url(&mut self, url: &str, max_px: u32) -> Option<DecodedImage> {
        if url.is_empty() {
            return None;
        }
        if let Some(local) = url.strip_prefix("file://") {
            return self.load_file(Path::new(local), max_px);
        }
        let key = format!("url:{url}:{max_px}");
        if let Some(cached) = self.decoded.get(&key) {
            return cached.clone();
        }

        let path = self.cache_path_for_url(url);
        if path.is_file() {
            let img = decode_image_file(&path, max_px);
            if self.decoded.len() > 256 {
                self.decoded.clear();
            }
            self.decoded.insert(key, img.clone());
            return img;
        }

        if self.failed.lock().is_ok_and(|f| f.contains(url)) {
            return None;
        }

        let should_spawn = self
            .in_flight
            .lock()
            .is_ok_and(|mut set| set.insert(url.to_string()));
        if should_spawn {
            let url_owned = url.to_string();
            let in_flight = Arc::clone(&self.in_flight);
            let failed = Arc::clone(&self.failed);
            let wakeup = self.wakeup.clone();
            std::thread::spawn(move || {
                let ok = download_to_path(&url_owned, &path);
                if let Ok(mut set) = in_flight.lock() {
                    set.remove(&url_owned);
                }
                if ok {
                    if let Some(cb) = wakeup {
                        cb();
                    }
                } else if let Ok(mut f) = failed.lock() {
                    if f.len() > 512 {
                        f.clear();
                    }
                    f.insert(url_owned);
                }
            });
        }
        None
    }

    fn cache_path_for_url(&self, url: &str) -> PathBuf {
        // FNV-1a 64-bit hash for clean deterministic filename
        let mut h: u64 = 0xcbf2_9ce4_8422_2325;
        for b in url.as_bytes() {
            h ^= *b as u64;
            h = h.wrapping_mul(0x0000_0100_0000_01b3);
        }
        self.cache_dir.join(format!("{h:016x}.img"))
    }
}

pub fn rasterize_svg(bytes: &[u8], px: u32) -> Option<DecodedImage> {
    let opt = resvg::usvg::Options::default();
    let tree = resvg::usvg::Tree::from_data(bytes, &opt).ok()?;
    let size = tree.size();
    let mut pixmap = tiny_skia::Pixmap::new(px, px)?;
    let sx = px as f32 / size.width().max(1.0);
    let sy = px as f32 / size.height().max(1.0);
    let scale = sx.min(sy);
    let tx = (px as f32 - size.width() * scale) * 0.5;
    let ty = (px as f32 - size.height() * scale) * 0.5;
    let transform = tiny_skia::Transform::from_scale(scale, scale).post_translate(tx, ty);
    resvg::render(&tree, transform, &mut pixmap.as_mut());

    // Unpremultiply tiny-skia output into straight RGBA8
    let mut rgba = pixmap.take();
    for px in rgba.chunks_exact_mut(4) {
        let a = px[3];
        if a > 0 && a < 255 {
            let inv = 255.0 / a as f32;
            px[0] = (px[0] as f32 * inv).min(255.0) as u8;
            px[1] = (px[1] as f32 * inv).min(255.0) as u8;
            px[2] = (px[2] as f32 * inv).min(255.0) as u8;
        }
    }
    Some(DecodedImage {
        width: px,
        height: px,
        rgba,
    })
}

pub fn decode_image_file(path: &Path, max_px: u32) -> Option<DecodedImage> {
    let bytes = std::fs::read(path).ok()?;
    if path
        .extension()
        .and_then(|e| e.to_str())
        .is_some_and(|e| e.eq_ignore_ascii_case("svg"))
    {
        return rasterize_svg(&bytes, max_px);
    }
    let img = image::load_from_memory(&bytes).ok()?;
    let resized = if img.width() > max_px || img.height() > max_px {
        img.thumbnail(max_px, max_px)
    } else {
        img
    };
    let rgba = resized.to_rgba8();
    Some(DecodedImage {
        width: rgba.width(),
        height: rgba.height(),
        rgba: rgba.into_raw(),
    })
}

fn download_to_path(url: &str, dest: &Path) -> bool {
    if let Some(parent) = dest.parent() {
        let _ = std::fs::create_dir_all(parent);
    }
    let agent = ureq::AgentBuilder::new()
        .timeout_connect(Duration::from_secs(4))
        .timeout_read(Duration::from_secs(6))
        .build();
    let Ok(resp) = agent.get(url).call() else {
        return false;
    };
    let mut buf = Vec::with_capacity(64 * 1024);
    if resp.into_reader().take(8 * 1024 * 1024).read_to_end(&mut buf).is_err() {
        return false;
    }
    if buf.is_empty() {
        return false;
    }
    let tmp = dest.with_extension("tmp");
    if std::fs::write(&tmp, &buf).is_ok() {
        let _ = std::fs::rename(&tmp, dest);
        true
    } else {
        false
    }
}
