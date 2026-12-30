// =============================================================================
// libglass_hypr.so — Unified Real-Time 240 Hz Hyprland 0.56.2 Liquid Glass Engine
//
// Single compositor-native GPU Liquid Glass engine unifying:
//   1. Generic multi-region SHM protocol (`/dev/shm/libglass-<euid>`, libglass.h)
//      — ANY app (Spotlight, custom HUDs, browsers, Electron/GTK/Qt/wgpu apps)
//        gets automatic 240 Hz compositor-native Liquid Glass by publishing
//        regions in window-local logical coordinates.
//   2. Built-in compatibility bridge for legacy Orion SHM (`/dev/shm/orion-glass-<euid>`)
//   3. Declarative window rules (`foot`, `footclient`, `lyra`)
//   4. Layer-shell overlay rule (`omarchy-osd`)
//
// Optics:
//   - Single uniform separable Gaussian optical frost (zero inner blur cutoff!)
//   - Per-corner Apple Core Animation continuous corner SDF + circular capsule SDF
//   - Smooth C^2 cubic-Hermite edge bevel Snell refraction + chromatic dispersion
//   - Uniform smoked-crystal optical absorption + adaptive bright-backdrop guard
//   - Focus-aware 360-degree hairline specular rim with bright-bg damping
//   - Optional canvas-edge-faded floating drop shadow
//   - Full workspace-slide (m_renderOffset + m_floatingOffset) & damage tracking
//
// SPDX-License-Identifier: MIT
// =============================================================================

#include "libglass.h"
#include "glass_damage.hpp"

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowMetadata.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/desktop/view/Popup.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/WindowRenderPresentation.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>
#include <hyprland/src/render/decorations/IHyprWindowDecoration.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/event/EventBus.hpp>

#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

static HANDLE            g_pHandle   = nullptr;
static std::atomic<bool> g_unloading = false;

// Padding matching ~/.config/omarchy/plugins/dj.osd/Osd.qml
constexpr float OSD_PAD_LEFT   = 36.0f;
constexpr float OSD_PAD_RIGHT  = 36.0f;
constexpr float OSD_PAD_TOP    = 28.0f;
constexpr float OSD_PAD_BOTTOM = 44.0f;

// -----------------------------------------------------------------------------
// Legacy Orion SHM Compatibility Bridge (`/dev/shm/orion-glass-<euid>`)
// Allows Orion to seamlessly run on `libglass_hypr.so` without requiring any
// simultaneous binary rebuild. If Orion migrates to `/dev/shm/libglass-<euid>`,
// the native libglass protocol automatically takes precedence.
// -----------------------------------------------------------------------------
constexpr uint32_t ORION_GLASS_MAGIC   = 0x4F52474Cu; // 'ORGL'
constexpr uint32_t ORION_GLASS_VERSION = 1u;
constexpr size_t   ORION_GLASS_SLOTS   = 8;

struct OrionGlassSlot {
    int32_t  pid;
    float    win_w;
    float    win_h;
    float    x;
    float    y;
    float    w;
    float    h;
    uint32_t is_dark;
    uint32_t seq;
};

struct OrionGlassShm {
    uint32_t       magic;
    uint32_t       version;
    uint32_t       plugin_alive;
    uint32_t       _pad;
    OrionGlassSlot slots[ORION_GLASS_SLOTS];
};

// -----------------------------------------------------------------------------
// Shared-Memory Host Manager (Native libglass + Legacy Orion Bridge)
// -----------------------------------------------------------------------------
class CGlassShmHost {
  public:
    void init() {
        initNative();
        initOrionLegacy();
    }

    void shutdown() {
        if (m_shm) {
            __atomic_store_n(&m_shm->plugin_alive, 0u, __ATOMIC_RELEASE);
            munmap(m_shm, sizeof(LibGlassShm));
            m_shm = nullptr;
        }
        if (m_fd >= 0) {
            close(m_fd);
            m_fd = -1;
        }

        if (m_orionShm) {
            __atomic_store_n(&m_orionShm->plugin_alive, 0u, __ATOMIC_RELEASE);
            munmap(m_orionShm, sizeof(OrionGlassShm));
            m_orionShm = nullptr;
        }
        if (m_orionFd >= 0) {
            close(m_orionFd);
            m_orionFd = -1;
        }
    }

    bool hasPopupGlassPid(int32_t pid, bool* outIsLight = nullptr) const {
        if (!m_shm || pid <= 0) return false;
        for (uint32_t i = 0; i < LIBGLASS_MAX_REGIONS; ++i) {
            const auto& r = m_shm->regions[i];
            if (__atomic_load_n(&r.pid, __ATOMIC_ACQUIRE) == pid) {
                uint32_t flags = __atomic_load_n(&r.flags, __ATOMIC_ACQUIRE);
                if ((flags & LIBGLASS_FLAG_POPUP_GLASS) != 0u) {
                    if (outIsLight) *outIsLight = ((flags & LIBGLASS_FLAG_LIGHT) != 0u);
                    return true;
                }
            }
        }
        return false;
    }

    bool hasActivePid(int32_t pid) const {
        if (!m_shm || pid <= 0) return false;
        for (uint32_t i = 0; i < LIBGLASS_MAX_REGIONS; ++i) {
            const auto& r = m_shm->regions[i];
            if (__atomic_load_n(&r.pid, __ATOMIC_ACQUIRE) == pid) {
                uint32_t flags = __atomic_load_n(&r.flags, __ATOMIC_ACQUIRE);
                if ((flags & LIBGLASS_FLAG_ACTIVE) != 0u)
                    return true;
            }
        }
        return false;
    }

    void collectNativeRegions(int32_t pid, float winW, float winH,
                              std::vector<LibGlassRegion>& out) const {
        out.clear();
        if (!m_shm || pid <= 0) return;

        for (uint32_t i = 0; i < LIBGLASS_MAX_REGIONS; ++i) {
            const LibGlassRegion* src = &m_shm->regions[i];
            if (__atomic_load_n(&src->pid, __ATOMIC_ACQUIRE) != pid)
                continue;

            // Lock-free seqlock snapshot (up to 4 retries)
            LibGlassRegion snap{};
            bool           ok = false;
            for (int attempt = 0; attempt < 4; ++attempt) {
                uint32_t s1 = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
                if ((s1 & 1u) != 0u) continue;
                std::memcpy(&snap, src, sizeof(LibGlassRegion));
                std::atomic_thread_fence(std::memory_order_acquire);
                uint32_t s2 = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
                if (s1 == s2) {
                    ok = true;
                    break;
                }
            }
            if (!ok || snap.pid != pid) continue;
            if ((snap.flags & LIBGLASS_FLAG_ACTIVE) == 0u) continue;
            if (snap.opacity <= 0.001f || snap.w <= 1.0f || snap.h <= 1.0f) continue;

            // Optional window-size filter (0 = match any window of this PID)
            if (snap.win_w > 1.0f && snap.win_h > 1.0f) {
                float dw = std::fabs(snap.win_w - winW);
                float dh = std::fabs(snap.win_h - winH);
                if (dw > 24.0f || dh > 24.0f) continue;
            }

            out.push_back(snap);
        }
    }

    bool findOrionLegacySlot(int32_t pid, float winW, float winH, OrionGlassSlot& out) const {
        if (!m_orionShm || pid <= 0) return false;
        bool  found     = false;
        float bestScore = 1e9f;
        for (size_t i = 0; i < ORION_GLASS_SLOTS; ++i) {
            OrionGlassSlot s = m_orionShm->slots[i];
            if (s.pid != pid || s.w <= 1.0f || s.h <= 1.0f) continue;
            float dw    = std::fabs(s.win_w - winW);
            float dh    = std::fabs(s.win_h - winH);
            float score = dw + dh;
            if (score < bestScore && dw <= 24.0f && dh <= 24.0f) {
                bestScore = score;
                out       = s;
                found     = true;
            }
        }
        return found;
    }

  private:
    void initNative() {
        char name[64];
        libglass_shm_name(name, sizeof(name));

        m_fd = shm_open(name, O_RDWR | O_CREAT, 0600);
        if (m_fd < 0) return;
        if (ftruncate(m_fd, static_cast<off_t>(sizeof(LibGlassShm))) != 0) {
            close(m_fd);
            m_fd = -1;
            return;
        }
        void* ptr = mmap(nullptr, sizeof(LibGlassShm), PROT_READ | PROT_WRITE, MAP_SHARED, m_fd, 0);
        if (ptr == MAP_FAILED) {
            close(m_fd);
            m_fd = -1;
            return;
        }
        m_shm = static_cast<LibGlassShm*>(ptr);
        if (m_shm->magic != LIBGLASS_MAGIC || m_shm->version != LIBGLASS_VERSION) {
            std::memset(m_shm, 0, sizeof(LibGlassShm));
            m_shm->region_count = LIBGLASS_MAX_REGIONS;
            __atomic_store_n(&m_shm->version, LIBGLASS_VERSION, __ATOMIC_RELEASE);
            __atomic_store_n(&m_shm->magic, LIBGLASS_MAGIC, __ATOMIC_RELEASE);
        }
        m_shm->protocol_caps = LIBGLASS_CAP_UNIFORM_BLUR
                             | LIBGLASS_CAP_PER_CORNER_SDF
                             | LIBGLASS_CAP_MULTI_REGION
                             | LIBGLASS_CAP_WORKSPACE_SYNC
                             | LIBGLASS_CAP_POPUP_GLASS;
        __atomic_store_n(&m_shm->plugin_alive, 1u, __ATOMIC_RELEASE);
    }

    void initOrionLegacy() {
        std::string name = "/orion-glass-" + std::to_string(geteuid());
        m_orionFd        = shm_open(name.c_str(), O_RDWR | O_CREAT, 0600);
        if (m_orionFd < 0) return;
        if (ftruncate(m_orionFd, static_cast<off_t>(sizeof(OrionGlassShm))) != 0) {
            close(m_orionFd);
            m_orionFd = -1;
            return;
        }
        void* ptr = mmap(nullptr, sizeof(OrionGlassShm), PROT_READ | PROT_WRITE, MAP_SHARED, m_orionFd, 0);
        if (ptr == MAP_FAILED) {
            close(m_orionFd);
            m_orionFd = -1;
            return;
        }
        m_orionShm = static_cast<OrionGlassShm*>(ptr);
        if (m_orionShm->magic != ORION_GLASS_MAGIC || m_orionShm->version != ORION_GLASS_VERSION) {
            std::memset(m_orionShm, 0, sizeof(OrionGlassShm));
            m_orionShm->magic   = ORION_GLASS_MAGIC;
            m_orionShm->version = ORION_GLASS_VERSION;
        }
        __atomic_store_n(&m_orionShm->plugin_alive, 1u, __ATOMIC_RELEASE);
    }

    int            m_fd       = -1;
    LibGlassShm*   m_shm      = nullptr;
    int            m_orionFd  = -1;
    OrionGlassShm* m_orionShm = nullptr;
};

static CGlassShmHost g_shm;

// -----------------------------------------------------------------------------
// GLES 3.00 Shaders — Unified Uniform Optical Liquid Glass Engine
// -----------------------------------------------------------------------------
static const char* FULLSCREEN_VERT = R"(#version 300 es
out vec2 v_uv;
void main() {
    float x = float((gl_VertexID << 1) & 2);
    float y = float(gl_VertexID & 2);
    gl_Position = vec4(x * 2.0 - 1.0, y * 2.0 - 1.0, 0.0, 1.0);
    v_uv = vec2(x, y);
}
)";

static const char* BLUR_FRAG = R"(#version 300 es
precision highp float;
in vec2 v_uv;
out vec4 fragColor;

uniform sampler2D u_tex;
uniform vec2 u_uv_origin;
uniform vec2 u_uv_size;
uniform vec2 u_uv_min;
uniform vec2 u_uv_max;
uniform vec2 u_dir_texel;
uniform float u_sigma;
uniform float u_radius;

void main() {
    int r = int(u_radius);
    float inv_2s2 = 0.5 / max(u_sigma * u_sigma, 0.01);
    vec2 base_uv = u_uv_origin + v_uv * u_uv_size;
    vec4 sum = texture(u_tex, clamp(base_uv, u_uv_min, u_uv_max));
    float wsum = 1.0;
    for (int i = 1; i <= 32; ++i) {
        if (i > r) break;
        float fi = float(i);
        float w = exp(-(fi * fi) * inv_2s2);
        vec2 off = u_dir_texel * fi;
        sum += (texture(u_tex, clamp(base_uv + off, u_uv_min, u_uv_max))
              + texture(u_tex, clamp(base_uv - off, u_uv_min, u_uv_max))) * w;
        wsum += 2.0 * w;
    }
    fragColor = sum / wsum;
}
)";

static const char* GLASS_FRAG = R"(#version 300 es
precision highp float;
in vec2 v_uv;
out vec4 fragColor;

uniform sampler2D u_blur_tex;
uniform vec2 u_buf_scale;      // (visW / allocW, visH / allocH)
uniform vec2 u_canvas_size;    // visible capture size in logical px
uniform vec2 u_glass_pos;      // glass top-left in visible canvas (logical px)
uniform vec2 u_glass_size;     // glass width, height (logical px)
uniform vec4 u_radii;          // per-corner radii [tl, tr, br, bl] (logical px)
uniform float u_shape_n;       // <=2.02 circular capsule, >2.02 Apple continuous corner
uniform float u_opacity;       // [0..1]
uniform float u_scale;         // [0.5..1.5]
uniform float u_dpi_scale;     // HiDPI factor
uniform float u_is_light;      // 0.0 dark crystal, 1.0 light frost
uniform vec4 u_tint;           // rgba glass tint
uniform vec4 u_optics;         // x=bevel_w, y=refract_px, z=shadow_strength, w=spec_power
uniform vec4 u_optics2;        // x=adaptive_max, y=saturation, z=mag_factor, w=rim_enabled (0/1)

float sd_shape_4(vec2 p, vec2 half_size, vec4 radii_in, float n) {
    float r_top = (p.x < 0.0) ? radii_in.x : radii_in.y;
    float r_bot = (p.x < 0.0) ? radii_in.w : radii_in.z;
    float r = clamp((p.y < 0.0) ? r_top : r_bot, 0.0, min(half_size.x, half_size.y));

    if (r <= 0.5) {
        vec2 q = abs(p) - half_size;
        return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0);
    }
    if (n <= 2.02) {
        vec2 q = abs(p) - (half_size - vec2(r));
        if (q.x <= 0.0 || q.y <= 0.0) {
            return max(q.x, q.y) - r;
        }
        return length(q) - r;
    }
    // Exact Apple Core Animation continuous corner SDF (matches macOS / Rune)
    const float CONTINUOUS_K = 1.52866483;
    float e = min(CONTINUOUS_K * r, min(half_size.x, half_size.y));
    vec2 q = half_size - abs(p);
    vec2 v = vec2(e) - q;
    if (v.x <= 0.0 || v.y <= 0.0) {
        return max(-q.x, -q.y);
    }
    float u = atan(v.y, v.x) * (4.0 / 3.14159265) - 1.0;
    float u2 = u * u;
    return length(v) - e * (1.14602295 + u2 * (-0.37573161 + u2 * (0.30796609 - 0.07724354 * u2)));
}

