// SPDX-License-Identifier: MIT
#include "libglass_effect.h"
#include "glass_shaders.h"

#include <KConfigGroup>
#include <KSharedConfig>
#include <core/rendertarget.h>
#include <core/renderviewport.h>
#include <opengl/glframebuffer.h>
#include <opengl/glshader.h>
#include <opengl/glshadermanager.h>
#include <opengl/gltexture.h>
#include <scene/backgroundeffectitem.h>
#include <scene/scene.h>
#include <scene/windowitem.h>

namespace LibGlassKde {
namespace {

// No streaming VBO, no changes to KWin's VAO or framebuffer stack.
// Guard allocation and blits as well as draws, including early returns.
class GLState {
    GLint viewport[4], scissor[4], read, draw, program, vao, buffer, unit, texture, sampler;
    GLint srcRGB, dstRGB, srcAlpha, dstAlpha, eqRGB, eqAlpha;
    GLboolean colors[4], depth;
    bool clippedByScissor;
    static constexpr GLenum caps[] = {GL_BLEND, GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_CULL_FACE, GL_STENCIL_TEST};
    GLboolean enabled[std::size(caps)];
public:
    GLState() {
        glGetIntegerv(GL_VIEWPORT, viewport);
        clippedByScissor = glIsEnabled(GL_SCISSOR_TEST);
        glGetIntegerv(GL_SCISSOR_BOX, scissor);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
        glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
        glBindSampler(0, 0);
        glGetIntegerv(GL_BLEND_SRC_RGB, &srcRGB);
        glGetIntegerv(GL_BLEND_DST_RGB, &dstRGB);
        glGetIntegerv(GL_BLEND_SRC_ALPHA, &srcAlpha);
        glGetIntegerv(GL_BLEND_DST_ALPHA, &dstAlpha);
        glGetIntegerv(GL_BLEND_EQUATION_RGB, &eqRGB);
        glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &eqAlpha);
        glGetBooleanv(GL_COLOR_WRITEMASK, colors);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depth);
        for (size_t i = 0; i < std::size(caps); ++i) {
            enabled[i] = glIsEnabled(caps[i]);
            glDisable(caps[i]);
        }
        glDepthMask(GL_FALSE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    KWin::Rect clipped(const KWin::Rect &rect) const {
        return clippedByScissor ? rect.intersected(KWin::Rect(scissor[0], scissor[1], scissor[2], scissor[3])) : rect;
    }
    ~GLState() {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
        glUseProgram(program);
        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texture);
        glBindSampler(0, sampler);
        glActiveTexture(unit);
        glBlendEquationSeparate(eqRGB, eqAlpha);
        glBlendFuncSeparate(srcRGB, dstRGB, srcAlpha, dstAlpha);
        glColorMask(colors[0], colors[1], colors[2], colors[3]);
        glDepthMask(depth);
        for (size_t i = 0; i < std::size(caps); ++i) {
            if (enabled[i]) glEnable(caps[i]); else glDisable(caps[i]);
        }
    }
};

bool eligible(KWin::EffectWindow *w) {
    return w && !w->isDeleted() && w->isManaged() && w->pid() > 0 && w->isVisible()
        && (w->isNormalWindow() || w->isDialog()) && !w->isFullScreen()
        && !w->isSpecialWindow() && !w->isPopupWindow() && !w->isAppletPopup()
        && !w->isLockScreen() && !w->isInputMethod() && !w->isDock() && !w->isDesktop()
        && !w->isTooltip() && !w->isNotification() && !w->isOnScreenDisplay();
}

bool matches(KWin::EffectWindow *w, const LibGlassRegion &r) {
    const auto client = w->clientGeometry();
    return GlassShmHost::matches(r, w->pid(), client.width(), client.height());
}

KWin::RectF bounds(KWin::EffectWindow *w, const LibGlassRegion &r) {
    const auto c = w->clientGeometry();
    const double pad = std::max<double>(r.canvas_pad, std::ceil(3 * r.blur_sigma + r.refract_px + 2));
    return KWin::RectF(c.x() + r.x, c.y() + r.y, r.w, r.h).adjusted(-pad, -pad, pad, pad);
}

} // namespace

bool LibGlassEffect::ScratchBuffer::ensure(QSize size) {
    // Grow only, so alternating sidebar and HUD sizes don't reallocate
    // all three textures on every pass. Sample only the initialized area.
    if (fbo) {
        size = size.expandedTo(tex->size());
        if (tex->size() == size) return true;
    }
    fbo.reset();
    tex = KWin::GLTexture::allocate(GL_RGBA8, size);
    if (!tex) return false;
    tex->setFilter(GL_LINEAR);
    tex->setWrapMode(GL_CLAMP_TO_EDGE);
    fbo = std::make_unique<KWin::GLFramebuffer>(tex.get());
    if (!fbo->valid()) fbo.reset();
    return bool(fbo);
}

