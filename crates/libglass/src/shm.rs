//! 1:1 Rust bindings for the `include/libglass.h` POSIX SHM ABI (`/dev/shm/libglass-<euid>`).

use std::ffi::CString;
use std::sync::atomic::{AtomicI32, AtomicU32, Ordering, fence};

pub const LIBGLASS_MAGIC: u32 = 0x4C47_4C53; // "LGLS"
pub const LIBGLASS_VERSION: u32 = 1;
pub const LIBGLASS_MAX_REGIONS: usize = 64;

pub const CAP_UNIFORM_BLUR: u32 = 1 << 0;
pub const CAP_PER_CORNER_SDF: u32 = 1 << 1;
pub const CAP_MULTI_REGION: u32 = 1 << 2;
pub const CAP_WORKSPACE_SYNC: u32 = 1 << 3;

pub const FLAG_ACTIVE: u32 = 1 << 0;
pub const FLAG_LIGHT: u32 = 1 << 1;
pub const FLAG_SHADOW: u32 = 1 << 2;
pub const FLAG_FOCUS_RIM: u32 = 1 << 3;
pub const FLAG_NO_RIM: u32 = 1 << 4;
pub const FLAG_MAGNIFY: u32 = 1 << 5;
pub const FLAG_EDGE_EXPAND: u32 = 1 << 6;

/// Material preset matching `enum LibGlassMaterial` in `include/libglass.h`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum Material {
    /// Floating HUD / launcher (Spotlight, command palettes)
    Hud = 0,
    /// Compact flyout / OSD / popover menu
    Popover = 1,
    /// Translucent browser / app sidebar (rounded outer corners, flush inner divider)
    Sidebar = 2,
    /// Full translucent window (terminal, music player)
    Window = 3,
    /// Custom optical configuration
    Custom = 4,
}

/// High-level ergonomic description of a Liquid Glass region in window-local logical px.
#[derive(Debug, Clone, Copy)]
pub struct GlassRegion {
    /// Expected window width in logical px (`0.0` matches any window of this PID).
    pub win_w: f32,
    /// Expected window height in logical px (`0.0` matches any window of this PID).
    pub win_h: f32,
    /// Region X relative to window top-left (logical px).
    pub x: f32,
    /// Region Y relative to window top-left (logical px).
    pub y: f32,
    /// Region width (logical px).
    pub w: f32,
    /// Region height (logical px).
    pub h: f32,
    /// Per-corner radii `[TL, TR, BR, BL]` in logical px (`< 0.0` inherits window rounding).
    pub radii: [f32; 4],
    /// Corner shape exponent (`<= 2.02` semicircular capsule, `> 2.02` Apple continuous corner).
    pub shape_n: f32,
    /// Overall opacity `[0.0..=1.0]`.
    pub opacity: f32,
    /// Optical scale around region center (`1.0` default).
    pub scale: f32,
    /// Uniform Gaussian blur sigma in logical px.
    pub blur_sigma: f32,
    /// RGBA glass tint (dark optical crystal defaults to `RGB = (0,0,0)` for zero gray haze).
    pub tint: [f32; 4],
    /// Edge Snell refraction bevel width (logical px).
    pub bevel_w: f32,
    /// Edge Snell refraction thickness (logical px).
    pub refract_px: f32,
    /// 360-degree hairline specular rim intensity.
    pub spec_power: f32,
    /// Floating drop shadow multiplier `[0.0..=1.0]` (requires `FLAG_SHADOW`).
    pub shadow_strength: f32,
    /// Maximum adaptive legibility absorption over bright backdrops.
    pub adaptive_max: f32,
    /// Backdrop color vibrancy boost (`1.0` neutral, `1.18` vibrant).
    pub saturation: f32,
    /// Extra canvas margin around the region for shadow/refraction (logical px).
    pub canvas_pad: f32,
    /// Material preset tag.
    pub material: Material,
    /// Bitmask of `FLAG_*` flags.
    pub flags: u32,
}