vec2 shape_normal_4(vec2 p, vec2 half_size, vec4 radii, float n) {
    float e = 0.5;
    float dx = sd_shape_4(p + vec2(e, 0.0), half_size, radii, n)
             - sd_shape_4(p - vec2(e, 0.0), half_size, radii, n);
    float dy = sd_shape_4(p + vec2(0.0, e), half_size, radii, n)
             - sd_shape_4(p - vec2(0.0, e), half_size, radii, n);
    vec2 g = vec2(dx, dy);
    float len = length(g);
    if (len < 0.0001) return vec2(0.0, -1.0);
    return g / len;
}

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec3 saturate_color(vec3 c, float amount) {
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    return mix(vec3(luma), c, amount);
}

void main() {
    if (u_opacity <= 0.001) {
        discard;
    }

    vec2 px        = v_uv * u_canvas_size;
    vec2 center    = u_glass_pos + u_glass_size * 0.5;
    vec2 half_size = u_glass_size * 0.5 * u_scale;
    vec4 radii     = u_radii * u_scale;
    vec2 rel       = px - center;

    float d  = sd_shape_4(rel, half_size, radii, u_shape_n);
    float aa = max(0.75 / max(u_dpi_scale, 1.0), 0.35);

    // 1. Optional subtle floating ambient + tight contact shadow (canvas-edge faded)
    float shadow_alpha = 0.0;
    if (u_optics.z > 0.001) {
        vec2 shadow_rel_wide = rel - vec2(0.0, 9.5);
        float d_wide  = sd_shape_4(shadow_rel_wide, half_size * 0.985, radii, u_shape_n);
        float sh_wide = exp(-max(d_wide, 0.0) * 0.085) * 0.22 * smoothstep(-3.0, 2.0, d);

        vec2 shadow_rel_tight = rel - vec2(0.0, 2.5);
        float d_tight  = sd_shape_4(shadow_rel_tight, half_size * 0.996, radii, u_shape_n);
        float sh_tight = exp(-max(d_tight, 0.0) * 0.25) * 0.14 * smoothstep(-1.0, 1.0, d);

        float canvas_edge = min(min(px.x, u_canvas_size.x - px.x),
                                min(px.y, u_canvas_size.y - px.y));
        float edge_fade = smoothstep(0.0, 16.0, canvas_edge);
        shadow_alpha = clamp((sh_wide + sh_tight) * u_opacity * u_optics.z * edge_fade, 0.0, 0.34);
    }

    float body_cov = 1.0 - smoothstep(-aa, aa, d);
    if (body_cov <= 0.0005) {
        if (shadow_alpha <= 0.001) discard;
        fragColor = vec4(0.0, 0.0, 0.0, shadow_alpha);
        return;
    }

    // 2. Seamless Uniform Gaussian Optical Frost + Smooth C^2 Edge Refraction
    // Single uniform Gaussian blur across 100% of the glass face (zero interior
    // blur-cutoff seam!), with smooth curved-lip Snell refraction at the bevel.
    float edge_dist = max(-d, 0.0);
    float bevel_w   = min(u_optics.x, min(half_size.x, half_size.y) * 0.45);
    vec2 n2         = shape_normal_4(rel, half_size, radii, u_shape_n);

    float u          = clamp(edge_dist / max(bevel_w, 1.0), 0.0, 1.0);
    float rim_inv    = 1.0 - u;
    float rim_smooth = rim_inv * rim_inv * (3.0 - 2.0 * rim_inv);

    float dome_z = sqrt(max(1.0 - rim_smooth * rim_smooth, 0.20));
    float slope  = (rim_smooth / dome_z) * 0.40;
    vec3 N3      = normalize(vec3(n2 * slope, 1.0));

    vec3 incident = vec3(0.0, 0.0, -1.0);
    vec3 refr_r   = refract(incident, N3, 1.0 / 1.485);
    vec3 refr_g   = refract(incident, N3, 1.0 / 1.500);
    vec3 refr_b   = refract(incident, N3, 1.0 / 1.515);

    float thickness = u_optics.y;
    vec2 mag_shift  = -rel * u_optics2.z;
    vec2 shift_r    = (refr_r.xy / max(-refr_r.z, 0.45)) * thickness + mag_shift;
    vec2 shift_g    = (refr_g.xy / max(-refr_g.z, 0.45)) * thickness + mag_shift;
    vec2 shift_b    = (refr_b.xy / max(-refr_b.z, 0.45)) * thickness + mag_shift;

    vec2 inv_size = 1.0 / max(u_canvas_size, vec2(1.0));
    vec2 uv_r = clamp(v_uv + shift_r * inv_size, vec2(0.002), vec2(0.998)) * u_buf_scale;
    vec2 uv_g = clamp(v_uv + shift_g * inv_size, vec2(0.002), vec2(0.998)) * u_buf_scale;
    vec2 uv_b = clamp(v_uv + shift_b * inv_size, vec2(0.002), vec2(0.998)) * u_buf_scale;

    vec3 refracted = vec3(
        texture(u_blur_tex, uv_r).r,
        texture(u_blur_tex, uv_g).g,
        texture(u_blur_tex, uv_b).b
    );
    refracted = saturate_color(refracted, u_optics2.y);

    // 3. Uniform Smoked Crystal Absorption + Adaptive Bright-Backdrop Guard
    bool is_l       = u_is_light > 0.5;
    float bg_luma   = dot(refracted, vec3(0.2126, 0.7152, 0.0722));
    float adaptive  = is_l
        ? smoothstep(0.45, 0.05, bg_luma) * u_optics2.x
        : smoothstep(0.50, 0.92, bg_luma) * u_optics2.x;
    float tint_a    = clamp(u_tint.a + adaptive, 0.0, 0.80);
    vec3 col        = mix(refracted, u_tint.rgb, tint_a);

    // 4. Crisp 360-Degree Liquid Glass Hairline Rim (defined on OLED black, damped on white)
    if (u_optics2.w > 0.5 && u_optics.w > 0.001) {
        vec2 light_tl = normalize(vec2(-0.55, -0.835));
        vec2 light_br = normalize(vec2(0.55, 0.835));
        float spec_tl = pow(max(dot(n2, light_tl), 0.0), 2.1);
        float spec_br = pow(max(dot(n2, light_br), 0.0), 2.3);

        float rim_line    = smoothstep(1.25, 0.0, edge_dist);
        float bright_damp = 1.0 - smoothstep(0.60, 0.96, bg_luma) * 0.30;
        float spec_power  = u_optics.w * bright_damp;

        float key_rim   = rim_line * (0.30 + 0.70 * spec_tl + 0.36 * spec_br) * spec_power;
        float inner_lip = smoothstep(2.0, 0.35, edge_dist) * (1.0 - rim_line * 0.65);
        vec3 lip_lift   = refracted * 0.08 * bright_damp
                        * inner_lip * (0.22 + 0.38 * spec_tl + 0.20 * spec_br);

        col += vec3(1.0) * key_rim + lip_lift;
    }

    float grain = (hash12(px * max(u_dpi_scale, 1.0)) - 0.5) * 0.004;
    col = clamp(col + vec3(grain), vec3(0.0), vec3(1.0));

    float body_a  = body_cov * u_opacity;
    vec3 out_rgb  = col * body_a;
    float out_a   = body_a + shadow_alpha * (1.0 - body_a);
    fragColor     = vec4(out_rgb, out_a);
}
)";

// Alpha-masked real-time Liquid Glass shader for arbitrary transparent Wayland
// overlay/popup surfaces (Omarchy Shell panels, notifications, menus, polkit, tooltips).
static const char* MASKED_GLASS_HEADER_2D = R"(#version 300 es
precision highp float;
uniform sampler2D u_surf_tex;
)";

static const char* MASKED_GLASS_HEADER_EXT = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision highp float;
uniform samplerExternalOES u_surf_tex;
)";

static const char* SHADOW_EXTRACT_BODY = R"(
in vec2 v_uv;
out vec4 fragColor;

uniform vec2 u_surf_origin;
uniform vec2 u_surf_scale;
uniform float u_base_alpha;

void main() {
    vec2 suv = u_surf_origin + v_uv * u_surf_scale;
    float cov = 0.0;
    if (suv.x >= 0.0 && suv.x <= 1.0 && suv.y >= 0.0 && suv.y <= 1.0) {
        float a = texture(u_surf_tex, suv).a;
        cov = smoothstep(0.004, max(u_base_alpha * 0.80, 0.045), a);
    }
    fragColor = vec4(cov, cov, 0.0, 1.0);
}
)";

static const char* SHADOW_BLUR_FRAG = R"(#version 300 es
precision highp float;
in vec2 v_uv;
out vec4 fragColor;

uniform sampler2D u_tex;
uniform vec2 u_uv_size;
uniform vec2 u_uv_min;
uniform vec2 u_uv_max;
uniform vec2 u_dir_texel;
uniform vec2 u_sigmas;
uniform float u_radius;

vec2 sample_zero(vec2 uv) {
    if (uv.x < 0.0 || uv.x > u_uv_size.x || uv.y < 0.0 || uv.y > u_uv_size.y)
        return vec2(0.0);
    return texture(u_tex, clamp(uv, u_uv_min, u_uv_max)).rg;
}

void main() {
    int r = int(u_radius);
    vec2 inv_2s2 = vec2(0.5) / max(u_sigmas * u_sigmas, vec2(0.01));
    vec2 base_uv = v_uv * u_uv_size;

    vec2 sum  = sample_zero(base_uv);
    vec2 wsum = vec2(1.0);
    for (int i = 1; i <= 32; ++i) {
        if (i > r) break;
        float fi = float(i);
        vec2 w   = exp(-(fi * fi) * inv_2s2);
        vec2 off = u_dir_texel * fi;
        vec2 s   = sample_zero(base_uv + off) + sample_zero(base_uv - off);
        sum     += s * w;
        wsum    += 2.0 * w;
    }
    fragColor = vec4(sum / wsum, 0.0, 1.0);
}
)";

static const char* MASKED_GLASS_BODY = R"(
in vec2 v_uv;
out vec4 fragColor;

uniform sampler2D u_blur_tex;
uniform sampler2D u_shadow_tex;
uniform vec2 u_buf_scale;      // (blurVisW / maskAllocW, blurVisH / maskAllocH)
uniform vec2 u_shadow_scale;   // (shW / maskAllocW, shH / maskAllocH)
uniform vec2 u_shadow_min;     // (0.5 / maskAllocW, 0.5 / maskAllocH)
uniform vec2 u_shadow_max;     // ((shW - 0.5) / maskAllocW, (shH - 0.5) / maskAllocH)
uniform vec4 u_edge_fade;      // (left, right, top, bottom) 1.0 for interior edge, 0.0 for screen bezel
uniform vec2 u_canvas_size;    // visible canvas size in logical px
uniform vec2 u_surf_origin;    // surface UV at v_uv=(0,0)
uniform vec2 u_surf_scale;     // surface UV span across v_uv=[0..1]
uniform vec2 u_surf_px;        // 1 logical px in surface UV space
uniform float u_opacity;       // compositor fade alpha [0..1]
uniform float u_dpi_scale;     // monitor HiDPI scale
uniform float u_base_alpha;    // card fill alpha in QML surface (e.g. 0.14..0.18)
uniform vec4 u_tint;           // rgba smoked crystal tint
uniform vec4 u_optics;         // x=refract_px, y=shadow_strength, z=adaptive_max, w=saturation

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec3 saturate_color(vec3 c, float amount) {
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    return mix(vec3(luma), c, amount);
}

float sample_cov(vec2 suv) {
    if (suv.x < 0.0 || suv.x > 1.0 || suv.y < 0.0 || suv.y > 1.0)
        return 0.0;
    float a = texture(u_surf_tex, suv).a;
    return smoothstep(0.004, max(u_base_alpha * 0.80, 0.045), a);
}

float sample_shadow_channel(vec2 uv, bool wide) {
    vec2 edge_pad  = 3.0 / max(u_canvas_size, vec2(1.0));
    vec2 in_bounds = smoothstep(-edge_pad, vec2(0.0), uv)
                   * (1.0 - smoothstep(vec2(1.0), vec2(1.0) + edge_pad, uv));
    float m = in_bounds.x * in_bounds.y;
    if (m <= 0.001) return 0.0;
    vec2 tex_uv = clamp(uv * u_shadow_scale, u_shadow_min, u_shadow_max);
    vec2 s      = texture(u_shadow_tex, tex_uv).rg;
    return (wide ? s.r : s.g) * m;
}

float compute_shadow(vec2 uv) {
    if (u_optics.y <= 0.001) return 0.0;

    vec2 inv_canvas = 1.0 / max(u_canvas_size, vec2(1.0));
    float sh_wide   = sample_shadow_channel(uv - vec2(0.0, 8.5) * inv_canvas, true);
    float sh_tight  = sample_shadow_channel(uv - vec2(0.0, 2.0) * inv_canvas, false);

    vec2 px         = uv * u_canvas_size;
    float d_left    = mix(1e5, px.x, u_edge_fade.x);
    float d_right   = mix(1e5, u_canvas_size.x - px.x, u_edge_fade.y);
    float d_top     = mix(1e5, px.y, u_edge_fade.z);
    float d_bottom  = mix(1e5, u_canvas_size.y - px.y, u_edge_fade.w);
    float edge_dist = min(min(d_left, d_right), min(d_top, d_bottom));
    float edge_fade = smoothstep(0.0, 10.0, edge_dist);

    return clamp((sh_wide * 0.28 + sh_tight * 0.16) * u_opacity * u_optics.y * edge_fade, 0.0, 0.34);
}