bool LibGlassEffect::supported() {
    return KWin::effects && KWin::effects->isOpenGLCompositing();
}

bool LibGlassEffect::initGL() {
    const bool es = !epoxy_is_desktop_gl();
    if (epoxy_gl_version() < (es ? 30 : 33)) return false;
    GLState guard;
    auto *manager = KWin::ShaderManager::instance();
    if (!manager) return false;
    const auto vert = fullscreenVertShader(es);
    m_blurShader = manager->loadShaderFromCode(vert, blurFragShader(es));
    m_glassShader = manager->loadShaderFromCode(vert, glassFragShader(es));
    if (!m_blurShader || !m_glassShader) return false;
    for (auto name : {"u_tex", "u_uv_origin", "u_uv_size", "u_uv_min", "u_uv_max",
                      "u_dir_texel", "u_sigma", "u_radius"}) {
        if (m_blurShader->uniformLocation(name) < 0) return false;
    }
    for (auto name : {"u_blur_tex", "u_buf_scale", "u_canvas_size", "u_clip_rect", "u_glass_pos", "u_glass_size",
                      "u_radii", "u_shape_n", "u_opacity", "u_scale", "u_dpi_scale", "u_is_light",
                      "u_tint", "u_optics", "u_optics2", "u_flip_y"}) {
        if (m_glassShader->uniformLocation(name) < 0) return false;
    }
    glGenVertexArrays(1, &m_vao);
    return m_vao && m_capture.ensure({2, 2}) && m_temp.ensure({2, 2}) && m_blurred.ensure({2, 2});
}

LibGlassEffect::LibGlassEffect() {
    reconfigure(ReconfigureAll);
    if (!initGL()) {
        qWarning("libglass: GL setup failed, keeping native window rendering");
        return;
    }
    m_host.init();
    connect(KWin::effects, &KWin::EffectsHandler::windowDeleted, this,
            [this](KWin::EffectWindow *w) { m_windows.erase(w); });
    connect(&m_timer, &QTimer::timeout, this, &LibGlassEffect::refresh);
    refresh();
}

LibGlassEffect::~LibGlassEffect() {
    if (m_vao) glDeleteVertexArrays(1, &m_vao);
    for (const auto &[w, backdrop] : m_windows) w->addRepaintFull();
}

bool LibGlassEffect::isActive() const {
    return !m_windows.empty() && !KWin::effects->isScreenLocked()
        && !KWin::effects->hasActiveFullScreenEffect();
}

void LibGlassEffect::reconfigure(ReconfigureFlags) {
    KConfigGroup grp(KSharedConfig::openConfig(QStringLiteral("kwinrc")), QStringLiteral("Effect-libglass"));
    m_cornerRadius = std::clamp(grp.readEntry("CornerRadius", 12), 0, 24);
}

void LibGlassEffect::refresh() {
    const auto regions = m_host.readRegions();
    const int interval = m_windows.empty() && regions.empty() ? 80 : 16;
    if (!m_timer.isActive() || m_timer.interval() != interval) m_timer.start(interval);
    std::map<KWin::EffectWindow *, std::vector<LibGlassRegion>> next;
    if (!regions.empty()) {
        const auto windows = KWin::effects->stackingOrder();
        for (const auto &r : regions) {
            // v1 surface_id identifies a slot, not a Wayland surface. Skip
            // ambiguous matches rather than applying one PID's HUD twice.
            KWin::EffectWindow *owner = nullptr;
            for (auto *w : windows) {
                if (w->pid() != r.pid || !eligible(w) || !matches(w, r)) continue;
                if (owner) {
                    owner = nullptr;
                    break;
                }
                owner = w;
            }
            if (owner) {
                auto copy = r;
                copy.seq = 0; // Publishing identical optics should not schedule another frame.
                next[owner].push_back(copy);
            }
        }
    }
    std::erase_if(m_windows, [&](const auto &entry) {
        if (next.contains(entry.first)) return false;
        entry.first->addRepaintFull();
        return true;
    });
    for (auto &[w, current] : next) {
        auto &backdrop = m_windows[w];
        if (!backdrop.item) {
            backdrop.item = std::make_unique<KWin::BackgroundEffectItem>(w->windowItem());
        }
        const auto client = w->clientGeometry();
        const auto local = client.translated(-w->frameGeometry().x(), -w->frameGeometry().y());
        if (backdrop.bounds == local && current.size() == backdrop.regions.size()
            && !std::memcmp(current.data(), backdrop.regions.data(), current.size() * sizeof(LibGlassRegion))) continue;
        backdrop.regions = std::move(current);
        backdrop.bounds = local;
        KWin::RectF area;
        float expansion = 0;
        for (const auto &r : backdrop.regions) {
            area = area.united(KWin::RectF(local.x() + r.x, local.y() + r.y, r.w, r.h)
                                   .adjusted(-r.canvas_pad, -r.canvas_pad, r.canvas_pad, r.canvas_pad));
            expansion = std::max(expansion, std::ceil(3 * r.blur_sigma + r.refract_px + 2));
        }
        backdrop.item->setEffectBoundingRect(area.intersected(local));
        backdrop.item->setPixelsToExpandRepaintsBelowOpaqueRegions(uint32_t(expansion));
        w->addRepaintFull();
    }
}