impl GlassRegion {
    /// Construct a region initialized from a tuned material preset.
    pub fn preset(material: Material, is_light: bool) -> Self {
        let base_flags = FLAG_ACTIVE | if is_light { FLAG_LIGHT } else { 0 };
        let tint_rgb = if is_light {
            [0.96, 0.97, 0.99]
        } else {
            [0.0, 0.0, 0.0]
        };

        match material {
            Material::Hud => Self {
                win_w: 0.0,
                win_h: 0.0,
                x: 0.0,
                y: 0.0,
                w: 0.0,
                h: 0.0,
                radii: [26.0; 4],
                shape_n: 2.32,
                opacity: 1.0,
                scale: 1.0,
                blur_sigma: 6.0,
                tint: [tint_rgb[0], tint_rgb[1], tint_rgb[2], if is_light { 0.48 } else { 0.44 }],
                bevel_w: 14.0,
                refract_px: 11.5,
                spec_power: if is_light { 0.54 } else { 0.42 },
                shadow_strength: 1.0,
                adaptive_max: if is_light { 0.18 } else { 0.24 },
                saturation: 1.18,
                canvas_pad: 48.0,
                material,
                flags: base_flags | FLAG_SHADOW | FLAG_MAGNIFY,
            },
            Material::Popover => Self {
                win_w: 0.0,
                win_h: 0.0,
                x: 0.0,
                y: 0.0,
                w: 0.0,
                h: 0.0,
                radii: [16.0; 4],
                shape_n: 2.32,
                opacity: 1.0,
                scale: 1.0,
                blur_sigma: 4.2,
                tint: [tint_rgb[0], tint_rgb[1], tint_rgb[2], if is_light { 0.42 } else { 0.30 }],
                bevel_w: 16.0,
                refract_px: 12.5,
                spec_power: if is_light { 0.50 } else { 0.40 },
                shadow_strength: 1.0,
                adaptive_max: if is_light { 0.18 } else { 0.26 },
                saturation: 1.20,
                canvas_pad: 36.0,
                material,
                flags: base_flags | FLAG_SHADOW | FLAG_MAGNIFY,
            },
            Material::Sidebar => Self {
                win_w: 0.0,
                win_h: 0.0,
                x: 0.0,
                y: 0.0,
                w: 0.0,
                h: 0.0,
                radii: [-1.0, 0.0, 0.0, -1.0],
                shape_n: 2.32,
                opacity: 1.0,
                scale: 1.0,
                blur_sigma: 6.4,
                tint: [tint_rgb[0], tint_rgb[1], tint_rgb[2], if is_light { 0.58 } else { 0.44 }],
                bevel_w: 10.0,
                refract_px: 8.5,
                spec_power: if is_light { 0.40 } else { 0.14 },
                shadow_strength: 0.0,
                adaptive_max: if is_light { 0.20 } else { 0.26 },
                saturation: 1.12,
                canvas_pad: 0.0,
                material,
                flags: base_flags | FLAG_EDGE_EXPAND,
            },
            Material::Window | Material::Custom => Self {
                win_w: 0.0,
                win_h: 0.0,
                x: 0.0,
                y: 0.0,
                w: 0.0,
                h: 0.0,
                radii: [-1.0; 4],
                shape_n: 2.32,
                opacity: 1.0,
                scale: 1.0,
                blur_sigma: 6.8,
                tint: [tint_rgb[0], tint_rgb[1], tint_rgb[2], if is_light { 0.52 } else { 0.46 }],
                bevel_w: 15.0,
                refract_px: 13.5,
                spec_power: if is_light { 0.50 } else { 0.46 },
                shadow_strength: 0.0,
                adaptive_max: if is_light { 0.20 } else { 0.30 },
                saturation: 1.16,
                canvas_pad: 0.0,
                material,
                flags: base_flags | FLAG_FOCUS_RIM,
            },
        }
    }

    pub fn with_rect(mut self, x: f32, y: f32, w: f32, h: f32) -> Self {
        self.x = x;
        self.y = y;
        self.w = w;
        self.h = h;
        self
    }

    pub fn with_window_size(mut self, win_w: f32, win_h: f32) -> Self {
        self.win_w = win_w;
        self.win_h = win_h;
        self
    }

    pub fn with_radius(mut self, r: f32) -> Self {
        self.radii = [r; 4];
        self
    }

    pub fn with_radii(mut self, radii: [f32; 4]) -> Self {
        self.radii = radii;
        self
    }

    pub fn with_shape_n(mut self, shape_n: f32) -> Self {
        self.shape_n = shape_n;
        self
    }

    pub fn with_opacity(mut self, opacity: f32) -> Self {
        self.opacity = opacity;
        self
    }

    pub fn with_scale(mut self, scale: f32) -> Self {
        self.scale = scale;
        self
    }

    pub fn with_tint(mut self, tint: [f32; 4]) -> Self {
        self.tint = tint;
        self
    }

    pub fn with_active(mut self, active: bool) -> Self {
        if active {
            self.flags |= FLAG_ACTIVE;
        } else {
            self.flags &= !FLAG_ACTIVE;
        }
        self
    }
}