void main() {
    if (u_opacity <= 0.001) {
        discard;
    }

    vec2 suv       = u_surf_origin + v_uv * u_surf_scale;
    float body_cov = sample_cov(suv);
    float shadow_a = (body_cov < 0.999) ? compute_shadow(v_uv) : 0.0;

    // Outside card silhouette: smooth Gaussian-blurred elevated drop shadow
    if (body_cov <= 0.0005) {
        if (shadow_a <= 0.001) discard;
        fragColor = vec4(0.0, 0.0, 0.0, shadow_a);
        return;
    }

    // Inside card silhouette: 8-direction alpha-field bevel gradient for Snell refraction
    vec2 dirs[8];
    dirs[0] = vec2( 1.0,  0.0);
    dirs[1] = vec2(-1.0,  0.0);
    dirs[2] = vec2( 0.0,  1.0);
    dirs[3] = vec2( 0.0, -1.0);
    dirs[4] = vec2( 0.7071,  0.7071);
    dirs[5] = vec2(-0.7071,  0.7071);
    dirs[6] = vec2( 0.7071, -0.7071);
    dirs[7] = vec2(-0.7071, -0.7071);

    float avg_inner = 0.0;
    vec2  grad      = vec2(0.0);
    for (int i = 0; i < 8; ++i) {
        float c1 = sample_cov(suv + dirs[i] * 4.5 * u_surf_px);
        float c2 = sample_cov(suv + dirs[i] * 11.5 * u_surf_px);
        float c  = c1 * 0.62 + c2 * 0.38;
        avg_inner += c;
        grad      -= dirs[i] * c; // points outward toward transparent air
    }
    avg_inner *= 0.125;

    float edge_raw   = clamp((1.0 - avg_inner) * 1.45, 0.0, 1.0);
    float rim_smooth = edge_raw * edge_raw * (3.0 - 2.0 * edge_raw);
    float glen       = length(grad);
    vec2  n2         = (glen > 0.001) ? (grad / glen) : vec2(0.0, -1.0);

    float dome_z = sqrt(max(1.0 - rim_smooth * rim_smooth, 0.22));
    float slope  = (rim_smooth / dome_z) * 0.40;
    vec3  N3     = normalize(vec3(n2 * slope, 1.0));

    vec3 incident = vec3(0.0, 0.0, -1.0);
    vec3 refr_r   = refract(incident, N3, 1.0 / 1.485);
    vec3 refr_g   = refract(incident, N3, 1.0 / 1.500);
    vec3 refr_b   = refract(incident, N3, 1.0 / 1.515);

    float thickness = u_optics.x;
    vec2 shift_r    = (refr_r.xy / max(-refr_r.z, 0.45)) * thickness;
    vec2 shift_g    = (refr_g.xy / max(-refr_g.z, 0.45)) * thickness;
    vec2 shift_b    = (refr_b.xy / max(-refr_b.z, 0.45)) * thickness;

    vec2 inv_size = 1.0 / max(u_canvas_size, vec2(1.0));
    vec2 uv_r = clamp(v_uv + shift_r * inv_size, vec2(0.002), vec2(0.998)) * u_buf_scale;
    vec2 uv_g = clamp(v_uv + shift_g * inv_size, vec2(0.002), vec2(0.998)) * u_buf_scale;
    vec2 uv_b = clamp(v_uv + shift_b * inv_size, vec2(0.002), vec2(0.998)) * u_buf_scale;

    vec3 refracted = vec3(
        texture(u_blur_tex, uv_r).r,
        texture(u_blur_tex, uv_g).g,
        texture(u_blur_tex, uv_b).b
    );
    refracted = saturate_color(refracted, u_optics.w);

    // Smoked dark crystal absorption + adaptive bright-backdrop legibility guard
    float bg_luma  = dot(refracted, vec3(0.2126, 0.7152, 0.0722));
    float adaptive = smoothstep(0.48, 0.90, bg_luma) * u_optics.z;
    float tint_a   = clamp(u_tint.a + adaptive, 0.0, 0.78);
    vec3 col       = mix(refracted, u_tint.rgb, tint_a);

    // Subtle inner bevel refractive luminance lift (QML BorderOverlay provides the crisp 1px rim)
    vec2 light_tl = normalize(vec2(-0.55, -0.835));
    vec2 light_br = normalize(vec2(0.55, 0.835));
    float spec_tl = pow(max(dot(n2, light_tl), 0.0), 2.1);
    float spec_br = pow(max(dot(n2, light_br), 0.0), 2.3);
    float bright_damp = 1.0 - smoothstep(0.60, 0.96, bg_luma) * 0.30;
    col += refracted * 0.10 * bright_damp * rim_smooth * (0.24 + 0.44 * spec_tl + 0.22 * spec_br);

    vec2 px    = v_uv * u_canvas_size;
    float grain = (hash12(px * max(u_dpi_scale, 1.0)) - 0.5) * 0.004;
    col = clamp(col + vec3(grain), vec3(0.0), vec3(1.0));

    float body_a = body_cov * u_opacity;
    float out_a  = body_a + shadow_a * (1.0 - body_a);
    fragColor    = vec4(col * body_a, out_a);
}
)";

// -----------------------------------------------------------------------------
// Grow-Only Shared GPU Pipeline (zero per-frame texture reallocations!)
// -----------------------------------------------------------------------------
struct SShadowExtractUniforms {
    GLint uSurfTex    = -1;
    GLint uSurfOrigin = -1;
    GLint uSurfScale  = -1;
    GLint uBaseAlpha  = -1;

    void fetch(GLuint prog) {
        if (!prog) return;
        uSurfTex    = glGetUniformLocation(prog, "u_surf_tex");
        uSurfOrigin = glGetUniformLocation(prog, "u_surf_origin");
        uSurfScale  = glGetUniformLocation(prog, "u_surf_scale");
        uBaseAlpha  = glGetUniformLocation(prog, "u_base_alpha");
    }
};

struct SMaskedUniforms {
    GLint uBlurTex     = -1;
    GLint uShadowTex   = -1;
    GLint uSurfTex     = -1;
    GLint uBufScale    = -1;
    GLint uShadowScale = -1;
    GLint uShadowMin   = -1;
    GLint uShadowMax   = -1;
    GLint uEdgeFade    = -1;
    GLint uCanvasSize  = -1;
    GLint uSurfOrigin  = -1;
    GLint uSurfScale   = -1;
    GLint uSurfPx      = -1;
    GLint uOpacity     = -1;
    GLint uDpiScale    = -1;
    GLint uBaseAlpha   = -1;
    GLint uTint        = -1;
    GLint uOptics      = -1;

    void fetch(GLuint prog) {
        if (!prog) return;
        uBlurTex     = glGetUniformLocation(prog, "u_blur_tex");
        uShadowTex   = glGetUniformLocation(prog, "u_shadow_tex");
        uSurfTex     = glGetUniformLocation(prog, "u_surf_tex");
        uBufScale    = glGetUniformLocation(prog, "u_buf_scale");
        uShadowScale = glGetUniformLocation(prog, "u_shadow_scale");
        uShadowMin   = glGetUniformLocation(prog, "u_shadow_min");
        uShadowMax   = glGetUniformLocation(prog, "u_shadow_max");
        uEdgeFade    = glGetUniformLocation(prog, "u_edge_fade");
        uCanvasSize  = glGetUniformLocation(prog, "u_canvas_size");
        uSurfOrigin  = glGetUniformLocation(prog, "u_surf_origin");
        uSurfScale   = glGetUniformLocation(prog, "u_surf_scale");
        uSurfPx      = glGetUniformLocation(prog, "u_surf_px");
        uOpacity     = glGetUniformLocation(prog, "u_opacity");
        uDpiScale    = glGetUniformLocation(prog, "u_dpi_scale");
        uBaseAlpha   = glGetUniformLocation(prog, "u_base_alpha");
        uTint        = glGetUniformLocation(prog, "u_tint");
        uOptics      = glGetUniformLocation(prog, "u_optics");
    }
};

struct SGlassGL {
    bool   ready                = false;
    bool   failed               = false;
    GLuint vao                  = 0;
    GLuint blurProg             = 0;
    GLuint glassProg            = 0;
    GLuint masked2dProg         = 0;
    GLuint maskedExtProg        = 0;
    GLuint shadowExtract2dProg  = 0;
    GLuint shadowExtractExtProg = 0;
    GLuint shadowBlurProg       = 0;

    int    allocW      = 0;
    int    allocH      = 0;
    GLuint srcFbo      = 0, srcTex      = 0;
    GLuint faceTmpFbo  = 0, faceTmpTex  = 0;
    GLuint faceBlurFbo = 0, faceBlurTex = 0;

    // Dedicated downsampled blur targets for full-screen / column overlay masks (keeps 5K 240Hz ultra-fast!)
    int    maskAllocW  = 0;
    int    maskAllocH  = 0;
    GLuint maskSrcFbo  = 0, maskSrcTex  = 0;
    GLuint maskTmpFbo  = 0, maskTmpTex  = 0;
    GLuint maskBlurFbo = 0, maskBlurTex = 0;

    // Blur uniforms
    GLint uBlurTex      = -1;
    GLint uBlurUvOrigin = -1;
    GLint uBlurUvSize   = -1;
    GLint uBlurUvMin    = -1;
    GLint uBlurUvMax    = -1;
    GLint uBlurDir      = -1;
    GLint uBlurSigma    = -1;
    GLint uBlurRadius   = -1;

    // Glass uniforms
    GLint uGlassBlurTex    = -1;
    GLint uGlassBufScale   = -1;
    GLint uGlassCanvasSize = -1;
    GLint uGlassPos        = -1;
    GLint uGlassSize       = -1;
    GLint uGlassRadii      = -1;
    GLint uGlassShapeN     = -1;
    GLint uGlassOpacity    = -1;
    GLint uGlassScale      = -1;
    GLint uGlassDpiScale   = -1;
    GLint uGlassIsLight    = -1;
    GLint uGlassTint       = -1;
    GLint uGlassOptics     = -1;
    GLint uGlassOptics2    = -1;

    SMaskedUniforms        uMasked2d;
    SMaskedUniforms        uMaskedExt;
    SShadowExtractUniforms uShadowExtract2d;
    SShadowExtractUniforms uShadowExtractExt;

    // Shadow blur uniforms
    GLint uShBlurTex    = -1;
    GLint uShBlurUvSize = -1;
    GLint uShBlurUvMin  = -1;
    GLint uShBlurUvMax  = -1;
    GLint uShBlurDir    = -1;
    GLint uShBlurSigmas = -1;
    GLint uShBlurRadius = -1;

    static GLuint compileShader(GLenum type, const char* src) {
        GLuint sh = glCreateShader(type);
        glShaderSource(sh, 1, &src, nullptr);
        glCompileShader(sh);
        GLint ok = 0;
        glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            glDeleteShader(sh);
            return 0;
        }
        return sh;
    }

    static GLuint linkProgram(const char* vsrc, const char* fsrc) {
        GLuint vs = compileShader(GL_VERTEX_SHADER, vsrc);
        if (!vs) return 0;
        GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsrc);
        if (!fs) {
            glDeleteShader(vs);
            return 0;
        }
        GLuint prog = glCreateProgram();
        glAttachShader(prog, vs);
        glAttachShader(prog, fs);
        glLinkProgram(prog);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint ok = 0;
        glGetProgramiv(prog, GL_LINK_STATUS, &ok);
        if (!ok) {
            glDeleteProgram(prog);
            return 0;
        }
        return prog;
    }

    bool ensureInit() {
        if (ready) return true;
        if (failed) return false;

        glGenVertexArrays(1, &vao);
        blurProg  = linkProgram(FULLSCREEN_VERT, BLUR_FRAG);
        glassProg = linkProgram(FULLSCREEN_VERT, GLASS_FRAG);
        if (!vao || !blurProg || !glassProg) {
            destroy();
            failed = true;
            return false;
        }

        std::string src2d    = std::string(MASKED_GLASS_HEADER_2D) + MASKED_GLASS_BODY;
        std::string srcExt   = std::string(MASKED_GLASS_HEADER_EXT) + MASKED_GLASS_BODY;
        masked2dProg         = linkProgram(FULLSCREEN_VERT, src2d.c_str());
        maskedExtProg        = linkProgram(FULLSCREEN_VERT, srcExt.c_str());
        uMasked2d.fetch(masked2dProg);
        uMaskedExt.fetch(maskedExtProg);

        std::string shSrc2d  = std::string(MASKED_GLASS_HEADER_2D) + SHADOW_EXTRACT_BODY;
        std::string shSrcExt = std::string(MASKED_GLASS_HEADER_EXT) + SHADOW_EXTRACT_BODY;
        shadowExtract2dProg  = linkProgram(FULLSCREEN_VERT, shSrc2d.c_str());
        shadowExtractExtProg = linkProgram(FULLSCREEN_VERT, shSrcExt.c_str());
        uShadowExtract2d.fetch(shadowExtract2dProg);
        uShadowExtractExt.fetch(shadowExtractExtProg);

        shadowBlurProg = linkProgram(FULLSCREEN_VERT, SHADOW_BLUR_FRAG);
        if (shadowBlurProg) {
            uShBlurTex    = glGetUniformLocation(shadowBlurProg, "u_tex");
            uShBlurUvSize = glGetUniformLocation(shadowBlurProg, "u_uv_size");
            uShBlurUvMin  = glGetUniformLocation(shadowBlurProg, "u_uv_min");
            uShBlurUvMax  = glGetUniformLocation(shadowBlurProg, "u_uv_max");
            uShBlurDir    = glGetUniformLocation(shadowBlurProg, "u_dir_texel");
            uShBlurSigmas = glGetUniformLocation(shadowBlurProg, "u_sigmas");
            uShBlurRadius = glGetUniformLocation(shadowBlurProg, "u_radius");
        }

        uBlurTex      = glGetUniformLocation(blurProg, "u_tex");
        uBlurUvOrigin = glGetUniformLocation(blurProg, "u_uv_origin");
        uBlurUvSize   = glGetUniformLocation(blurProg, "u_uv_size");
        uBlurUvMin    = glGetUniformLocation(blurProg, "u_uv_min");
        uBlurUvMax    = glGetUniformLocation(blurProg, "u_uv_max");
        uBlurDir      = glGetUniformLocation(blurProg, "u_dir_texel");
        uBlurSigma    = glGetUniformLocation(blurProg, "u_sigma");
        uBlurRadius   = glGetUniformLocation(blurProg, "u_radius");

        uGlassBlurTex    = glGetUniformLocation(glassProg, "u_blur_tex");
        uGlassBufScale   = glGetUniformLocation(glassProg, "u_buf_scale");
        uGlassCanvasSize = glGetUniformLocation(glassProg, "u_canvas_size");
        uGlassPos        = glGetUniformLocation(glassProg, "u_glass_pos");
        uGlassSize       = glGetUniformLocation(glassProg, "u_glass_size");
        uGlassRadii      = glGetUniformLocation(glassProg, "u_radii");
        uGlassShapeN     = glGetUniformLocation(glassProg, "u_shape_n");
        uGlassOpacity    = glGetUniformLocation(glassProg, "u_opacity");
        uGlassScale      = glGetUniformLocation(glassProg, "u_scale");
        uGlassDpiScale   = glGetUniformLocation(glassProg, "u_dpi_scale");
        uGlassIsLight    = glGetUniformLocation(glassProg, "u_is_light");
        uGlassTint       = glGetUniformLocation(glassProg, "u_tint");
        uGlassOptics     = glGetUniformLocation(glassProg, "u_optics");
        uGlassOptics2    = glGetUniformLocation(glassProg, "u_optics2");

        ready = true;
        return true;
    }

    static bool allocFboTex(GLuint& fbo, GLuint& tex, int w, int h) {
        if (!tex) glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (!fbo) glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    }

    bool ensureTargets(int w, int h) {
        if (w <= 0 || h <= 0) return false;
        if (w <= allocW && h <= allocH && faceBlurTex) return true;
        int newW = std::max(w, allocW);
        int newH = std::max(h, allocH);
        bool ok  = allocFboTex(srcFbo, srcTex, newW, newH)
                && allocFboTex(faceTmpFbo, faceTmpTex, newW, newH)
                && allocFboTex(faceBlurFbo, faceBlurTex, newW, newH);
        if (ok) {
            allocW = newW;
            allocH = newH;
        }
        return ok;
    }

    bool ensureMaskTargets(int w, int h) {
        if (w <= 0 || h <= 0) return false;
        if (w <= maskAllocW && h <= maskAllocH && maskBlurTex) return true;
        int newW = std::max(w, maskAllocW);
        int newH = std::max(h, maskAllocH);
        bool ok  = allocFboTex(maskSrcFbo, maskSrcTex, newW, newH)
                && allocFboTex(maskTmpFbo, maskTmpTex, newW, newH)
                && allocFboTex(maskBlurFbo, maskBlurTex, newW, newH);
        if (ok) {
            maskAllocW = newW;
            maskAllocH = newH;
        }
        return ok;
    }

    void destroy() {
        auto delFbo = [](GLuint& f) { if (f) { glDeleteFramebuffers(1, &f); f = 0; } };
        auto delTex = [](GLuint& t) { if (t) { glDeleteTextures(1, &t); t = 0; } };
        delFbo(srcFbo);      delTex(srcTex);
        delFbo(faceTmpFbo);  delTex(faceTmpTex);
        delFbo(faceBlurFbo); delTex(faceBlurTex);
        delFbo(maskSrcFbo);  delTex(maskSrcTex);
        delFbo(maskTmpFbo);  delTex(maskTmpTex);
        delFbo(maskBlurFbo); delTex(maskBlurTex);
        if (blurProg)             { glDeleteProgram(blurProg);             blurProg             = 0; }
        if (glassProg)            { glDeleteProgram(glassProg);            glassProg            = 0; }
        if (masked2dProg)         { glDeleteProgram(masked2dProg);         masked2dProg         = 0; }
        if (maskedExtProg)        { glDeleteProgram(maskedExtProg);        maskedExtProg        = 0; }
        if (shadowExtract2dProg)  { glDeleteProgram(shadowExtract2dProg);  shadowExtract2dProg  = 0; }
        if (shadowExtractExtProg) { glDeleteProgram(shadowExtractExtProg); shadowExtractExtProg = 0; }
        if (shadowBlurProg)       { glDeleteProgram(shadowBlurProg);       shadowBlurProg       = 0; }
        if (vao)           { glDeleteVertexArrays(1, &vao);  vao           = 0; }
        allocW = allocH = 0;
        maskAllocW = maskAllocH = 0;
        ready = false;
    }
};