void LibGlassEffect::prePaintScreen(KWin::ScreenPrePaintData &data) {
    // Bound GPU work even if a client fills all 64 slots with overlapping canvases.
    m_remainingPixels = 4096 * 4096;
    KWin::effects->prePaintScreen(data);
    if (!data.view || data.paint.isEmpty()) return;
    for (const auto &[w, backdrop] : m_windows) {
        if (!eligible(w)) continue;
        for (const auto &r : backdrop.regions) {
            const auto rect = data.view->mapToDeviceCoordinatesAligned(bounds(w, r))
                                  .intersected(data.view->deviceRect());
            if (data.paint.intersects(rect)) data.paint |= rect;
        }
    }
}

void LibGlassEffect::prePaintWindow(KWin::RenderView *view, KWin::EffectWindow *w,
                                     KWin::WindowPrePaintData &data) {
    if (m_windows.contains(w) && eligible(w)) data.setTranslucent();
    KWin::effects->prePaintWindow(view, w, data);
}

bool LibGlassEffect::drawWindow(const KWin::RenderTarget &target, const KWin::RenderViewport &viewport,
                                KWin::EffectWindow *w, int mask, const KWin::Region &damage,
                                KWin::WindowPaintData &data) {
    const auto it = m_windows.find(w);
    if (it != m_windows.end() && eligible(w) && target.framebuffer() && isActive()
        && !(mask & (PAINT_WINDOW_TRANSFORMED | PAINT_SCREEN_TRANSFORMED))
        && data.toMatrix(viewport.scale()).isIdentity() && data.opacity() > 0 && w->opacity() > 0) {
        for (const auto &r : it->second.regions) {
            if (matches(w, r)) render(target, viewport, damage, w, r, data.opacity() * w->opacity());
        }
    }
    return KWin::effects->drawWindow(target, viewport, w, mask, damage, data);
}

