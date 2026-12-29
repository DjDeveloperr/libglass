/*
 * glass_shaders.h — Unified OpenGL 3.30 Core & OpenGL ES 3.00 shaders for the
 * KDE Plasma 6 / KWin `libglass` Liquid Glass compositor effect.
 *
 * Ports the exact optical model from `libglass_hypr.cpp`:
 *   1. Uniform separable Gaussian optical frost (zero inner blur-cutoff seam)
 *   2. Apple Core Animation continuous-corner SDF (`CONTINUOUS_K = 1.52866483`)
 *      with per-corner radii [TL, TR, BR, BL] & semicircular capsule mode
 *   3. C^2 curved-lip Snell refraction + RGB chromatic dispersion
 *   4. Pure smoked crystal absorption + adaptive bright-backdrop legibility guard
 *   5. 360-degree focus-aware Fresnel hairline rim + optional drop shadow
 *   6. Continuous-corner window clipper & specular rim pass for macOS window corners
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <QByteArray>

namespace LibGlassKde {

inline QByteArray shaderHeader(bool isGles) {
    if (isGles) {
        return QByteArrayLiteral("#version 300 es\nprecision highp float;\n");
    }
    return QByteArrayLiteral("#version 330 core\n");
}

// Vertex shader driven by KWin's standard GLVertex2D (attribute 0 = position, 1 = texcoord)
inline QByteArray quadVertShader(bool isGles) {
    return shaderHeader(isGles) + QByteArrayLiteral(R"(
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;

uniform mat4 u_mvp;
out vec2 v_uv;

void main() {
    gl_Position = u_mvp * vec4(a_pos, 0.0, 1.0);
    v_uv = a_uv;
}
)");
}

// Fullscreen triangle vertex shader for FBO blur passes (no VBO needed; works on GL 3.3 + GLES 3.0)
inline QByteArray fullscreenVertShader(bool isGles) {
    return shaderHeader(isGles) + QByteArrayLiteral(R"(
out vec2 v_uv;

void main() {
    float x = float((gl_VertexID << 1) & 2);
    float y = float(gl_VertexID & 2);
    gl_Position = vec4(x * 2.0 - 1.0, y * 2.0 - 1.0, 0.0, 1.0);
    v_uv = vec2(x, y);
}
)");
}

// Separable Gaussian optical blur pass (horizontal or vertical)
inline QByteArray blurFragShader(bool isGles) {
    return shaderHeader(isGles) + QByteArrayLiteral(R"(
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
)");
}

// Unified Liquid Glass optical fragment shader (matches libglass_hypr.cpp bit-for-bit)
inline QByteArray glassFragShader(bool isGles) {
    return shaderHeader(isGles) + QByteArrayLiteral(R"(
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
uniform float u_flip_y;        // 1.0 if backdrop texture Y=0 is bottom (OpenGL FBO), 0.0 if top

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
    // Exact Apple Core Animation continuous corner SDF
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

vec2 to_tex_uv(vec2 logical_uv) {
    vec2 c = clamp(logical_uv, vec2(0.002), vec2(0.998));
    if (u_flip_y > 0.5) {
        c.y = 1.0 - c.y;
    }
    return c * u_buf_scale;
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

    // 1. Optional floating ambient + tight contact shadow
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
    vec2 uv_r = to_tex_uv(v_uv + shift_r * inv_size);
    vec2 uv_g = to_tex_uv(v_uv + shift_g * inv_size);
    vec2 uv_b = to_tex_uv(v_uv + shift_b * inv_size);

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

    // 4. Crisp 360-Degree Liquid Glass Hairline Rim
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
)");
}

// Continuous-corner macOS window clipper & hairline rim shader:
// Clips any redirected window (SSD or CSD) to exact Apple Core Animation continuous
// corners (`CONTINUOUS_K = 1.52866483`) and overlays a subtle focus-aware hairline rim.
inline QByteArray cornerClipFragShader(bool isGles) {
    return shaderHeader(isGles) + QByteArrayLiteral(R"(
in vec2 v_uv;
out vec4 fragColor;

uniform sampler2D u_win_tex;
uniform vec2 u_win_size;     // logical window size (w, h)
uniform vec2 u_uv_scale;     // (devW / allocW, devH / allocH)
uniform vec4 u_radii;        // per-corner radii [tl, tr, br, bl] (logical px)
uniform float u_dpi_scale;   // HiDPI scale
uniform float u_opacity;     // window opacity [0..1]
uniform float u_rim_alpha;   // subtle focus-aware hairline outline alpha
uniform float u_is_light;    // 0.0 dark rim highlight, 1.0 light-mode crisp border
uniform float u_flip_y;      // 1.0 to flip Y when sampling offscreen FBO

float sd_continuous_4(vec2 p, vec2 half_size, vec4 radii_in) {
    float r_top = (p.x < 0.0) ? radii_in.x : radii_in.y;
    float r_bot = (p.x < 0.0) ? radii_in.w : radii_in.z;
    float r = clamp((p.y < 0.0) ? r_top : r_bot, 0.0, min(half_size.x, half_size.y));

    if (r <= 0.5) {
        vec2 q = abs(p) - half_size;
        return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0);
    }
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

void main() {
    vec2 px        = v_uv * u_win_size;
    vec2 half_size = u_win_size * 0.5;
    vec2 rel       = px - half_size;

    float d  = sd_continuous_4(rel, half_size, u_radii);
    float aa = max(0.75 / max(u_dpi_scale, 1.0), 0.35);
    float cov = 1.0 - smoothstep(-aa, aa, d);
    if (cov <= 0.001) {
        discard;
    }

    vec2 suv = (u_flip_y > 0.5 ? vec2(v_uv.x, 1.0 - v_uv.y) : v_uv) * u_uv_scale;
    vec4 tex = texture(u_win_tex, suv);

    // Subtle macOS 1px inner hairline border around the continuous window contour
    if (u_rim_alpha > 0.001 && tex.a > 0.05) {
        float edge_dist = max(-d, 0.0);
        float rim = smoothstep(1.35, 0.0, edge_dist);
        // Slightly stronger along top edge like macOS window specular catchlight
        float top_boost = mix(1.0, 1.45, smoothstep(0.1, -0.8, rel.y / max(half_size.y, 1.0)));
        vec3 rim_rgb = u_is_light > 0.5 ? vec3(0.0) : vec3(1.0);
        float a = clamp(rim * u_rim_alpha * top_boost, 0.0, 0.35);
        // Premultiplied alpha blend of rim over window surface
        tex.rgb = mix(tex.rgb, rim_rgb * tex.a, a);
    }

    fragColor = tex * (cov * u_opacity);
}
)");
}

} // namespace LibGlassKde