static SGlassGL g_gl;

// -----------------------------------------------------------------------------
// Saved OpenGL State Guard (leaves Hyprland's GL state cache 100% untouched!)
// -----------------------------------------------------------------------------
struct SGLStateGuard {
    GLint     drawFbo = 0, readFbo = 0;
    GLint     viewport[4]   = {};
    GLint     scissorBox[4] = {};
    GLboolean scissorOn     = GL_FALSE;
    GLboolean blendOn       = GL_FALSE;
    GLboolean stencilOn     = GL_FALSE;
    GLboolean cullOn        = GL_FALSE;
    GLboolean depthOn       = GL_FALSE;
    GLboolean colorMask[4]  = {};
    GLint     blendEqRgb = 0, blendEqA = 0;
    GLint     blendSrcRgb = 0, blendDstRgb = 0, blendSrcA = 0, blendDstA = 0;
    GLint     program = 0, vao = 0, activeTex = 0, tex0 = 0, tex1_2d = 0, tex1_ext = 0, tex2_2d = 0;

    SGLStateGuard() {
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetIntegerv(GL_SCISSOR_BOX, scissorBox);
        scissorOn = glIsEnabled(GL_SCISSOR_TEST);
        blendOn   = glIsEnabled(GL_BLEND);
        stencilOn = glIsEnabled(GL_STENCIL_TEST);
        cullOn    = glIsEnabled(GL_CULL_FACE);
        depthOn   = glIsEnabled(GL_DEPTH_TEST);
        glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
        glGetIntegerv(GL_BLEND_EQUATION_RGB, &blendEqRgb);
        glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &blendEqA);
        glGetIntegerv(GL_BLEND_SRC_RGB, &blendSrcRgb);
        glGetIntegerv(GL_BLEND_DST_RGB, &blendDstRgb);
        glGetIntegerv(GL_BLEND_SRC_ALPHA, &blendSrcA);
        glGetIntegerv(GL_BLEND_DST_ALPHA, &blendDstA);
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTex);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex0);
        glActiveTexture(GL_TEXTURE1);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex1_2d);
        glGetIntegerv(GL_TEXTURE_BINDING_EXTERNAL_OES, &tex1_ext);
        glActiveTexture(GL_TEXTURE2);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex2_2d);
    }

    ~SGLStateGuard() {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(drawFbo));
        glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(readFbo));
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glScissor(scissorBox[0], scissorBox[1], scissorBox[2], scissorBox[3]);
        if (scissorOn) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
        if (blendOn)   glEnable(GL_BLEND);        else glDisable(GL_BLEND);
        if (stencilOn) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
        if (cullOn)    glEnable(GL_CULL_FACE);    else glDisable(GL_CULL_FACE);
        if (depthOn)   glEnable(GL_DEPTH_TEST);   else glDisable(GL_DEPTH_TEST);
        glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
        glBlendEquationSeparate(static_cast<GLenum>(blendEqRgb), static_cast<GLenum>(blendEqA));
        glBlendFuncSeparate(blendSrcRgb, blendDstRgb, blendSrcA, blendDstA);
        glUseProgram(static_cast<GLuint>(program));
        glBindVertexArray(static_cast<GLuint>(vao));
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(tex2_2d));
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(tex1_2d));
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, static_cast<GLuint>(tex1_ext));
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(tex0));
        glActiveTexture(static_cast<GLenum>(activeTex));
    }
};

// -----------------------------------------------------------------------------
// Unified Glass Draw Specification & Render Pass Element
// -----------------------------------------------------------------------------
struct SGlassDrawSpec {
    CBox  monLocalCanvas = {};
    float monScale       = 1.0f;
    float glassX         = 0.0f;
    float glassY         = 0.0f;
    float glassW         = 0.0f;
    float glassH         = 0.0f;
    float radii[4]       = {16.0f, 16.0f, 16.0f, 16.0f};
    float shapeN         = 2.32f;
    float opacity        = 1.0f;
    float scale          = 1.0f;
    float isLight        = 0.0f;
    float tint[4]        = {0.0f, 0.0f, 0.0f, 0.44f};
    float blurSigma      = 6.0f;
    float bevelW         = 14.0f;
    float refractPx      = 11.5f;
    float shadowStrength = 0.0f;
    float specPower      = 0.42f;
    float adaptiveMax    = 0.24f;
    float saturation     = 1.18f;
    float magFactor      = 0.0f;
    float rimEnabled     = 1.0f;
};

class CLibGlassPassElement : public IPassElement {
  public:
    explicit CLibGlassPassElement(const SGlassDrawSpec& spec) : m_spec(spec) {}

    bool needsLiveBlur(Render::CRenderContext&) override { return false; }
    bool needsPrecomputeBlur(Render::CRenderContext&) override { return false; }
    bool undiscardable(Render::CRenderContext&) override { return true; }
    bool disableSimplification(Render::CRenderContext&) override { return true; }
    bool requiresFullDamage(Render::CRenderContext&) override { return true; }
    const char* passName() override { return "CLibGlassPassElement"; }
    ePassElementType type() override { return EK_CUSTOM; }

    std::optional<CBox> boundingBox(Render::CRenderContext&) override {
        return m_spec.monLocalCanvas;
    }

    std::vector<UP<IPassElement>> draw(Render::CRenderContext& ctx) override {
        if (g_unloading.load(std::memory_order_acquire))
            return {};
        if (!g_pHyprRenderer || g_pHyprRenderer->type() != Render::IHyprRenderer::RT_GL)
            return {};
        if (m_spec.opacity <= 0.001f || m_spec.glassW <= 1.0f || m_spec.glassH <= 1.0f)
            return {};

        // Custom passes bypass Hyprland's usual damage culling. Check the
        // actual repaint here too, including any buffer-age repair damage.
        if (!GlassDamage::intersects(ctx.m_data.damage, GlassDamage::pixels(m_spec.monLocalCanvas, m_spec.monScale)))
            return {};

        auto fb = ctx.m_data.currentFB;
        if (!fb)
            return {};
        auto* glfb = dynamic_cast<Render::GL::CGLFramebuffer*>(fb.get());
        if (!glfb)
            return {};

        int fbW = static_cast<int>(std::lround(fb->m_size.x));
        int fbH = static_cast<int>(std::lround(fb->m_size.y));
        if (fbW <= 0 || fbH <= 0)
            return {};

        float scale = std::max(m_spec.monScale, 1.0f);
        int rx0     = static_cast<int>(std::lround(m_spec.monLocalCanvas.x * scale));
        int ry0     = static_cast<int>(std::lround(m_spec.monLocalCanvas.y * scale));
        int capW    = static_cast<int>(std::lround(m_spec.monLocalCanvas.width * scale));
        int capH    = static_cast<int>(std::lround(m_spec.monLocalCanvas.height * scale));
        if (capW <= 4 || capH <= 4)
            return {};

        int visRx0 = std::clamp(rx0, 0, fbW);
        int visRy0 = std::clamp(ry0, 0, fbH);
        int visRx1 = std::clamp(rx0 + capW, 0, fbW);
        int visRy1 = std::clamp(ry0 + capH, 0, fbH);
        int visW   = visRx1 - visRx0;
        int visH   = visRy1 - visRy0;
        if (visW <= 4 || visH <= 4)
            return {};

        float adjGlassX  = m_spec.glassX - static_cast<float>(visRx0 - rx0) / scale;
        float adjGlassY  = m_spec.glassY - static_cast<float>(visRy0 - ry0) / scale;
        float visCanvasW = static_cast<float>(visW) / scale;
        float visCanvasH = static_cast<float>(visH) / scale;

        SGLStateGuard stateGuard;

        if (!g_gl.ensureInit() || !g_gl.ensureTargets(visW, visH))
            return {};

        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DEPTH_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glBlendEquation(GL_FUNC_ADD);
        glBindVertexArray(g_gl.vao);

        GLuint sourceTex = 0;
        float  srcUvOx = 0.0f, srcUvOy = 0.0f;
        float  srcUvSx = 1.0f, srcUvSy = 1.0f;
        float  srcUvMinX = 0.001f, srcUvMinY = 0.001f;
        float  srcUvMaxX = 0.999f, srcUvMaxY = 0.999f;
        float  srcInvW   = 1.0f / static_cast<float>(g_gl.allocW);
        float  srcInvH   = 1.0f / static_cast<float>(g_gl.allocH);

        auto fbTex = fb->getTexture();
        if (fbTex && fbTex->m_texID != 0) {
            sourceTex = fbTex->m_texID;
            srcUvOx   = static_cast<float>(visRx0) / static_cast<float>(fbW);
            srcUvOy   = static_cast<float>(visRy0) / static_cast<float>(fbH);
            srcUvSx   = static_cast<float>(visW) / static_cast<float>(fbW);
            srcUvSy   = static_cast<float>(visH) / static_cast<float>(fbH);
            srcInvW   = 1.0f / static_cast<float>(fbW);
            srcInvH   = 1.0f / static_cast<float>(fbH);
            srcUvMinX = 0.5f * srcInvW;
            srcUvMinY = 0.5f * srcInvH;
            srcUvMaxX = 1.0f - 0.5f * srcInvW;
            srcUvMaxY = 1.0f - 0.5f * srcInvH;
        } else {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, glfb->getFBID());
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_gl.srcFbo);
            glBlitFramebuffer(visRx0, visRy0, visRx1, visRy1,
                              0, 0, visW, visH,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
            sourceTex = g_gl.srcTex;
            srcUvOx   = 0.0f;
            srcUvOy   = 0.0f;
            srcUvSx   = static_cast<float>(visW) / static_cast<float>(g_gl.allocW);
            srcUvSy   = static_cast<float>(visH) / static_cast<float>(g_gl.allocH);
            srcUvMinX = 0.5f * srcInvW;
            srcUvMinY = 0.5f * srcInvH;
            srcUvMaxX = (static_cast<float>(visW) - 0.5f) * srcInvW;
            srcUvMaxY = (static_cast<float>(visH) - 0.5f) * srcInvH;
        }

        // Tightly scissor blur pass around the glass body (+ margin for refraction)
        float margin = std::max(m_spec.blurSigma * 3.0f, 36.0f);
        int sx0 = std::clamp(static_cast<int>(std::floor((adjGlassX - margin) * scale)), 0, visW);
        int sy0 = std::clamp(static_cast<int>(std::floor((adjGlassY - margin) * scale)), 0, visH);
        int sx1 = std::clamp(static_cast<int>(std::ceil((adjGlassX + m_spec.glassW + margin) * scale)), 0, visW);
        int sy1 = std::clamp(static_cast<int>(std::ceil((adjGlassY + m_spec.glassH + margin) * scale)), 0, visH);

        glViewport(0, 0, visW, visH);
        glEnable(GL_SCISSOR_TEST);
        glScissor(sx0, sy0, std::max(sx1 - sx0, 1), std::max(sy1 - sy0, 1));

        glUseProgram(g_gl.blurProg);
        glUniform1i(g_gl.uBlurTex, 0);
        glActiveTexture(GL_TEXTURE0);

        float faceSigma  = std::max(m_spec.blurSigma, 0.5f) * scale;
        float faceRadius = std::clamp(std::ceil(faceSigma * 2.4f), 4.0f, 32.0f);

        float bufScaleX = static_cast<float>(visW) / static_cast<float>(g_gl.allocW);
        float bufScaleY = static_cast<float>(visH) / static_cast<float>(g_gl.allocH);
        float invAllocH = 1.0f / static_cast<float>(g_gl.allocH);
        float bufMinX   = 0.5f / static_cast<float>(g_gl.allocW);
        float bufMinY   = 0.5f / static_cast<float>(g_gl.allocH);
        float bufMaxX   = (static_cast<float>(visW) - 0.5f) / static_cast<float>(g_gl.allocW);
        float bufMaxY   = (static_cast<float>(visH) - 0.5f) / static_cast<float>(g_gl.allocH);

        auto runBlur = [&](GLuint dstFbo, GLuint inTex,
                           float ox, float oy, float sx, float sy,
                           float minX, float minY, float maxX, float maxY,
                           float dx, float dy, float sigma, float radius) {
            glBindFramebuffer(GL_FRAMEBUFFER, dstFbo);
            glBindTexture(GL_TEXTURE_2D, inTex);
            glUniform2f(g_gl.uBlurUvOrigin, ox, oy);
            glUniform2f(g_gl.uBlurUvSize, sx, sy);
            glUniform2f(g_gl.uBlurUvMin, minX, minY);
            glUniform2f(g_gl.uBlurUvMax, maxX, maxY);
            glUniform2f(g_gl.uBlurDir, dx, dy);
            glUniform1f(g_gl.uBlurSigma, sigma);
            glUniform1f(g_gl.uBlurRadius, radius);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        };

        // Single uniform separable Gaussian blur (H then V)
        runBlur(g_gl.faceTmpFbo, sourceTex,
                srcUvOx, srcUvOy, srcUvSx, srcUvSy,
                srcUvMinX, srcUvMinY, srcUvMaxX, srcUvMaxY,
                srcInvW, 0.0f, faceSigma, faceRadius);
        runBlur(g_gl.faceBlurFbo, g_gl.faceTmpTex,
                0.0f, 0.0f, bufScaleX, bufScaleY,
                bufMinX, bufMinY, bufMaxX, bufMaxY,
                0.0f, invAllocH, faceSigma, faceRadius);

        // Composite Liquid Glass + optional drop shadow directly into live currentFB
        glBindFramebuffer(GL_FRAMEBUFFER, glfb->getFBID());
        glViewport(visRx0, visRy0, visW, visH);
        glDisable(GL_SCISSOR_TEST);

        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