#[repr(C)]
pub(crate) struct LibGlassRegionRaw {
    pub pid: AtomicI32,
    pub surface_id: AtomicU32,
    pub seq: AtomicU32,
    pub flags: AtomicU32,
    pub win_w: f32,
    pub win_h: f32,
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
    pub radii: [f32; 4],
    pub shape_n: f32,
    pub opacity: f32,
    pub scale: f32,
    pub blur_sigma: f32,
    pub tint: [f32; 4],
    pub bevel_w: f32,
    pub refract_px: f32,
    pub spec_power: f32,
    pub shadow_strength: f32,
    pub adaptive_max: f32,
    pub saturation: f32,
    pub canvas_pad: f32,
    pub material: u32,
    pub reserved: [u32; 2],
}

#[repr(C)]
pub(crate) struct LibGlassShmRaw {
    pub magic: AtomicU32,
    pub version: AtomicU32,
    pub plugin_alive: AtomicU32,
    pub region_count: AtomicU32,
    pub protocol_caps: AtomicU32,
    pub reserved: [u32; 11],
    pub regions: [LibGlassRegionRaw; LIBGLASS_MAX_REGIONS],
}

const _: () = assert!(std::mem::size_of::<LibGlassRegionRaw>() == 128);
const _: () = assert!(std::mem::offset_of!(LibGlassShmRaw, regions) == 64);
const _: () = assert!(std::mem::size_of::<LibGlassShmRaw>() == 64 + 128 * LIBGLASS_MAX_REGIONS);

/// Connection to the shared-memory registry read by `libglass_hypr.so`.
pub struct GlassBridge {
    fd: i32,
    ptr: *mut LibGlassShmRaw,
}

unsafe impl Send for GlassBridge {}
unsafe impl Sync for GlassBridge {}

impl GlassBridge {
    /// Open or create `/dev/shm/libglass-<euid>`.
    pub fn open() -> Option<Self> {
        let name = format!("/libglass-{}", unsafe { libc::geteuid() });
        Self::open_named(&name)
    }

    /// Open a custom POSIX SHM segment name (primarily for tests).
    pub fn open_named(name: &str) -> Option<Self> {
        let cname = CString::new(name).ok()?;
        let fd = unsafe { libc::shm_open(cname.as_ptr(), libc::O_RDWR | libc::O_CREAT, 0o600) };
        if fd < 0 {
            return None;
        }
        let sz = std::mem::size_of::<LibGlassShmRaw>();
        let mut st: libc::stat = unsafe { std::mem::zeroed() };
        let need_trunc = unsafe { libc::fstat(fd, &mut st) } != 0 || (st.st_size as usize) < sz;
        if need_trunc && unsafe { libc::ftruncate(fd, sz as libc::off_t) } != 0 {
            unsafe { libc::close(fd) };
            return None;
        }

        let ptr = unsafe {
            libc::mmap(
                std::ptr::null_mut(),
                sz,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                fd,
                0,
            )
        };
        if ptr == libc::MAP_FAILED {
            unsafe { libc::close(fd) };
            return None;
        }

        let raw = ptr as *mut LibGlassShmRaw;
        unsafe {
            let magic = (*raw).magic.load(Ordering::Acquire);
            let version = (*raw).version.load(Ordering::Acquire);
            if magic != LIBGLASS_MAGIC || version != LIBGLASS_VERSION {
                std::ptr::write_bytes(raw, 0, 1);
                (*raw)
                    .region_count
                    .store(LIBGLASS_MAX_REGIONS as u32, Ordering::Relaxed);
                (*raw).version.store(LIBGLASS_VERSION, Ordering::Release);
                (*raw).magic.store(LIBGLASS_MAGIC, Ordering::Release);
            }
        }
        Some(Self { fd, ptr: raw })
    }

    /// Returns `true` while `libglass_hypr.so` is actively loaded in Hyprland.
    pub fn is_plugin_alive(&self) -> bool {
        unsafe {
            let shm = &*self.ptr;
            shm.magic.load(Ordering::Acquire) == LIBGLASS_MAGIC
                && shm.version.load(Ordering::Acquire) == LIBGLASS_VERSION
                && shm.plugin_alive.load(Ordering::Acquire) == 1
        }
    }

    /// Returns the capability bitmask advertised by `libglass_hypr.so`.
    pub fn capabilities(&self) -> u32 {
        unsafe { (*self.ptr).protocol_caps.load(Ordering::Acquire) }
    }