void LibGlassEffect::render(const KWin::RenderTarget &target, const KWin::RenderViewport &viewport,
                            const KWin::Region &damage, KWin::EffectWindow *w, LibGlassRegion r,
                            float opacity) {
    const double scale = viewport.scale();
    const auto tf = target.colorDescription()->transferFunction().type;
    if (!(scale > 0) || (tf != KWin::TransferFunction::sRGB && tf != KWin::TransferFunction::gamma22)) return;
    const auto client = w->clientGeometry();
    const auto capture = viewport.mapToDeviceCoordinatesAligned(bounds(w, r)).intersected(viewport.deviceRect());
    const auto clip = damage & capture & viewport.mapToDeviceCoordinatesAligned(client);
    if (clip.isEmpty() || capture.width() < 2 || capture.height() < 2
        || capture.width() > 4096 || capture.height() > 4096) return;
    const int pixels = capture.width() * capture.height();
    if (pixels > m_remainingPixels) return;
    m_remainingPixels -= pixels;
    const auto kind = viewport.transform().kind();
    if (kind != KWin::OutputTransform::Normal && kind != KWin::OutputTransform::FlipY) return;

    // Device regions already include the output origin, scale and render offset.
    // Convert once to bottom-left GL coordinates for blit, viewport and scissor.
    const bool flip = kind == KWin::OutputTransform::Normal;
    const auto toGL = [&](const KWin::Rect &rect) {
        return KWin::Rect(rect.x(), flip ? target.size().height() - rect.bottom() : rect.y(),
                          rect.width(), rect.height());
    };
    const auto src = toGL(capture);
    if (!KWin::Rect(QPoint(), target.size()).contains(src)) return;
    const auto canvas = viewport.mapFromDeviceCoordinates(KWin::RectF(capture));
    const QSize half((src.width() + 1) / 2, (src.height() + 1) / 2);
    GLState guard;
    if (!m_capture.ensure(src.size()) || !m_temp.ensure(half) || !m_blurred.ensure(half)) return;
    glBindVertexArray(m_vao);
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer()->handle());
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_capture.fbo->handle());
    glBlitFramebuffer(src.x(), src.y(), src.right(), src.bottom(), 0, 0, src.width(), src.height(),
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);

    // Never put a previous window's texture on screen after a failed copy.
    if (glGetError() != GL_NO_ERROR) return;
    auto uvSize = [](QSize used, const ScratchBuffer &buffer) {
        return QVector2D(float(used.width()) / buffer.tex->size().width(),
                         float(used.height()) / buffer.tex->size().height());
    };
    const float sigma = std::clamp(float(r.blur_sigma * scale * 0.5), 0.75f, 24.f);
    {
        KWin::ShaderBinder binder(m_blurShader.get());
        glViewport(0, 0, half.width(), half.height());
        m_blurShader->setUniform("u_tex", 0);
        m_blurShader->setUniform("u_uv_origin", QVector2D(0, 0));
        m_blurShader->setUniform("u_sigma", sigma);
        m_blurShader->setUniform("u_radius", std::min(32.f, std::ceil(sigma * 2.5f)));
        auto pass = [&](ScratchBuffer &in, ScratchBuffer &out, QSize used, QVector2D step) {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, out.fbo->handle());
            in.tex->bind();
            const QVector2D edge(.5f / in.tex->size().width(), .5f / in.tex->size().height());
            const auto extent = uvSize(used, in);
            m_blurShader->setUniform("u_uv_size", extent);
            m_blurShader->setUniform("u_uv_min", edge);
            m_blurShader->setUniform("u_uv_max", extent - edge);
            m_blurShader->setUniform("u_dir_texel", step);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        };
        pass(m_capture, m_temp, src.size(), {2.f / m_capture.tex->size().width(), 0});
        pass(m_temp, m_blurred, half, {0, 1.f / m_temp.tex->size().height()});
    }

    if (glGetError() != GL_NO_ERROR) return;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.framebuffer()->handle());
    glViewport(src.x(), src.y(), src.width(), src.height());
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_SCISSOR_TEST);
    KWin::ShaderBinder binder(m_glassShader.get());
    m_blurred.tex->bind();
    const float winRadius = w->isFullScreen() ? 0.f : float(m_cornerRadius);
    for (auto &radius : r.radii) if (radius < 0) radius = winRadius;
    if ((r.flags & LIBGLASS_FLAG_FOCUS_RIM) && w != KWin::effects->activeWindow()) r.spec_power *= .35f;
    auto &s = *m_glassShader;
    const auto visibleClient = canvas.intersected(client);
    s.setUniform("u_blur_tex", 0);
    s.setUniform("u_buf_scale", uvSize(half, m_blurred));
    s.setUniform("u_canvas_size", QVector2D(canvas.width(), canvas.height()));
    s.setUniform("u_clip_rect", QVector4D(visibleClient.x() - canvas.x(), visibleClient.y() - canvas.y(),
                                          visibleClient.right() - canvas.x(), visibleClient.bottom() - canvas.y()));
    s.setUniform("u_glass_pos", QVector2D(client.x() + r.x - canvas.x(), client.y() + r.y - canvas.y()));
    s.setUniform("u_glass_size", QVector2D(r.w + ((r.flags & LIBGLASS_FLAG_EDGE_EXPAND) ? 2 : 0), r.h));
    s.setUniform("u_radii", QVector4D(r.radii[0], r.radii[1], r.radii[2], r.radii[3]));
    s.setUniform("u_shape_n", r.shape_n);
    s.setUniform("u_opacity", r.opacity * opacity);
    s.setUniform("u_scale", r.scale);
    s.setUniform("u_dpi_scale", float(scale));
    s.setUniform("u_is_light", (r.flags & LIBGLASS_FLAG_LIGHT) ? 1.f : 0.f);
    s.setUniform("u_tint", QVector4D(r.tint[0], r.tint[1], r.tint[2], r.tint[3]));
    s.setUniform("u_optics", QVector4D(r.bevel_w, r.refract_px,
        (r.flags & LIBGLASS_FLAG_SHADOW) ? r.shadow_strength : 0.f, r.spec_power));
    s.setUniform("u_optics2", QVector4D(r.adaptive_max, r.saturation,
        (r.flags & LIBGLASS_FLAG_MAGNIFY) ? .018f : 0.f, (r.flags & LIBGLASS_FLAG_NO_RIM) ? 0.f : 1.f));
    s.setUniform("u_flip_y", flip ? 1.f : 0.f);
    for (const auto &rect : clip.rects()) {
        const auto box = guard.clipped(toGL(rect));
        if (box.isEmpty()) continue;
        glScissor(box.x(), box.y(), box.width(), box.height());
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
}
} // namespace LibGlassKde

KWIN_EFFECT_FACTORY_SUPPORTED_ENABLED(LibGlassKde::LibGlassEffect, "metadata.json",
    return LibGlassKde::LibGlassEffect::supported();, return false;)
#include "libglass_effect.moc"