        glUseProgram(g_gl.glassProg);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, g_gl.faceBlurTex);
        glUniform1i(g_gl.uGlassBlurTex, 0);

        glUniform2f(g_gl.uGlassBufScale, bufScaleX, bufScaleY);
        glUniform2f(g_gl.uGlassCanvasSize, visCanvasW, visCanvasH);
        glUniform2f(g_gl.uGlassPos, adjGlassX, adjGlassY);
        glUniform2f(g_gl.uGlassSize, m_spec.glassW, m_spec.glassH);
        glUniform4f(g_gl.uGlassRadii, m_spec.radii[0], m_spec.radii[1], m_spec.radii[2], m_spec.radii[3]);
        glUniform1f(g_gl.uGlassShapeN, m_spec.shapeN);
        glUniform1f(g_gl.uGlassOpacity, m_spec.opacity);
        glUniform1f(g_gl.uGlassScale, m_spec.scale);
        glUniform1f(g_gl.uGlassDpiScale, scale);
        glUniform1f(g_gl.uGlassIsLight, m_spec.isLight);
        glUniform4f(g_gl.uGlassTint, m_spec.tint[0], m_spec.tint[1], m_spec.tint[2], m_spec.tint[3]);
        glUniform4f(g_gl.uGlassOptics, m_spec.bevelW, m_spec.refractPx, m_spec.shadowStrength, m_spec.specPower);
        glUniform4f(g_gl.uGlassOptics2, m_spec.adaptiveMax, m_spec.saturation, m_spec.magFactor, m_spec.rimEnabled);

        glDrawArrays(GL_TRIANGLES, 0, 3);
        return {};
    }

  private:
    SGlassDrawSpec m_spec;
};

// -----------------------------------------------------------------------------
// Alpha-Masked Liquid Glass Pass Element (Quickshell overlays, toasts & popups)
// -----------------------------------------------------------------------------
struct SMaskedGlassDrawSpec {
    CBox                 monLocalCanvas = {};
    CBox                 monLocalSurf   = {};
    float                monScale       = 1.0f;
    float                opacity        = 1.0f;
    float                baseAlpha      = 0.14f;
    float                blurSigma      = 5.6f;
    float                refractPx      = 9.5f;
    float                shadowStrength = 0.88f;
    float                shadowSigma    = 10.5f;
    float                adaptiveMax    = 0.28f;
    float                saturation     = 1.20f;
    float                tint[4]        = {0.0f, 0.0f, 0.0f, 0.36f};
    SP<Render::ITexture> surfTex;
};

class CLibGlassMaskedPassElement : public IPassElement {
  public:
    explicit CLibGlassMaskedPassElement(const SMaskedGlassDrawSpec& spec) : m_spec(spec) {}

    bool needsLiveBlur(Render::CRenderContext&) override { return false; }
    bool needsPrecomputeBlur(Render::CRenderContext&) override { return false; }
    bool undiscardable(Render::CRenderContext&) override { return true; }
    bool disableSimplification(Render::CRenderContext&) override { return true; }
    bool requiresFullDamage(Render::CRenderContext&) override { return true; }
    const char* passName() override { return "CLibGlassMaskedPassElement"; }
    ePassElementType type() override { return EK_CUSTOM; }

    std::optional<CBox> boundingBox(Render::CRenderContext&) override {
        return m_spec.monLocalCanvas;
    }

    std::vector<UP<IPassElement>> draw(Render::CRenderContext& ctx) override {
        if (g_unloading.load(std::memory_order_acquire))
            return {};
        if (!g_pHyprRenderer || g_pHyprRenderer->type() != Render::IHyprRenderer::RT_GL)
            return {};
        if (!m_spec.surfTex || m_spec.surfTex->m_texID == 0 || m_spec.opacity <= 0.001f)
            return {};
        if (m_spec.monLocalSurf.width <= 1.0 || m_spec.monLocalSurf.height <= 1.0)
            return {};

        // Custom passes bypass Hyprland's usual damage culling. Check the
        // actual repaint here too, including any buffer-age repair damage.
        if (!GlassDamage::intersects(ctx.m_data.damage, GlassDamage::pixels(m_spec.monLocalCanvas, m_spec.monScale)))
            return {};

        auto fb = ctx.m_data.currentFB;
        if (!fb)
            return {};
        auto* glfb = dynamic_cast<Render::GL::CGLFramebuffer*>(fb.get());
        if (!glfb)
            return {};

        int fbW = static_cast<int>(std::lround(fb->m_size.x));
        int fbH = static_cast<int>(std::lround(fb->m_size.y));
        if (fbW <= 0 || fbH <= 0)
            return {};

        float scale = std::max(m_spec.monScale, 1.0f);
        int rx0     = static_cast<int>(std::lround(m_spec.monLocalCanvas.x * scale));
        int ry0     = static_cast<int>(std::lround(m_spec.monLocalCanvas.y * scale));
        int capW    = static_cast<int>(std::lround(m_spec.monLocalCanvas.width * scale));
        int capH    = static_cast<int>(std::lround(m_spec.monLocalCanvas.height * scale));
        if (capW <= 4 || capH <= 4)
            return {};

        int visRx0 = std::clamp(rx0, 0, fbW);
        int visRy0 = std::clamp(ry0, 0, fbH);
        int visRx1 = std::clamp(rx0 + capW, 0, fbW);
        int visRy1 = std::clamp(ry0 + capH, 0, fbH);
        int visW   = visRx1 - visRx0;
        int visH   = visRy1 - visRy0;
        if (visW <= 4 || visH <= 4)
            return {};

        bool isExt = (m_spec.surfTex->m_type == Render::TEXTURE_EXTERNAL);

        // Adaptive downsample divisor keeps 5K 240Hz overlays under 0.15ms while
        // preserving exact smooth Gaussian frost (Nyquist-safe for sigma >= 4px).
        int64_t visPixels = static_cast<int64_t>(visW) * static_cast<int64_t>(visH);
        int     div       = (visPixels > 2500000) ? 4 : ((visPixels > 450000) ? 2 : 1);
        int     blurW     = std::max(visW / div, 4);
        int     blurH     = std::max(visH / div, 4);

        SGLStateGuard stateGuard;

        if (!g_gl.ensureInit() || !g_gl.ensureMaskTargets(blurW, blurH))
            return {};

        GLuint                 prog = isExt ? g_gl.maskedExtProg : g_gl.masked2dProg;
        const SMaskedUniforms& uni  = isExt ? g_gl.uMaskedExt : g_gl.uMasked2d;
        if (!prog)
            return {};

        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DEPTH_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glBlendEquation(GL_FUNC_ADD);
        glBindVertexArray(g_gl.vao);

        // Hardware linear-filtered downsample blit into maskSrcFbo
        glBindFramebuffer(GL_READ_FRAMEBUFFER, glfb->getFBID());
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_gl.maskSrcFbo);
        glBlitFramebuffer(visRx0, visRy0, visRx1, visRy1,
                          0, 0, blurW, blurH,
                          GL_COLOR_BUFFER_BIT, GL_LINEAR);

        // Separable uniform Gaussian blur at downsampled resolution
        glViewport(0, 0, blurW, blurH);
        glUseProgram(g_gl.blurProg);
        glUniform1i(g_gl.uBlurTex, 0);
        glActiveTexture(GL_TEXTURE0);

        float effDiv     = static_cast<float>(visW) / static_cast<float>(blurW);
        float blurSigma  = std::max(m_spec.blurSigma * scale / std::max(effDiv, 1.0f), 0.75f);
        float blurRadius = std::clamp(std::ceil(blurSigma * 2.4f), 3.0f, 32.0f);

        float bufScaleX = static_cast<float>(blurW) / static_cast<float>(g_gl.maskAllocW);
        float bufScaleY = static_cast<float>(blurH) / static_cast<float>(g_gl.maskAllocH);
        float invAllocW = 1.0f / static_cast<float>(g_gl.maskAllocW);
        float invAllocH = 1.0f / static_cast<float>(g_gl.maskAllocH);
        float bufMinX   = 0.5f * invAllocW;
        float bufMinY   = 0.5f * invAllocH;
        float bufMaxX   = (static_cast<float>(blurW) - 0.5f) * invAllocW;
        float bufMaxY   = (static_cast<float>(blurH) - 0.5f) * invAllocH;

        auto runMaskBlur = [&](GLuint dstFbo, GLuint inTex, float dx, float dy) {
            glBindFramebuffer(GL_FRAMEBUFFER, dstFbo);
            glBindTexture(GL_TEXTURE_2D, inTex);
            glUniform2f(g_gl.uBlurUvOrigin, 0.0f, 0.0f);
            glUniform2f(g_gl.uBlurUvSize, bufScaleX, bufScaleY);
            glUniform2f(g_gl.uBlurUvMin, bufMinX, bufMinY);
            glUniform2f(g_gl.uBlurUvMax, bufMaxX, bufMaxY);
            glUniform2f(g_gl.uBlurDir, dx, dy);
            glUniform1f(g_gl.uBlurSigma, blurSigma);
            glUniform1f(g_gl.uBlurRadius, blurRadius);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        };

        runMaskBlur(g_gl.maskTmpFbo, g_gl.maskSrcTex, invAllocW, 0.0f);
        runMaskBlur(g_gl.maskBlurFbo, g_gl.maskTmpTex, 0.0f, invAllocH);

        float visX0      = static_cast<float>(visRx0) / scale;
        float visY0      = static_cast<float>(visRy0) / scale;
        float visCanvasW = static_cast<float>(visW) / scale;
        float visCanvasH = static_cast<float>(visH) / scale;

        float surfW       = static_cast<float>(m_spec.monLocalSurf.width);
        float surfH       = static_cast<float>(m_spec.monLocalSurf.height);
        float surfOriginX = (visX0 - static_cast<float>(m_spec.monLocalSurf.x)) / surfW;
        float surfOriginY = (visY0 - static_cast<float>(m_spec.monLocalSurf.y)) / surfH;
        float surfScaleX  = visCanvasW / surfW;
        float surfScaleY  = visCanvasH / surfH;

        glActiveTexture(GL_TEXTURE1);
        GLenum surfTarget = isExt ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
        glBindTexture(surfTarget, m_spec.surfTex->m_texID);
        glTexParameteri(surfTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(surfTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(surfTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(surfTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

        // True separable dual-Gaussian alpha-mask drop shadow (reuses maskSrc/maskTmp after maskBlurFbo is done)
        float  effShadowStrength = m_spec.shadowStrength;
        float  shScaleX          = bufScaleX;
        float  shScaleY          = bufScaleY;
        float  shMinX            = bufMinX;
        float  shMinY            = bufMinY;
        float  shMaxX            = bufMaxX;
        float  shMaxY            = bufMaxY;

        GLuint                        shExtProg = isExt ? g_gl.shadowExtractExtProg : g_gl.shadowExtract2dProg;
        const SShadowExtractUniforms& shExtUni  = isExt ? g_gl.uShadowExtractExt : g_gl.uShadowExtract2d;

        if (effShadowStrength > 0.001f && shExtProg && g_gl.shadowBlurProg) {
            int shW = std::clamp(static_cast<int>(std::lround(visCanvasW * 0.5f)), 4, blurW);
            int shH = std::clamp(static_cast<int>(std::lround(visCanvasH * 0.5f)), 4, blurH);

            shScaleX = static_cast<float>(shW) / static_cast<float>(g_gl.maskAllocW);
            shScaleY = static_cast<float>(shH) / static_cast<float>(g_gl.maskAllocH);
            shMinX   = 0.5f * invAllocW;
            shMinY   = 0.5f * invAllocH;
            shMaxX   = (static_cast<float>(shW) - 0.5f) * invAllocW;
            shMaxY   = (static_cast<float>(shH) - 0.5f) * invAllocH;

            glViewport(0, 0, shW, shH);

            // 1. Extract silhouette alpha mask into maskSrcFbo (.rg)
            glBindFramebuffer(GL_FRAMEBUFFER, g_gl.maskSrcFbo);
            glUseProgram(shExtProg);
            glUniform1i(shExtUni.uSurfTex, 1);
            glUniform2f(shExtUni.uSurfOrigin, surfOriginX, surfOriginY);
            glUniform2f(shExtUni.uSurfScale, surfScaleX, surfScaleY);
            glUniform1f(shExtUni.uBaseAlpha, m_spec.baseAlpha);
            glDrawArrays(GL_TRIANGLES, 0, 3);

            // 2. Separable dual-sigma Gaussian blur (wide ambient in .r, tight contact in .g)
            float shPxPerLogX = static_cast<float>(shW) / std::max(visCanvasW, 1.0f);
            float shPxPerLogY = static_cast<float>(shH) / std::max(visCanvasH, 1.0f);
            float wideLog     = std::max(m_spec.shadowSigma, 2.0f);
            float tightLog    = std::clamp(wideLog * 0.27f, 1.8f, 3.2f);

            float wideSigX  = std::max(wideLog * shPxPerLogX, 1.2f);
            float tightSigX = std::max(tightLog * shPxPerLogX, 0.85f);
            float radX      = std::clamp(std::ceil(wideSigX * 2.8f), 3.0f, 32.0f);

            float wideSigY  = std::max(wideLog * shPxPerLogY, 1.2f);
            float tightSigY = std::max(tightLog * shPxPerLogY, 0.85f);
            float radY      = std::clamp(std::ceil(wideSigY * 2.8f), 3.0f, 32.0f);

            glUseProgram(g_gl.shadowBlurProg);
            glUniform1i(g_gl.uShBlurTex, 0);
            glUniform2f(g_gl.uShBlurUvSize, shScaleX, shScaleY);
            glUniform2f(g_gl.uShBlurUvMin, shMinX, shMinY);
            glUniform2f(g_gl.uShBlurUvMax, shMaxX, shMaxY);
            glActiveTexture(GL_TEXTURE0);

            // H-pass: maskSrcTex -> maskTmpFbo
            glBindFramebuffer(GL_FRAMEBUFFER, g_gl.maskTmpFbo);
            glBindTexture(GL_TEXTURE_2D, g_gl.maskSrcTex);
            glUniform2f(g_gl.uShBlurDir, invAllocW, 0.0f);
            glUniform2f(g_gl.uShBlurSigmas, wideSigX, tightSigX);
            glUniform1f(g_gl.uShBlurRadius, radX);
            glDrawArrays(GL_TRIANGLES, 0, 3);

            // V-pass: maskTmpTex -> maskSrcFbo
            glBindFramebuffer(GL_FRAMEBUFFER, g_gl.maskSrcFbo);
            glBindTexture(GL_TEXTURE_2D, g_gl.maskTmpTex);
            glUniform2f(g_gl.uShBlurDir, 0.0f, invAllocH);
            glUniform2f(g_gl.uShBlurSigmas, wideSigY, tightSigY);
            glUniform1f(g_gl.uShBlurRadius, radY);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        } else {
            effShadowStrength = 0.0f;
        }

        // Composite alpha-masked Liquid Glass + smooth Gaussian drop shadow into live currentFB
        glBindFramebuffer(GL_FRAMEBUFFER, glfb->getFBID());
        glViewport(visRx0, visRy0, visW, visH);

        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

        glUseProgram(prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, g_gl.maskBlurTex);
        glUniform1i(uni.uBlurTex, 0);

        glActiveTexture(GL_TEXTURE1);
        glBindTexture(surfTarget, m_spec.surfTex->m_texID);
        glUniform1i(uni.uSurfTex, 1);

        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, g_gl.maskSrcTex);
        glUniform1i(uni.uShadowTex, 2);

        float edgeFadeLeft   = (visRx0 > 0) ? 1.0f : 0.0f;
        float edgeFadeRight  = (visRx1 < fbW) ? 1.0f : 0.0f;
        float edgeFadeTop    = (visRy0 > 0) ? 1.0f : 0.0f;
        float edgeFadeBottom = (visRy1 < fbH) ? 1.0f : 0.0f;

        glUniform2f(uni.uBufScale, bufScaleX, bufScaleY);
        glUniform2f(uni.uShadowScale, shScaleX, shScaleY);
        glUniform2f(uni.uShadowMin, shMinX, shMinY);
        glUniform2f(uni.uShadowMax, shMaxX, shMaxY);
        glUniform4f(uni.uEdgeFade, edgeFadeLeft, edgeFadeRight, edgeFadeTop, edgeFadeBottom);
        glUniform2f(uni.uCanvasSize, visCanvasW, visCanvasH);
        glUniform2f(uni.uSurfOrigin, surfOriginX, surfOriginY);
        glUniform2f(uni.uSurfScale, surfScaleX, surfScaleY);
        glUniform2f(uni.uSurfPx, 1.0f / surfW, 1.0f / surfH);
        glUniform1f(uni.uOpacity, m_spec.opacity);
        glUniform1f(uni.uDpiScale, scale);
        glUniform1f(uni.uBaseAlpha, m_spec.baseAlpha);
        glUniform4f(uni.uTint, m_spec.tint[0], m_spec.tint[1], m_spec.tint[2], m_spec.tint[3]);
        glUniform4f(uni.uOptics, m_spec.refractPx, effShadowStrength, m_spec.adaptiveMax, m_spec.saturation);

        glDrawArrays(GL_TRIANGLES, 0, 3);
        return {};
    }

  private:
    SMaskedGlassDrawSpec m_spec;
};

// -----------------------------------------------------------------------------
// Window Classification & Workspace-Offset Helpers
// -----------------------------------------------------------------------------
enum class EBuiltinGlassRule {
    None,
    Foot,
    Lyra,
    OrionLegacy,
};

static bool isFootProcess(int32_t pid) {
    if (pid <= 0) return false;
    static std::unordered_map<int32_t, bool> cache;
    if (auto it = cache.find(pid); it != cache.end())
        return it->second;

    if (cache.size() > 256)
        cache.clear();

    bool        isFoot = false;
    std::string path   = "/proc/" + std::to_string(pid) + "/comm";
    int         fd     = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        char    buf[64] = {};
        ssize_t n       = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
                --n;
            buf[n] = '\0';
            std::string comm(buf);
            if (comm == "foot" || comm == "footclient")
                isFoot = true;
        }
    }
    cache[pid] = isFoot;
    return isFoot;
}