    /// Allocate or reuse a region slot owned by this process for `surface_id`.
    pub fn alloc_slot(&self, surface_id: u32) -> Option<usize> {
        let self_pid = unsafe { libc::getpid() };
        let shm = unsafe { &*self.ptr };

        for (i, r) in shm.regions.iter().enumerate() {
            if r.pid.load(Ordering::Acquire) == self_pid
                && r.surface_id.load(Ordering::Acquire) == surface_id
            {
                return Some(i);
            }
        }

        for (i, r) in shm.regions.iter().enumerate() {
            let cur_pid = r.pid.load(Ordering::Acquire);
            if cur_pid == self_pid {
                continue;
            }
            if cur_pid != 0 {
                let alive = unsafe { libc::kill(cur_pid, 0) == 0 }
                    || std::io::Error::last_os_error().raw_os_error() != Some(libc::ESRCH);
                if alive {
                    continue;
                }
            }
            if r.pid
                .compare_exchange(cur_pid, self_pid, Ordering::AcqRel, Ordering::Acquire)
                .is_ok()
            {
                r.surface_id.store(surface_id, Ordering::Release);
                r.flags.store(0, Ordering::Release);
                return Some(i);
            }
        }
        None
    }

    /// Publish an updated `GlassRegion` into `slot` using the lock-free seqlock protocol.
    pub fn update_slot(&self, slot: usize, surface_id: u32, reg: &GlassRegion) -> bool {
        if slot >= LIBGLASS_MAX_REGIONS {
            return false;
        }
        let self_pid = unsafe { libc::getpid() };
        unsafe {
            let dst = &mut (*self.ptr).regions[slot];
            let mut seq = dst.seq.load(Ordering::Relaxed);
            if (seq & 1) != 0 {
                seq = seq.wrapping_add(1);
            }
            dst.seq.store(seq.wrapping_add(1), Ordering::Release);
            fence(Ordering::Release);

            dst.pid.store(self_pid, Ordering::Relaxed);
            dst.surface_id.store(surface_id, Ordering::Relaxed);
            dst.flags.store(reg.flags, Ordering::Relaxed);
            dst.win_w = reg.win_w;
            dst.win_h = reg.win_h;
            dst.x = reg.x;
            dst.y = reg.y;
            dst.w = reg.w;
            dst.h = reg.h;
            dst.radii = reg.radii;
            dst.shape_n = reg.shape_n;
            dst.opacity = reg.opacity;
            dst.scale = if reg.scale > 0.01 { reg.scale } else { 1.0 };
            dst.blur_sigma = reg.blur_sigma;
            dst.tint = reg.tint;
            dst.bevel_w = reg.bevel_w;
            dst.refract_px = reg.refract_px;
            dst.spec_power = reg.spec_power;
            dst.shadow_strength = reg.shadow_strength;
            dst.adaptive_max = reg.adaptive_max;
            dst.saturation = if reg.saturation > 0.01 {
                reg.saturation
            } else {
                1.0
            };
            dst.canvas_pad = reg.canvas_pad;
            dst.material = reg.material as u32;
            dst.reserved = [0, 0];

            fence(Ordering::Release);
            dst.seq.store(seq.wrapping_add(2), Ordering::Release);
        }
        true
    }

    /// Clear and release a slot (sets inactive + PID 0).
    pub fn clear_slot(&self, slot: usize) {
        if slot >= LIBGLASS_MAX_REGIONS {
            return;
        }
        unsafe {
            let dst = &mut (*self.ptr).regions[slot];
            let mut seq = dst.seq.load(Ordering::Relaxed);
            if (seq & 1) != 0 {
                seq = seq.wrapping_add(1);
            }
            dst.seq.store(seq.wrapping_add(1), Ordering::Release);
            dst.flags.store(0, Ordering::Relaxed);
            dst.opacity = 0.0;
            dst.w = 0.0;
            dst.h = 0.0;
            dst.pid.store(0, Ordering::Release);
            dst.seq.store(seq.wrapping_add(2), Ordering::Release);
        }
    }

    /// Set a slot inactive without releasing ownership of it.
    pub fn set_slot_inactive(&self, slot: usize) {
        if slot >= LIBGLASS_MAX_REGIONS {
            return;
        }
        unsafe {
            let dst = &mut (*self.ptr).regions[slot];
            let mut seq = dst.seq.load(Ordering::Relaxed);
            if (seq & 1) != 0 {
                seq = seq.wrapping_add(1);
            }
            dst.seq.store(seq.wrapping_add(1), Ordering::Release);
            dst.flags.store(0, Ordering::Relaxed);
            dst.opacity = 0.0;
            dst.seq.store(seq.wrapping_add(2), Ordering::Release);
        }
    }
}