static EBuiltinGlassRule classifyBuiltinRule(PHLWINDOW pWindow) {
    if (!pWindow) return EBuiltinGlassRule::None;
    const auto& cls  = pWindow->metadata().appID();
    const auto& icls = pWindow->metadata().initialAppID();

    if (cls == "foot" || cls == "org.codeberg.dnkl.foot" || cls == "footclient"
        || icls == "foot" || icls == "org.codeberg.dnkl.foot" || icls == "footclient"
        || isFootProcess(static_cast<int32_t>(pWindow->backend().pid())))
        return EBuiltinGlassRule::Foot;

    if (cls == "lyra" || icls == "lyra")
        return EBuiltinGlassRule::Lyra;

    if (cls == "com.doublone.Orion.native" || cls == "com.doublone.Orion"
        || icls == "com.doublone.Orion.native" || icls == "com.doublone.Orion")
        return EBuiltinGlassRule::OrionLegacy;

    return EBuiltinGlassRule::None;
}

static Vector2D windowRenderOffset(PHLWINDOW win) {
    Vector2D off = win->presentation().floatingOffset();
    if (!static_cast<bool>(win->m_state & Desktop::View::WINDOW_STATE_PINNED)
        && win->m_workspace && win->m_workspace->m_renderOffset) {
        off += win->m_workspace->m_renderOffset->value();
    }
    return off;
}

static float glassWindowRadius(PHLWINDOW win, PHLMONITOR monitor, const CBox& box) {
    if (box.width >= monitor->m_size.x - 1.0 && box.height >= monitor->m_size.y - 1.0)
        return 0.0f;
    const float radius = win->presentation().rounding();
    return radius <= 0.5f ? 12.0f : radius;
}

static bool computeOrionLegacyWorldBox(PHLWINDOW win, CBox& outBox, bool& outIsDark) {
    if (!win || !win->mapped()) return false;
    CBox wbox = win->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
    if (wbox.width <= 4.0 || wbox.height <= 4.0) return false;

    OrionGlassSlot slot{};
    if (!g_shm.findOrionLegacySlot(static_cast<int32_t>(win->backend().pid()),
                                   static_cast<float>(wbox.width),
                                   static_cast<float>(wbox.height),
                                   slot)) {
        return false;
    }

    double sx = std::clamp(static_cast<double>(slot.x), 0.0, wbox.width);
    double sy = std::clamp(static_cast<double>(slot.y), 0.0, wbox.height);
    double sw = std::clamp(static_cast<double>(slot.w) + 2.0, 0.0, wbox.width - sx);
    double sh = std::clamp(static_cast<double>(slot.h), 0.0, wbox.height - sy);
    if (sw <= 1.0 || sh <= 1.0) return false;

    Vector2D off = windowRenderOffset(win);
    outBox       = {wbox.x + off.x + sx, wbox.y + off.y + sy, sw, sh};
    outIsDark    = (slot.is_dark != 0);
    return true;
}

// -----------------------------------------------------------------------------
// Unified Window Decoration (DECORATION_LAYER_UNDER)
// Serves: native libglass SHM regions, Orion legacy SHM, foot, and lyra!
// -----------------------------------------------------------------------------
class CLibGlassDeco;
static std::vector<CLibGlassDeco*> g_decos;

class CLibGlassDeco : public IHyprWindowDecoration {
  public:
    explicit CLibGlassDeco(PHLWINDOW pWindow)
        : IHyprWindowDecoration(pWindow), m_pWindow(pWindow) {
        g_decos.push_back(this);
    }

    ~CLibGlassDeco() override {
        std::erase(g_decos, this);
    }

    SDecorationPositioningInfo getPositioningInfo() override {
        SDecorationPositioningInfo info;
        info.policy   = DECORATION_POSITION_ABSOLUTE;
        info.edges    = 0;
        info.priority = 10;
        info.reserved = false;
        return info;
    }

    void onPositioningReply(const SDecorationPositioningReply&) override {}
    eDecorationType getDecorationType() override { return DECORATION_CUSTOM; }
    eDecorationLayer getDecorationLayer() override { return DECORATION_LAYER_UNDER; }
    uint64_t getDecorationFlags() override { return DECORATION_NON_SOLID; }
    std::string getDisplayName() override { return "LibGlass"; }
    void updateWindow(PHLWINDOW) override {}
    void damageEntire() override {}

    void draw(Render::CRenderContext& ctx, PHLMONITOR pMonitor, float const& a, const Render::SWindowRenderPresentation&) override {
        if (g_unloading.load(std::memory_order_acquire))
            return;
        auto win = m_pWindow.lock();
        if (!win || !pMonitor || !win->mapped() || !g_pHyprRenderer)
            return;

        CBox wbox = win->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
        if (wbox.width <= 4.0 || wbox.height <= 4.0)
            return;

        Vector2D off      = windowRenderOffset(win);
        float    winAlpha = std::clamp(a, 0.0f, 1.0f);
        bool     isActive = Desktop::focusState() && Desktop::focusState()->isWindowActive(win);
        float    winRad   = glassWindowRadius(win, pMonitor, wbox);

        // 1. Native libglass SHM regions (highest priority — any app!)
        std::vector<LibGlassRegion> regions;
        g_shm.collectNativeRegions(static_cast<int32_t>(win->backend().pid()),
                                   static_cast<float>(wbox.width),
                                   static_cast<float>(wbox.height),
                                   regions);
        if (!regions.empty()) {
            for (const auto& reg : regions) {
                float pad     = std::max(reg.canvas_pad, 0.0f);
                bool  hasShad = ((reg.flags & LIBGLASS_FLAG_SHADOW) != 0u) && (reg.shadow_strength > 0.001f);
                double rx     = static_cast<double>(reg.x);
                double ry     = static_cast<double>(reg.y);
                double rw     = static_cast<double>(reg.w);
                double rh     = static_cast<double>(reg.h);

                if ((reg.flags & LIBGLASS_FLAG_EDGE_EXPAND) != 0u) {
                    rw = std::min(rw + 2.0, std::max(0.0, wbox.width - rx));
                }

                // Canvas box: either full window (when canvas_pad > 0 for floating HUD shadow)
                // or tight region rect (e.g. sidebar / window panel).
                CBox canvasWorld{};
                float glassX = 0.0f;
                float glassY = 0.0f;
                if (hasShad || pad > 0.5f) {
                    double cx0 = std::max(0.0, rx - pad);
                    double cy0 = std::max(0.0, ry - pad);
                    double cx1 = std::min(wbox.width, rx + rw + pad);
                    double cy1 = std::min(wbox.height, ry + rh + pad);
                    if (cx1 - cx0 <= 4.0 || cy1 - cy0 <= 4.0) continue;
                    canvasWorld = {wbox.x + off.x + cx0, wbox.y + off.y + cy0, cx1 - cx0, cy1 - cy0};
                    glassX      = static_cast<float>(rx - cx0);
                    glassY      = static_cast<float>(ry - cy0);
                } else {
                    canvasWorld = {wbox.x + off.x + rx, wbox.y + off.y + ry, rw, rh};
                    glassX      = 0.0f;
                    glassY      = 0.0f;
                }

                SGlassDrawSpec spec;
                spec.monLocalCanvas = {
                    canvasWorld.x - pMonitor->m_position.x,
                    canvasWorld.y - pMonitor->m_position.y,
                    canvasWorld.width,
                    canvasWorld.height,
                };
                spec.monScale = pMonitor->m_scale;
                spec.glassX   = glassX;
                spec.glassY   = glassY;
                spec.glassW   = static_cast<float>(rw);
                spec.glassH   = static_cast<float>(rh);
                for (int c = 0; c < 4; ++c) {
                    spec.radii[c] = (reg.radii[c] < 0.0f) ? winRad : reg.radii[c];
                }
                spec.shapeN         = (reg.shape_n > 0.5f) ? reg.shape_n : 2.32f;
                spec.opacity        = std::clamp(reg.opacity * winAlpha, 0.0f, 1.0f);
                spec.scale          = (reg.scale > 0.01f) ? reg.scale : 1.0f;
                spec.isLight        = ((reg.flags & LIBGLASS_FLAG_LIGHT) != 0u) ? 1.0f : 0.0f;
                spec.tint[0]        = reg.tint[0];
                spec.tint[1]        = reg.tint[1];
                spec.tint[2]        = reg.tint[2];
                spec.tint[3]        = reg.tint[3];
                spec.blurSigma      = (reg.blur_sigma > 0.1f) ? reg.blur_sigma : 6.0f;
                spec.bevelW         = (reg.bevel_w > 0.1f) ? reg.bevel_w : 14.0f;
                spec.refractPx      = reg.refract_px;
                spec.shadowStrength = hasShad ? reg.shadow_strength : 0.0f;
                spec.specPower      = reg.spec_power;
                if ((reg.flags & LIBGLASS_FLAG_FOCUS_RIM) != 0u && !isActive) {
                    spec.specPower *= 0.60f;
                }
                spec.adaptiveMax = reg.adaptive_max;
                spec.saturation  = (reg.saturation > 0.01f) ? reg.saturation : 1.16f;
                spec.magFactor   = ((reg.flags & LIBGLASS_FLAG_MAGNIFY) != 0u) ? 0.008f : 0.0f;
                spec.rimEnabled  = ((reg.flags & LIBGLASS_FLAG_NO_RIM) != 0u) ? 0.0f : 1.0f;

                Render::IHyprRenderer::addPassElement(ctx, makeUnique<CLibGlassPassElement>(spec));
            }
            return;
        }

        // 2. Built-in declarative & legacy compatibility rules
        auto rule = classifyBuiltinRule(win);
        if (rule == EBuiltinGlassRule::OrionLegacy) {
            CBox sideWorld{};
            bool isDark = true;
            if (!computeOrionLegacyWorldBox(win, sideWorld, isDark)) {
                return;
            }

            SGlassDrawSpec spec;
            spec.monLocalCanvas = {
                sideWorld.x - pMonitor->m_position.x,
                sideWorld.y - pMonitor->m_position.y,
                sideWorld.width,
                sideWorld.height,
            };
            spec.monScale = pMonitor->m_scale;
            spec.glassX   = 0.0f;
            spec.glassY   = 0.0f;
            spec.glassW   = static_cast<float>(sideWorld.width);
            spec.glassH   = static_cast<float>(sideWorld.height);
            // Rounded outer left corners, flush square inner divider edge
            float r       = winRad;
            spec.radii[0] = r;
            spec.radii[1] = 0.0f;
            spec.radii[2] = 0.0f;
            spec.radii[3] = r;
            spec.shapeN   = 2.32f;
            spec.opacity  = winAlpha;
            spec.scale    = 1.0f;
            spec.isLight  = isDark ? 0.0f : 1.0f;
            if (isDark) {
                spec.tint[0]     = 0.0f;
                spec.tint[1]     = 0.0f;
                spec.tint[2]     = 0.0f;
                spec.tint[3]     = 0.44f;
                spec.adaptiveMax = 0.26f;
                spec.specPower   = 0.14f;
            } else {
                spec.tint[0]     = 0.96f;
                spec.tint[1]     = 0.96f;
                spec.tint[2]     = 0.98f;
                spec.tint[3]     = 0.58f;
                spec.adaptiveMax = 0.20f;
                spec.specPower   = 0.42f;
            }
            spec.blurSigma      = 6.4f;
            spec.bevelW         = 10.0f;
            spec.refractPx      = 8.5f;
            spec.shadowStrength = 0.0f;
            spec.saturation     = 1.12f;
            spec.magFactor      = 0.0f;
            spec.rimEnabled     = 1.0f;

            Render::IHyprRenderer::addPassElement(ctx, makeUnique<CLibGlassPassElement>(spec));
            return;
        }

        if (rule == EBuiltinGlassRule::Foot || rule == EBuiltinGlassRule::Lyra) {
            CBox worldBox    = {wbox.x + off.x, wbox.y + off.y, wbox.width, wbox.height};

            SGlassDrawSpec spec;
            spec.monLocalCanvas = {
                worldBox.x - pMonitor->m_position.x,
                worldBox.y - pMonitor->m_position.y,
                worldBox.width,
                worldBox.height,
            };
            spec.monScale = pMonitor->m_scale;
            spec.glassX   = 0.0f;
            spec.glassY   = 0.0f;
            spec.glassW   = static_cast<float>(worldBox.width);
            spec.glassH   = static_cast<float>(worldBox.height);
            float r       = winRad;
            spec.radii[0] = spec.radii[1] = spec.radii[2] = spec.radii[3] = r;
            spec.shapeN         = 2.32f;
            spec.opacity        = winAlpha;
            spec.scale          = 1.0f;
            spec.isLight        = 0.0f;
            spec.tint[0]        = 0.0f;
            spec.tint[1]        = 0.0f;
            spec.tint[2]        = 0.0f;
            spec.shadowStrength = 0.0f;
            spec.specPower      = isActive ? 0.44f : 0.26f;
            spec.magFactor      = 0.0f;
            spec.rimEnabled     = 1.0f;

            if (rule == EBuiltinGlassRule::Lyra) {
                spec.tint[3]     = 0.38f;
                spec.blurSigma   = 7.2f;
                spec.bevelW      = 15.0f;
                spec.refractPx   = 13.0f;
                spec.adaptiveMax = 0.32f;
                spec.saturation  = 1.18f;
            } else {
                spec.tint[3]     = 0.50f;
                spec.blurSigma   = 6.8f;
                spec.bevelW      = 15.0f;
                spec.refractPx   = 13.0f;
                spec.adaptiveMax = 0.28f;
                spec.saturation  = 1.16f;
            }

            Render::IHyprRenderer::addPassElement(ctx, makeUnique<CLibGlassPassElement>(spec));
            return;
        }
    }

    PHLWINDOWREF window() const { return m_pWindow; }

  private:
    PHLWINDOWREF m_pWindow;
};

// -----------------------------------------------------------------------------
// Window Decoration (DECORATION_LAYER_OVER — Above Window / Below xdg_popups!)
// Renders 240 Hz optical Liquid Glass directly behind context menus, keychain
// popovers, and menu popups, blurring the live webpage + desktop underneath.
// -----------------------------------------------------------------------------
class CLibGlassPopupDeco;
static std::vector<CLibGlassPopupDeco*> g_popupDecos;

class CLibGlassPopupDeco : public IHyprWindowDecoration {
  public:
    explicit CLibGlassPopupDeco(PHLWINDOW pWindow)
        : IHyprWindowDecoration(pWindow), m_pWindow(pWindow) {
        g_popupDecos.push_back(this);
    }

    ~CLibGlassPopupDeco() override {
        g_popupDecos.erase(std::remove(g_popupDecos.begin(), g_popupDecos.end(), this), g_popupDecos.end());
    }

    SDecorationPositioningInfo getPositioningInfo() override {
        SDecorationPositioningInfo info;
        info.policy   = DECORATION_POSITION_ABSOLUTE;
        info.edges    = 0;
        info.priority = 0;
        info.reserved = false;
        return info;
    }

    void             onPositioningReply(const SDecorationPositioningReply&) override {}
    eDecorationType  getDecorationType() override { return DECORATION_CUSTOM; }
    eDecorationLayer getDecorationLayer() override { return DECORATION_LAYER_OVER; }
    uint64_t         getDecorationFlags() override { return DECORATION_NON_SOLID; }
    std::string      getDisplayName() override { return "LibGlassPopup"; }
    void             updateWindow(PHLWINDOW) override {}
    void             damageEntire() override {}

    void draw(Render::CRenderContext& ctx, PHLMONITOR pMonitor, float const& a, const Render::SWindowRenderPresentation&) override {
        if (g_unloading.load(std::memory_order_acquire))
            return;
        auto win = m_pWindow.lock();
        if (!win || !pMonitor || !win->mapped() || !g_pHyprRenderer
            || !win->popupHead() || win->popupMappedTreeSize() == 0) {
            return;
        }

        bool isLight = false;
        bool enabled = g_shm.hasPopupGlassPid(static_cast<int32_t>(win->backend().pid()), &isLight);
        if (!enabled && classifyBuiltinRule(win) == EBuiltinGlassRule::OrionLegacy) {
            enabled = true;
            isLight = false;
        }
        if (!enabled) {
            return;
        }

        Vector2D off      = windowRenderOffset(win);
        float    winAlpha = std::clamp(a, 0.0f, 1.0f);

        auto head = win->popupHead();
        head->breadthfirst(
            [&](SP<Desktop::View::CPopup> p, void*) {
                if (!p || p == head || p->inert() || !p->mapped())
                    return;

                CBox pbox{};
                if (auto lb = p->logicalBox(); lb && lb->width > 4.0 && lb->height > 4.0) {
                    pbox = *lb;
                } else {
                    Vector2D pos = p->coordsGlobal();
                    Vector2D sz  = p->size();
                    pbox         = {pos.x, pos.y, sz.x, sz.y};
                }

                // Skip tiny 1-line tooltips so only real menus/popovers receive Liquid Glass
                if (pbox.width < 48.0 || pbox.height < 34.0)
                    return;

                auto& fadeVar  = p->alpha().get(Desktop::View::POPUP_ALPHA_FADE);
                float pAlpha   = fadeVar ? std::clamp(fadeVar->value(), 0.0f, 1.0f) : 1.0f;
                float effAlpha = std::clamp(pAlpha * winAlpha, 0.0f, 1.0f);
                if (effAlpha <= 0.001f)
                    return;

                pbox.x += off.x;
                pbox.y += off.y;

                constexpr double pad = 26.0;
                const double     mx0 = pMonitor->m_position.x;
                const double     my0 = pMonitor->m_position.y;
                const double     mx1 = mx0 + pMonitor->m_size.x;
                const double     my1 = my0 + pMonitor->m_size.y;

                const double cx0 = std::max(mx0, pbox.x - pad);
                const double cy0 = std::max(my0, pbox.y - pad);
                const double cx1 = std::min(mx1, pbox.x + pbox.width + pad);
                const double cy1 = std::min(my1, pbox.y + pbox.height + pad);
                if (cx1 - cx0 <= 4.0 || cy1 - cy0 <= 4.0)
                    return;

                SGlassDrawSpec spec;
                spec.monLocalCanvas = {cx0 - mx0, cy0 - my0, cx1 - cx0, cy1 - cy0};
                spec.monScale       = pMonitor->m_scale;
                spec.glassX         = static_cast<float>(pbox.x - cx0);
                spec.glassY         = static_cast<float>(pbox.y - cy0);
                spec.glassW         = static_cast<float>(pbox.width);
                spec.glassH         = static_cast<float>(pbox.height);
                spec.radii[0] = spec.radii[1] = spec.radii[2] = spec.radii[3] = 14.0f;
                spec.shapeN         = 2.32f;
                spec.opacity        = effAlpha;
                spec.scale          = 0.985f + 0.015f * effAlpha;
                spec.isLight        = isLight ? 1.0f : 0.0f;
                spec.tint[0]        = isLight ? 0.96f : 0.0f;
                spec.tint[1]        = isLight ? 0.97f : 0.0f;
                spec.tint[2]        = isLight ? 0.99f : 0.0f;
                spec.tint[3]        = isLight ? 0.50f : 0.46f;
                spec.blurSigma      = 5.4f;
                spec.bevelW         = 12.0f;
                spec.refractPx      = 9.5f;
                spec.shadowStrength = 0.92f;
                spec.specPower      = isLight ? 0.52f : 0.44f;
                spec.adaptiveMax    = isLight ? 0.18f : 0.26f;
                spec.saturation     = 1.22f;
                spec.magFactor      = 0.005f;
                spec.rimEnabled     = 1.0f;

                Render::IHyprRenderer::addPassElement(ctx, makeUnique<CLibGlassPassElement>(spec));
            },
            nullptr);
    }

    PHLWINDOWREF window() const { return m_pWindow; }

  private:
    PHLWINDOWREF m_pWindow;
};

static bool hasPopupDecoForWindow(PHLWINDOW pWindow) {
    for (auto* d : g_popupDecos) {
        if (d->window().lock() == pWindow)
            return true;
    }
    return false;
}

static bool hasDecoForWindow(PHLWINDOW pWindow) {
    for (auto* d : g_decos) {
        if (d->window().lock() == pWindow)
            return true;
    }
    return false;
}

static void attachIfEligible(PHLWINDOW pWindow) {
    if (!pWindow)
        return;

    const auto rule = classifyBuiltinRule(pWindow);
    const int32_t pid = static_cast<int32_t>(pWindow->backend().pid());

    if (!hasDecoForWindow(pWindow)) {
        bool eligible = (rule != EBuiltinGlassRule::None) || g_shm.hasActivePid(pid);
        if (eligible) {
            HyprlandAPI::addWindowDecoration(g_pHandle, pWindow, makeShared<CLibGlassDeco>(pWindow));
        }
    }

    if (!hasPopupDecoForWindow(pWindow)) {
        bool popupEligible = (rule == EBuiltinGlassRule::OrionLegacy) || g_shm.hasPopupGlassPid(pid);
        if (popupEligible) {
            HyprlandAPI::addWindowDecoration(g_pHandle, pWindow, makeShared<CLibGlassPopupDeco>(pWindow));
        }
    }
}

// -----------------------------------------------------------------------------
// Layer-Surface Overlay Rules: `omarchy-osd` + Quickshell Widgets/Popups/Toasts
// -----------------------------------------------------------------------------
static bool isQuickshellGlassOverlay(const std::string& ns, float& outBaseAlpha, bool& outClipToInput) {
    outClipToInput = false;
    if (ns == "omarchy-keyboard-panel") {
        outBaseAlpha = 0.14f;
        return true;
    }
    if (ns == "omarchy-notifications") {
        outBaseAlpha   = 0.16f;
        outClipToInput = true;
        return true;
    }
    if (ns == "omarchy-menu" || ns == "omarchy-clipboard" || ns == "omarchy-emojis"
        || ns == "omarchy-dock-apps" || ns == "omarchy-reminders" || ns == "omarchy-network-qr"
        || ns == "omarchy-speed-test" || ns == "omarchy-disk-speedtest" || ns == "omarchy-network-speedtest") {
        outBaseAlpha = 0.16f;
        return true;
    }
    if (ns == "omarchy-polkit") {
        outBaseAlpha = 0.18f;
        return true;
    }
    return false;
}

static bool computeOverlayGlassCanvas(PHLLS ls, PHLMONITOR pMonitor, bool clipToInput, CBox& outWorldCanvas, CBox& outSurfBox) {
    outSurfBox = ls->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
    if (outSurfBox.width <= 4.0 || outSurfBox.height <= 4.0)
        return false;

    if (!clipToInput) {
        outWorldCanvas = outSurfBox;
        return true;
    }

    auto surfRes = ls->resource();
    if (!surfRes)
        return false;

    CRegion inputReg = surfRes->m_current.effectiveInputRegion();
    if (inputReg.empty())
        return false;

    CBox ext = inputReg.getExtents();
    if (ext.width <= 1.0 || ext.height <= 1.0)
        return false;

    constexpr double pad = 44.0;
    const double     mx0 = pMonitor->m_position.x;
    const double     my0 = pMonitor->m_position.y;
    const double     mx1 = mx0 + pMonitor->m_size.x;
    const double     my1 = my0 + pMonitor->m_size.y;

    const double cx0 = std::max(mx0, outSurfBox.x + ext.x - pad);
    const double cy0 = std::max(my0, outSurfBox.y + ext.y - pad);
    const double cx1 = std::min(mx1, outSurfBox.x + ext.x + ext.width + pad);
    const double cy1 = std::min(my1, outSurfBox.y + ext.y + ext.height + pad);
    if (cx1 - cx0 <= 4.0 || cy1 - cy0 <= 4.0)
        return false;

    outWorldCanvas = {cx0, cy0, cx1 - cx0, cy1 - cy0};
    return true;
}

static void queueShellWidgetGlassForMonitor(Render::CRenderContext& ctx, PHLMONITOR pMonitor) {
    if (!pMonitor || !g_pHyprRenderer)
        return;

    const double mx0 = pMonitor->m_position.x;
    const double my0 = pMonitor->m_position.y;
    const double mx1 = mx0 + pMonitor->m_size.x;
    const double my1 = my0 + pMonitor->m_size.y;

    // 1. Alpha-masked Quickshell Overlay Layer Surfaces (panels, toasts, menu, clipboard, emojis, polkit)
    for (size_t layerIdx : {size_t{2}, size_t{3}}) {
        for (const auto& lsRef : pMonitor->m_layerSurfaceLayers[layerIdx]) {
            auto ls = lsRef.lock();
            if (!ls || !ls->mapped())
                continue;

            float baseAlpha   = 0.14f;
            bool  clipToInput = false;
            if (!isQuickshellGlassOverlay(ls->m_namespace, baseAlpha, clipToInput))
                continue;

            auto surfRes = ls->resource();
            if (!surfRes || !surfRes->m_current.texture || surfRes->m_current.texture->m_texID == 0)
                continue;

            auto& fadeVar = ls->alpha().get(Desktop::View::LS_ALPHA_FADE);
            float alpha   = fadeVar ? std::clamp(fadeVar->value(), 0.0f, 1.0f) : 1.0f;
            if (alpha <= 0.001f)
                continue;

            CBox worldCanvas{};
            CBox surfBox{};
            if (!computeOverlayGlassCanvas(ls, pMonitor, clipToInput, worldCanvas, surfBox))
                continue;

            SMaskedGlassDrawSpec spec;
            spec.monLocalCanvas = {worldCanvas.x - mx0, worldCanvas.y - my0, worldCanvas.width, worldCanvas.height};
            spec.monLocalSurf   = {surfBox.x - mx0, surfBox.y - my0, surfBox.width, surfBox.height};
            spec.monScale       = pMonitor->m_scale;
            spec.opacity        = alpha;
            spec.baseAlpha      = baseAlpha;
            spec.blurSigma      = 5.8f;
            spec.refractPx      = 9.5f;
            spec.shadowStrength = 0.88f;
            spec.adaptiveMax    = 0.28f;
            spec.saturation     = 1.20f;
            spec.tint[0]        = 0.0f;
            spec.tint[1]        = 0.0f;
            spec.tint[2]        = 0.0f;
            spec.tint[3]        = 0.36f;
            spec.surfTex        = surfRes->m_current.texture;

            Render::IHyprRenderer::addPassElement(ctx, makeUnique<CLibGlassMaskedPassElement>(spec));
        }
    }

    // 2. Quickshell xdg_popups parented to `omarchy-bar` or `omarchy-keyboard-panel`
    //    (PopupCard = media/tray flyouts, dropdowns, bar & panel tooltips)
    for (size_t layerIdx : {size_t{2}, size_t{3}}) {
        for (const auto& lsRef : pMonitor->m_layerSurfaceLayers[layerIdx]) {
            auto ls = lsRef.lock();
            if (!ls || !ls->mapped() || !ls->popupHead() || ls->popupMappedTreeSize() == 0)
                continue;
            if (ls->m_namespace != "omarchy-bar" && ls->m_namespace != "omarchy-keyboard-panel")
                continue;

            auto head = ls->popupHead();
            head->breadthfirst(
                [&](SP<Desktop::View::CPopup> p, void*) {
                    if (!p || p == head || p->inert() || !p->mapped())
                        return;

                    auto surfRes = p->resource();
                    if (!surfRes || !surfRes->m_current.texture || surfRes->m_current.texture->m_texID == 0)
                        return;

                    CBox pbox{};
                    if (auto lb = p->logicalBox(); lb && lb->width > 4.0 && lb->height > 4.0) {
                        pbox = *lb;
                    } else {
                        Vector2D pos = p->coordsGlobal();
                        Vector2D sz  = p->size();
                        pbox         = {pos.x, pos.y, sz.x, sz.y};
                    }
                    if (pbox.width < 20.0 || pbox.height < 16.0)
                        return;

                    auto& fadeVar = p->alpha().get(Desktop::View::POPUP_ALPHA_FADE);
                    float alpha   = fadeVar ? std::clamp(fadeVar->value(), 0.0f, 1.0f) : 1.0f;
                    if (alpha <= 0.001f)
                        return;

                    const bool   compact = (pbox.height < 48.0);
                    const double pad     = compact ? 24.0 : 36.0;

                    const double cx0 = std::max(mx0, pbox.x - pad);
                    const double cy0 = std::max(my0, pbox.y - pad);
                    const double cx1 = std::min(mx1, pbox.x + pbox.width + pad);
                    const double cy1 = std::min(my1, pbox.y + pbox.height + pad);
                    if (cx1 - cx0 <= 4.0 || cy1 - cy0 <= 4.0)
                        return;

                    SMaskedGlassDrawSpec spec;
                    spec.monLocalCanvas = {cx0 - mx0, cy0 - my0, cx1 - cx0, cy1 - cy0};
                    spec.monLocalSurf   = {pbox.x - mx0, pbox.y - my0, pbox.width, pbox.height};
                    spec.monScale       = pMonitor->m_scale;
                    spec.opacity        = alpha;
                    spec.baseAlpha      = compact ? 0.16f : 0.14f;
                    spec.blurSigma      = compact ? 4.6f : 5.6f;
                    spec.refractPx      = compact ? 5.5f : 9.5f;
                    spec.shadowStrength = compact ? 0.68f : 0.88f;
                    spec.shadowSigma    = compact ? 6.5f : 10.5f;
                    spec.adaptiveMax    = 0.28f;
                    spec.saturation     = 1.20f;
                    spec.tint[0]        = 0.0f;
                    spec.tint[1]        = 0.0f;
                    spec.tint[2]        = 0.0f;
                    spec.tint[3]        = 0.36f;
                    spec.surfTex        = surfRes->m_current.texture;

                    Render::IHyprRenderer::addPassElement(ctx, makeUnique<CLibGlassMaskedPassElement>(spec));
                },
                nullptr);
        }
    }
}