impl Drop for GlassBridge {
    fn drop(&mut self) {
        unsafe {
            libc::munmap(
                self.ptr as *mut libc::c_void,
                std::mem::size_of::<LibGlassShmRaw>(),
            );
            libc::close(self.fd);
        }
    }
}

/// RAII handle for a single published Liquid Glass region.
/// Automatically clears and releases its SHM slot when dropped.
pub struct GlassSurface {
    bridge: GlassBridge,
    slot: usize,
    surface_id: u32,
}

impl GlassSurface {
    /// Open `/dev/shm/libglass-<euid>` and claim a slot for `surface_id`.
    pub fn open(surface_id: u32) -> Option<Self> {
        let bridge = GlassBridge::open()?;
        let slot = bridge.alloc_slot(surface_id)?;
        Some(Self {
            bridge,
            slot,
            surface_id,
        })
    }

    /// Returns `true` if `libglass_hypr.so` is loaded and driving real-time glass.
    pub fn is_plugin_alive(&self) -> bool {
        self.bridge.is_plugin_alive()
    }

    /// Publish updated region geometry and optical parameters.
    pub fn update(&self, region: &GlassRegion) {
        self.bridge.update_slot(self.slot, self.surface_id, region);
    }

    /// Temporarily hide the glass region (e.g. while a launcher window is unmapped).
    pub fn set_inactive(&self) {
        self.bridge.set_slot_inactive(self.slot);
    }

    pub fn slot(&self) -> usize {
        self.slot
    }
}

impl Drop for GlassSurface {
    fn drop(&mut self) {
        self.bridge.clear_slot(self.slot);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn same_pid_regions_keep_independent_slots() {
        let name = format!("/libglass-multi-test-{}", std::process::id());
        let bridge = GlassBridge::open_named(&name).expect("open test shm");
        // Keep the mapping private to this test even if an assertion fails.
        let cname = CString::new(name).unwrap();
        assert_eq!(unsafe { libc::shm_unlink(cname.as_ptr()) }, 0);

        let sidebar = GlassRegion::preset(Material::Sidebar, false)
            .with_window_size(1000.0, 600.0)
            .with_rect(0.0, 0.0, 200.0, 600.0);
        let inspector = sidebar.with_rect(750.0, 0.0, 250.0, 600.0);
        let left = bridge.alloc_slot(1).unwrap();
        assert!(bridge.update_slot(left, 1, &sidebar));
        let right = bridge.alloc_slot(2).unwrap();
        assert_ne!(left, right);
        assert!(bridge.update_slot(right, 2, &inspector));

        assert_eq!(bridge.alloc_slot(1), Some(left));
        assert_eq!(bridge.alloc_slot(2), Some(right));
        assert_eq!(unsafe { (*bridge.ptr).regions[left].w }, sidebar.w);
        bridge.set_slot_inactive(left);
        let third = bridge.alloc_slot(3).unwrap();
        assert_ne!(third, left);
        assert_ne!(third, right);
        bridge.clear_slot(left);
        assert_eq!(bridge.alloc_slot(4), Some(left));
        let raw = unsafe { &(*bridge.ptr).regions[right] };
        assert_eq!(raw.surface_id.load(Ordering::Acquire), 2);
        assert_eq!(raw.flags.load(Ordering::Acquire), inspector.flags);
        assert_eq!(raw.x, inspector.x);
    }

    #[test]
    fn shm_roundtrip_and_abi_size() {
        assert_eq!(std::mem::size_of::<LibGlassRegionRaw>(), 128);
        assert_eq!(std::mem::offset_of!(LibGlassShmRaw, regions), 64);

        let name = format!("/libglass-test-{}", unsafe { libc::getpid() });
        let bridge = GlassBridge::open_named(&name).expect("open test shm");
        let slot = bridge.alloc_slot(42).expect("alloc slot");
        let reg = GlassRegion::preset(Material::Hud, false)
            .with_window_size(1040.0, 660.0)
            .with_rect(180.0, 18.0, 680.0, 56.0)
            .with_radius(28.0);
        assert!(bridge.update_slot(slot, 42, &reg));

        unsafe {
            let raw = &(*bridge.ptr).regions[slot];
            assert_eq!(raw.surface_id.load(Ordering::Acquire), 42);
            assert_eq!(raw.w, 680.0);
            assert_eq!(raw.h, 56.0);
            assert_eq!(raw.radii[0], 28.0);
            assert_eq!(raw.seq.load(Ordering::Acquire) & 1, 0);
        }

        bridge.clear_slot(slot);
        unsafe {
            let cname = CString::new(name).unwrap();
            libc::shm_unlink(cname.as_ptr());
        }
    }
}