static void queueOsdGlassForMonitor(Render::CRenderContext& ctx, PHLMONITOR pMonitor) {
    if (!pMonitor || !g_pHyprRenderer)
        return;

    for (size_t layerIdx : {size_t{3}, size_t{2}}) {
        for (const auto& lsRef : pMonitor->m_layerSurfaceLayers[layerIdx]) {
            auto ls = lsRef.lock();
            if (!ls || !ls->mapped() || ls->m_namespace != "omarchy-osd")
                continue;

            auto& fadeVar = ls->alpha().get(Desktop::View::LS_ALPHA_FADE);
            float alpha   = fadeVar ? std::clamp(fadeVar->value(), 0.0f, 1.0f) : 1.0f;
            if (alpha <= 0.001f)
                continue;

            CBox box = ls->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            if (box.width <= OSD_PAD_LEFT + OSD_PAD_RIGHT + 10.0
                || box.height <= OSD_PAD_TOP + OSD_PAD_BOTTOM + 10.0)
                continue;

            float pillW = static_cast<float>(box.width) - OSD_PAD_LEFT - OSD_PAD_RIGHT;
            float pillH = static_cast<float>(box.height) - OSD_PAD_TOP - OSD_PAD_BOTTOM;
            float rad   = pillH * 0.5f;

            SGlassDrawSpec spec;
            spec.monLocalCanvas = {
                box.x - pMonitor->m_position.x,
                box.y - pMonitor->m_position.y,
                box.width,
                box.height,
            };
            spec.monScale       = pMonitor->m_scale;
            spec.glassX         = OSD_PAD_LEFT;
            spec.glassY         = OSD_PAD_TOP;
            spec.glassW         = pillW;
            spec.glassH         = pillH;
            spec.radii[0]       = spec.radii[1] = spec.radii[2] = spec.radii[3] = rad;
            spec.shapeN         = 2.0f; // Exact stadium capsule
            spec.opacity        = alpha;
            spec.scale          = 0.94f + 0.06f * alpha;
            spec.isLight        = 0.0f;
            spec.tint[0]        = 0.0f;
            spec.tint[1]        = 0.0f;
            spec.tint[2]        = 0.0f;
            spec.tint[3]        = 0.30f;
            spec.blurSigma      = 3.8f;
            spec.bevelW         = 16.0f;
            spec.refractPx      = 12.5f;
            spec.shadowStrength = 1.0f;
            spec.specPower      = 0.40f;
            spec.adaptiveMax    = 0.26f;
            spec.saturation     = 1.20f;
            spec.magFactor      = 0.008f;
            spec.rimEnabled     = 1.0f;

            Render::IHyprRenderer::addPassElement(ctx, makeUnique<CLibGlassPassElement>(spec));
        }
    }
}

// -----------------------------------------------------------------------------
// Event Listeners, Dynamic SHM Attachment & Damage Expansion
// -----------------------------------------------------------------------------
static CHyprSignalListener g_winOpenListener;
static CHyprSignalListener g_winClassListener;
static CHyprSignalListener g_monitorRemovedListener;
static std::unordered_map<MONITORID, GlassDamage::History> g_damageHistory;
static CHyprSignalListener g_renderPreListener;
static CHyprSignalListener g_renderStageListener;

// Force GCC to emit the inline Hyprland ABI hash symbol in .dynsym for dlsym()
[[gnu::used]] static const char* (*const g_keepClientHashSym)() = &__hyprland_api_get_client_hash;

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    g_unloading.store(false, std::memory_order_release);
    g_pHandle = handle;
    g_shm.init();

    if (Desktop::windowState()) {
        for (const auto& w : Desktop::windowState()->windows()) {
            attachIfEligible(w);
        }
    }

    g_winOpenListener = Event::bus()->m_events.window.open.listen([](PHLWINDOW pWindow) {
        attachIfEligible(pWindow);
    });
    g_winClassListener = Event::bus()->m_events.window.class_.listen([](PHLWINDOW pWindow) {
        attachIfEligible(pWindow);
    });

    g_renderStageListener = Event::bus()->m_events.render.stage.listen([](Event::SRenderStageEvent ev) {
        if (g_unloading.load(std::memory_order_acquire))
            return;
        if (ev.stage != RENDER_POST_WINDOWS || !g_pHyprRenderer || !ev.monitor || !ev.context)
            return;
        auto& ctx = ev.context->get();
        queueShellWidgetGlassForMonitor(ctx, ev.monitor);
        queueOsdGlassForMonitor(ctx, ev.monitor);
    });

    g_monitorRemovedListener = Event::bus()->m_events.monitor.removed.listen([](PHLMONITOR monitor) {
        g_damageHistory.erase(monitor->m_id);
    });

    g_renderPreListener = Event::bus()->m_events.render.pre.listen([](PHLMONITOR pMonitor) {
        if (g_unloading.load(std::memory_order_acquire) || !pMonitor || !g_pHyprRenderer)
            return;

        // Age 1 selects current damage only. Take this before any glass
        // invalidations, and still check for SHM changes on an empty frame.
        const CRegion originalDamage = pMonitor->m_damage.getBufferDamage(1);
        auto& history = g_damageHistory[pMonitor->m_id];

        // Auto-attach to any mapped window whose PID dynamically activated a libglass SHM region
        if (Desktop::windowState()) {
            for (const auto& w : Desktop::windowState()->windows()) {
                if (!w || !w->mapped()) continue;
                const int32_t pid = static_cast<int32_t>(w->backend().pid());
                if (g_shm.hasActivePid(pid) || g_shm.hasPopupGlassPid(pid)) {
                    attachIfEligible(w);
                }
            }
        }

        // 1. Window glass, including workspace slides and focus/opacity changes.
        for (auto* d : g_decos) {
            auto win = d->window().lock();
            if (!win || !win->mapped() || win->isHidden() || win->m_monitor.lock() != pMonitor)
                continue;
            if (!static_cast<bool>(win->m_state & Desktop::View::WINDOW_STATE_PINNED)
                && win->m_workspace
                && win->m_workspace != pMonitor->m_activeWorkspace
                && !win->m_workspace->visible())
                continue;

            const CBox wbox = win->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
            const auto presentation = win->presentation().renderPresentation();
            if (wbox.width <= 4.0 || wbox.height <= 4.0 || !presentation.alphaVisible)
                continue;
            const auto off = windowRenderOffset(win);
            const float alpha = presentation.alpha * presentation.fadeAlpha * presentation.workspaceAlpha;
            const bool focused = Desktop::focusState() && Desktop::focusState()->isWindowActive(win);
            const float rounding = glassWindowRadius(win, pMonitor, wbox);

            std::vector<LibGlassRegion> regions;
            g_shm.collectNativeRegions(static_cast<int32_t>(win->backend().pid()),
                                       static_cast<float>(wbox.width),
                                       static_cast<float>(wbox.height),
                                       regions);
            if (!regions.empty()) {
                for (const auto& reg : regions) {
                    CBox box = {wbox.x + off.x + reg.x, wbox.y + off.y + reg.y, reg.w, reg.h};
                    if (reg.flags & LIBGLASS_FLAG_EDGE_EXPAND)
                        box.w = std::min(box.w + 2.0, std::max(0.0, wbox.width - reg.x));
                    const bool inheritsRadius = std::ranges::any_of(reg.radii, [](float r) { return r < 0.0f; });
                    history.add({box, GlassDamage::samplingMargin(reg), reg, alpha, inheritsRadius ? rounding : 0.0f,
                                 focused && (reg.flags & LIBGLASS_FLAG_FOCUS_RIM)});
                }
                continue;
            }

            const auto rule = classifyBuiltinRule(win);
            if (rule == EBuiltinGlassRule::OrionLegacy) {
                CBox sideWorld{};
                bool isDark = true;
                if (computeOrionLegacyWorldBox(win, sideWorld, isDark)) {
                    LibGlassRegion legacy{};
                    legacy.flags = isDark ? 0u : LIBGLASS_FLAG_LIGHT;
                    history.add({sideWorld, 22.0, legacy, alpha, rounding, focused});
                }
            } else if (rule == EBuiltinGlassRule::Foot || rule == EBuiltinGlassRule::Lyra) {
                CBox cur = {wbox.x + off.x, wbox.y + off.y, wbox.width, wbox.height};
                history.add({cur, 28.0, {}, alpha, rounding, focused});
            }
        }

        // 2. Active & recently closed popup Liquid Glass bounds
        for (auto* pd : g_popupDecos) {
            auto win = pd->window().lock();
            if (!win || !win->mapped())
                continue;
            if (win->m_monitor.lock() != pMonitor)
                continue;

            bool isLight = false;
            if (!g_shm.hasPopupGlassPid(static_cast<int32_t>(win->backend().pid()), &isLight)
                && classifyBuiltinRule(win) != EBuiltinGlassRule::OrionLegacy)
                continue;
            if (win->popupHead() && win->popupMappedTreeSize() > 0) {
                Vector2D off  = windowRenderOffset(win);
                auto     head = win->popupHead();
                head->breadthfirst(
                    [&](SP<Desktop::View::CPopup> p, void*) {
                        if (!p || p == head || p->inert() || !p->mapped())
                            return;
                        CBox pbox{};
                        if (auto lb = p->logicalBox(); lb && lb->width > 4.0 && lb->height > 4.0) {
                            pbox = *lb;
                        } else {
                            Vector2D pos = p->coordsGlobal();
                            Vector2D sz  = p->size();
                            pbox         = {pos.x, pos.y, sz.x, sz.y};
                        }
                        if (pbox.width < 48.0 || pbox.height < 34.0)
                            return;
                        pbox.x += off.x;
                        pbox.y += off.y;
                        auto& fade = p->alpha().get(Desktop::View::POPUP_ALPHA_FADE);
                        LibGlassRegion popup{};
                        popup.flags = isLight ? LIBGLASS_FLAG_LIGHT : 0u;
                        history.add({pbox, 28.0, popup, fade ? fade->value() : 1.0f});
                    },
                    nullptr);
            }
        }

        // 3. Visible `omarchy-osd` + Quickshell widget/popup/toast layer-surface glass on this monitor
        for (size_t layerIdx : {size_t{3}, size_t{2}}) {
            for (const auto& lsRef : pMonitor->m_layerSurfaceLayers[layerIdx]) {
                auto ls = lsRef.lock();
                if (!ls || !ls->mapped())
                    continue;
                auto& fade = ls->alpha().get(Desktop::View::LS_ALPHA_FADE);
                const float alpha = fade ? fade->value() : 1.0f;
                if (ls->m_namespace == "omarchy-osd") {
                    CBox lbox = ls->geometricBox(Desktop::View::IGeometric::GEOMETRIC_CURRENT);
                    history.add({lbox, 24.0, {}, alpha});
                    continue;
                }

                float baseAlpha   = 0.14f;
                bool  clipToInput = false;
                if (isQuickshellGlassOverlay(ls->m_namespace, baseAlpha, clipToInput)) {
                    CBox worldCanvas{};
                    CBox surfBox{};
                    if (computeOverlayGlassCanvas(ls, pMonitor, clipToInput, worldCanvas, surfBox)) {
                        history.add({worldCanvas, 28.0, {}, alpha});
                    }
                }

                if ((ls->m_namespace == "omarchy-bar" || ls->m_namespace == "omarchy-keyboard-panel")
                    && ls->popupHead() && ls->popupMappedTreeSize() > 0) {
                    auto head = ls->popupHead();
                    head->breadthfirst(
                        [&](SP<Desktop::View::CPopup> p, void*) {
                            if (!p || p == head || p->inert() || !p->mapped())
                                return;
                            CBox pbox{};
                            if (auto lb = p->logicalBox(); lb && lb->width > 4.0 && lb->height > 4.0) {
                                pbox = *lb;
                            } else {
                                Vector2D pos = p->coordsGlobal();
                                Vector2D sz  = p->size();
                                pbox         = {pos.x, pos.y, sz.x, sz.y};
                            }
                            if (pbox.width < 20.0 || pbox.height < 16.0)
                                return;
                            auto& popupFade = p->alpha().get(Desktop::View::POPUP_ALPHA_FADE);
                            history.add({pbox, 32.0, {}, popupFade ? popupFade->value() : 1.0f});
                        },
                        nullptr);
                }
            }
        }
        // Apply once, only to this monitor, without scheduling another frame.
        const auto extra = history.finish(originalDamage, pMonitor->m_position, pMonitor->m_scale);
        if (!extra.empty())
            pMonitor->m_damage.damage(extra);
    });

    return {
        "libglass",
        "Unified real-time 240 Hz Liquid Glass compositor engine (SHM protocol, foot, lyra, omarchy-osd, Orion)",
        "dj",
        "0.1.0",
    };
}

APICALL EXPORT void PLUGIN_EXIT() {
    g_unloading.store(true, std::memory_order_release);
    g_winOpenListener.reset();
    g_winClassListener.reset();
    g_renderPreListener.reset();
    g_monitorRemovedListener.reset();
    g_renderStageListener.reset();

    auto decosCopy = g_decos;
    for (auto* d : decosCopy) {
        HyprlandAPI::removeWindowDecoration(g_pHandle, d);
    }
    g_decos.clear();

    auto popupDecosCopy = g_popupDecos;
    for (auto* d : popupDecosCopy) {
        HyprlandAPI::removeWindowDecoration(g_pHandle, d);
    }
    g_popupDecos.clear();

    // Purge any retained pass elements from CRenderPass BEFORE dlclose() unmaps our vtable
    if (g_pHyprRenderer) {
        auto& ctx = g_pHyprRenderer->context();
        ctx.m_pass.removeAllOfType("CLibGlassPassElement");
        ctx.m_pass.removeAllOfType("CLibGlassMaskedPassElement");
        auto& curPass = Render::IHyprRenderer::currentPass(ctx);
        if (&curPass != &ctx.m_pass) {
            curPass.removeAllOfType("CLibGlassPassElement");
            curPass.removeAllOfType("CLibGlassMaskedPassElement");
        }
    }
    g_damageHistory.clear();

    if (Render::GL::g_pHyprOpenGL) {
        Render::GL::g_pHyprOpenGL->makeEGLCurrent();
        g_gl.destroy();
    }

    g_shm.shutdown();
}
