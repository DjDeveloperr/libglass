/*
 * libglass_effect.cpp — KWin 6 real-time Liquid Glass compositor engine.
 *
 * Brings the full `libglass` optical stack to KDE Plasma 6:
 *   1. POSIX SHM `/dev/shm/libglass-<euid>` + legacy `/dev/shm/orion-glass-<euid>`
 *      host so every libglass / cupertino-kit / Rune / Cirrus / Spotlight /
 *      ActivityMonitor / Passwords / Lyra app renders native GPU Liquid Glass.
 *   2. Replaces Plasma Taskbar / Panel (`w->isDock()`) backgrounds with live
 *      Liquid Glass material (continuous corners, Snell refraction, hairline rim).
 *   3. Upgrades Wayland `org_kde_kwin_blur` / `KWindowEffects::enableBlurBehind`
 *      and translucent `org.kde.libglass` titlebars into true Liquid Glass.
 *   4. Clips all eligible KDE windows (SSD & CSD) with Apple Core Animation
 *      continuous corners (`CONTINUOUS_K = 1.52866483`) + focus-aware hairline rim.
 *
 * SPDX-License-Identifier: MIT
 */

#include "libglass_effect.h"
#include "glass_shaders.h"

#include <core/rect.h>
#include <core/region.h>
#include <core/rendertarget.h>
#include <core/renderviewport.h>
#include <opengl/glframebuffer.h>
#include <opengl/glplatform.h>
#include <opengl/glshader.h>
#include <opengl/glshadermanager.h>
#include <opengl/gltexture.h>
#include <opengl/glutils.h>
#include <opengl/glvertexbuffer.h>
#include <wayland/surface.h>
#include <window.h>

#include <KConfigGroup>
#include <KSharedConfig>

#include <QColor>
#include <QVector2D>
#include <QVector4D>
#include <algorithm>
#include <array>
#include <cmath>

namespace LibGlassKde {

namespace {

// Cap scratch textures to prevent pathological allocations on huge virtual windows
constexpr int MAX_SCRATCH_DIM = 4096;

QSize exactTextureSize(const QSize &needed) {
    int w = std::clamp(needed.width(), 1, MAX_SCRATCH_DIM);
    int h = std::clamp(needed.height(), 1, MAX_SCRATCH_DIM);
    return QSize(w, h);
}

bool matchesAnyToken(const QString &haystackLower, const QStringList &tokens) {
    for (const QString &tok : tokens) {
        const QString t = tok.trimmed().toLower();
        if (!t.isEmpty() && haystackLower.contains(t)) {
            return true;
        }
    }
    return false;
}

} // namespace

// -----------------------------------------------------------------------------
// ScratchBuffer
// -----------------------------------------------------------------------------

bool LibGlassEffect::ScratchBuffer::ensure(const QSize &needed) {
    if (needed.width() <= 0 || needed.height() <= 0) {
        return false;
    }
    const QSize target = exactTextureSize(needed);
    if (tex && fbo && size == target) {
        return true;
    }
    reset();
    tex = KWin::GLTexture::allocate(GL_RGBA8, target);
    if (!tex) {
        return false;
    }
    tex->setFilter(GL_LINEAR);
    tex->setWrapMode(GL_CLAMP_TO_EDGE);
    fbo = std::make_unique<KWin::GLFramebuffer>(tex.get());
    if (!fbo || !fbo->valid()) {
        reset();
        return false;
    }
    size = target;
    return true;
}

void LibGlassEffect::ScratchBuffer::reset() {
    fbo.reset();
    tex.reset();
    size = QSize();
}

// -----------------------------------------------------------------------------
// LibGlassEffect Lifecycle
// -----------------------------------------------------------------------------

LibGlassEffect::LibGlassEffect() {
    m_shm.init();
    reconfigure(ReconfigureAll);

    if (KWin::effects) {
        // KWin already damages new windows. Only the old and new focus
        // rims need repainting when activation changes.
        m_lastActiveWindow = KWin::effects->activeWindow();
        connect(KWin::effects, &KWin::EffectsHandler::windowActivated, this,
                [this](KWin::EffectWindow *window) {
                    if (m_lastActiveWindow == window) return;
                    if (m_lastActiveWindow) m_lastActiveWindow->addRepaintFull();
                    if (window) window->addRepaintFull();
                    m_lastActiveWindow = window;
                });
    }
}

LibGlassEffect::~LibGlassEffect() {
    destroyGL();
    m_shm.shutdown();
}

bool LibGlassEffect::supported() {
    return KWin::effects && KWin::effects->isOpenGLCompositing();
}

bool LibGlassEffect::provides(Feature feature) {
    return feature == Blur;
}

void LibGlassEffect::reconfigure(ReconfigureFlags) {
    KSharedConfig::Ptr cfg = KSharedConfig::openConfig(QStringLiteral("kwinrc"));
    KConfigGroup grp(cfg, QStringLiteral("Effect-libglass"));

    m_roundWindows       = grp.readEntry("RoundWindows", true);
    m_windowCornerRadius = std::clamp(static_cast<float>(grp.readEntry("CornerRadius", 14.0)), 0.0f, 32.0f);
    m_glassPanels        = grp.readEntry("GlassPanels", true);
    m_panelCornerRadius  = std::clamp(static_cast<float>(grp.readEntry("PanelCornerRadius", 14.0)), 0.0f, 32.0f);
    m_blurStrength       = std::clamp(static_cast<float>(grp.readEntry("BlurStrength", 1.0)), 0.25f, 2.5f);
    m_focusHairlineRim   = grp.readEntry("FocusHairlineRim", true);
    m_glassBlurBehind    = grp.readEntry("GlassBlurBehind", true);

    m_glassWindowClasses = grp.readEntry(
        "GlassWindowClasses",
        QStringList {
            QStringLiteral("foot"),
            QStringLiteral("footclient"),
            QStringLiteral("lyra"),
            QStringLiteral("konsole"),
            QStringLiteral("krunner"),
        });

    m_roundExcludedClasses = grp.readEntry(
        "RoundExcludedClasses",
        QStringList {
            QStringLiteral("xwaylandvideobridge"),
            QStringLiteral("ksmserver"),
            QStringLiteral("ksplashqml"),
            QStringLiteral("spectacle"),
        });

    refreshThemeMode();
    if (KWin::effects) {
        KWin::effects->addRepaintFull();
    }
}

void LibGlassEffect::refreshThemeMode() {
    KSharedConfig::Ptr globals = KSharedConfig::openConfig(QStringLiteral("kdeglobals"));
    KConfigGroup winColors(globals, QStringLiteral("Colors:Window"));
    const QColor bg = winColors.readEntry("BackgroundNormal", QColor(24, 24, 28));
    const float luma = 0.2126f * bg.redF() + 0.7152f * bg.greenF() + 0.0722f * bg.blueF();
    m_isLightTheme = (luma > 0.50f);
}

bool LibGlassEffect::ensureShaders() {
    if (m_shadersReady) return true;
    if (m_shadersAttempted) return false;
    m_shadersAttempted = true;

    const bool isGles = !epoxy_is_desktop_gl();
    auto *sm = KWin::ShaderManager::instance();
    if (!sm) return false;

    m_blurShader   = sm->loadShaderFromCode(fullscreenVertShader(isGles), blurFragShader(isGles));
    m_glassShader  = sm->loadShaderFromCode(quadVertShader(isGles), glassFragShader(isGles));
    m_cornerShader = sm->loadShaderFromCode(quadVertShader(isGles), cornerClipFragShader(isGles));

    if (!m_blurShader || !m_glassShader || !m_cornerShader) {
        qWarning("libglass: shader compilation failed (isGles=%d blur=%d glass=%d corner=%d)",
                 isGles ? 1 : 0,
                 m_blurShader ? 1 : 0,
                 m_glassShader ? 1 : 0,
                 m_cornerShader ? 1 : 0);
        destroyGL();
        return false;
    }

    glGenVertexArrays(1, &m_emptyVao);
    m_shadersReady = true;
    qInfo("libglass: shaders ready (isGles=%d)", isGles ? 1 : 0);
    return true;
}

void LibGlassEffect::destroyGL() {
    m_captureBuf.reset();
    m_blurTempBuf.reset();
    m_blurOutBuf.reset();
    m_windowOffscreenBuf.reset();

    if (m_emptyVao != 0) {
        glDeleteVertexArrays(1, &m_emptyVao);
        m_emptyVao = 0;
    }
    m_blurShader.reset();
    m_glassShader.reset();
    m_cornerShader.reset();
    m_shadersReady = false;
}

// -----------------------------------------------------------------------------
// Window Classification & Glass Region Collection
// -----------------------------------------------------------------------------

bool LibGlassEffect::isWindowMaximized(KWin::EffectWindow *w) const {
    if (!w) return false;
    if (w->isFullScreen()) return true;
    if (KWin::Window *kw = w->window()) {
        return kw->maximizeMode() == KWin::MaximizeFull;
    }
    return false;
}

bool LibGlassEffect::isDeclarativeGlassWindow(KWin::EffectWindow *w) const {
    if (!w || w->isDesktop() || w->isDock()) return false;
    const QString cls = w->windowClass().toLower();
    return matchesAnyToken(cls, m_glassWindowClasses);
}

bool LibGlassEffect::shouldRoundWindow(KWin::EffectWindow *w) const {
    if (!m_roundWindows || m_windowCornerRadius <= 0.5f || !w) return false;
    if (w->isDeleted() || w->isDesktop() || w->isDock() || w->isFullScreen() || isWindowMaximized(w)) {
        return false;
    }
    if (w->isSplash() || w->isOnScreenDisplay() || w->isTooltip() || w->isPopupMenu()
        || w->isDropdownMenu() || w->isPopupWindow() || w->isNotification()) {
        return false;
    }
    if (!(w->isNormalWindow() || w->isDialog() || w->isUtility() || w->hasDecoration())) {
        return false;
    }
    const KWin::RectF geom = w->frameGeometry();
    if (geom.width() < 48.0 || geom.height() < 48.0) {
        return false;
    }
    const QString cls = w->windowClass().toLower();
    if (matchesAnyToken(cls, m_roundExcludedClasses)) {
        return false;
    }
    // Floating HUDs (like Spotlight) draw their own continuous SDF silhouette via SHM;
    // don't double-clip their outer shadow canvas!
    if (m_shm.hasActivePid(static_cast<int32_t>(w->pid()))) {
        std::vector<LibGlassRegion> tmp;
        m_shm.collectNativeRegions(static_cast<int32_t>(w->pid()),
                                   static_cast<float>(geom.width()),
                                   static_cast<float>(geom.height()),
                                   tmp);
        for (const auto &r : tmp) {
            if (r.canvas_pad > 1.0f || r.material == LIBGLASS_MATERIAL_HUD
                || r.material == LIBGLASS_MATERIAL_POPOVER) {
                return false;
            }
        }
    }
    return true;
}

void LibGlassEffect::collectGlassRegions(KWin::EffectWindow *w,
                                         const KWin::RenderViewport &viewport,
                                         std::vector<GlassPassSpec> &out) const {
    if (!w || w->isDeleted() || w->isDesktop()) return;

    const KWin::RectF frame   = w->frameGeometry();
    const KWin::RectF client  = w->clientGeometry();
    const bool        focused = (KWin::effects && KWin::effects->activeWindow() == w);
    const int32_t     pid     = static_cast<int32_t>(w->pid());

    // 1. Native libglass SHM regions (ActivityMonitor, Passwords, Cirrus, Spotlight, Lyra, etc.)
    bool hasNativeShm = false;
    const double titleH = (w->hasDecoration() && client.top() > frame.top() + 2.0)
        ? (client.top() - frame.top())
        : 0.0;
    const float winCr = isWindowMaximized(w) ? 0.0f : m_windowCornerRadius;

    std::vector<LibGlassRegion> nativeRegs;
    m_shm.collectNativeRegions(pid,
                               static_cast<float>(client.width()),
                               static_cast<float>(client.height()),
                               nativeRegs);
    if (!nativeRegs.empty()) {
        hasNativeShm = true;
        for (LibGlassRegion r : nativeRegs) {
            for (int c = 0; c < 4; ++c) {
                if (r.radii[c] < 0.0f) {
                    r.radii[c] = winCr;
                }
            }
            const float pad = std::clamp(r.canvas_pad, 0.0f, 96.0f);
            float rightExtra = (r.flags & LIBGLASS_FLAG_EDGE_EXPAND) ? 2.0f : 0.0f;

            // macOS NSSplitViewController full-size-content-view integration:
            // If this is a left-docked full-height sidebar under a KDecoration3 titlebar,
            // extend the glass sheet seamlessly up to frame.top() behind the traffic lights!
            const bool isLeftFullSidebar = (titleH > 2.0)
                && (r.x <= 2.5f) && (r.y <= 2.5f)
                && (r.w >= 100.0f && r.w < static_cast<float>(client.width()) - 100.0f)
                && (r.h >= static_cast<float>(client.height()) - 8.0f);

            KWin::RectF regRect;
            if (isLeftFullSidebar) {
                r.radii[0] = winCr;
                r.radii[1] = 0.0f;
                r.radii[2] = 0.0f;
                r.radii[3] = winCr;
                regRect = KWin::RectF(frame.x(), frame.y(), r.w + rightExtra, frame.height());
            } else {
                regRect = KWin::RectF(client.x() + r.x,
                                      client.y() + r.y,
                                      r.w + rightExtra,
                                      r.h);
            }

            const KWin::RectF canvasRect(regRect.x() - pad,
                                         regRect.y() - pad,
                                         regRect.width() + pad * 2.0,
                                         regRect.height() + pad * 2.0);
            out.push_back(GlassPassSpec { regRect, canvasRect, r, focused });
        }
    }

    // 2. Legacy Orion SHM compatibility bridge (`/dev/shm/orion-glass-<euid>`)
    LibGlassRegion orionReg {};
    if (!hasNativeShm && m_shm.collectOrionLegacyRegion(pid,
                                       static_cast<float>(client.width()),
                                       static_cast<float>(client.height()),
                                       orionReg)) {
        hasNativeShm = true;
        for (int c = 0; c < 4; ++c) {
            if (orionReg.radii[c] < 0.0f) {
                orionReg.radii[c] = winCr;
            }
        }
        KWin::RectF regRect;
        if (titleH > 2.0) {
            orionReg.radii[0] = winCr;
            orionReg.radii[1] = 0.0f;
            orionReg.radii[2] = 0.0f;
            orionReg.radii[3] = winCr;
            regRect = KWin::RectF(frame.x(), frame.y(), orionReg.w + 2.0, frame.height());
        } else {
            regRect = KWin::RectF(client.x() + orionReg.x,
                                  client.y() + orionReg.y,
                                  orionReg.w + 2.0,
                                  orionReg.h);
        }
        out.push_back(GlassPassSpec { regRect, regRect, orionReg, focused });
    }

    // Standard SSD titlebars stay solid macOS chrome (no unnecessary glass pass behind titlebars)
    if (hasNativeShm) {
        return;
    }

    // 3. Plasma Taskbar / Panel (`w->isDock()`) -> Liquid Glass Panel Material!
    if (m_glassPanels && w->isDock() && frame.width() >= 24.0 && frame.height() >= 18.0) {
        LibGlassRegion r = libglass_region_preset(LIBGLASS_MATERIAL_POPOVER, m_isLightTheme);
        r.flags &= ~LIBGLASS_FLAG_SHADOW;
        r.flags &= ~LIBGLASS_FLAG_MAGNIFY;
        r.canvas_pad      = 0.0f;
        r.shadow_strength = 0.0f;
        r.blur_sigma      = 6.2f * m_blurStrength;
        r.tint[3]         = m_isLightTheme ? 0.46f : 0.42f;
        r.bevel_w         = 12.0f;
        r.refract_px      = 10.0f;
        r.spec_power      = m_isLightTheme ? 0.48f : 0.38f;
        r.saturation      = 1.22f;

        // Detect floating panel vs screen-edge-docked taskbar automatically
        const KWin::RectF screen = viewport.renderRect();
        const bool touchesLeft   = std::fabs(frame.left() - screen.left()) <= 2.0;
        const bool touchesRight  = std::fabs(frame.right() - screen.right()) <= 2.0;
        const bool touchesTop    = std::fabs(frame.top() - screen.top()) <= 2.0;
        const bool touchesBottom = std::fabs(frame.bottom() - screen.bottom()) <= 2.0;

        const float pr = m_panelCornerRadius;
        if (!touchesLeft && !touchesRight && !touchesTop && !touchesBottom) {
            // Floating pill / dock
            r.radii[0] = r.radii[1] = r.radii[2] = r.radii[3] = pr;
        } else if (touchesBottom && !touchesTop && !(touchesLeft && touchesRight)) {
            r.radii[0] = pr; r.radii[1] = pr; r.radii[2] = 0.0f; r.radii[3] = 0.0f;
        } else if (touchesTop && !touchesBottom && !(touchesLeft && touchesRight)) {
            r.radii[0] = 0.0f; r.radii[1] = 0.0f; r.radii[2] = pr; r.radii[3] = pr;
        } else {
            // Full-width edge-to-edge top/bottom panel
            r.radii[0] = r.radii[1] = r.radii[2] = r.radii[3] = 0.0f;
        }

        out.push_back(GlassPassSpec { frame, frame, r, true });
        return;
    }

    // 4. Declarative full-window glass apps (`foot`, `lyra`, `konsole`, `krunner`, etc.)
    if (isDeclarativeGlassWindow(w)) {
        LibGlassRegion r = libglass_region_preset(LIBGLASS_MATERIAL_WINDOW, m_isLightTheme);
        const float cr = isWindowMaximized(w) ? 0.0f : m_windowCornerRadius;
        r.radii[0] = r.radii[1] = r.radii[2] = r.radii[3] = cr;
        r.blur_sigma *= m_blurStrength;
        out.push_back(GlassPassSpec { frame, frame, r, focused });
        return;
    }

    // 5. Wayland `org_kde_kwin_blur` / `KWindowEffects::enableBlurBehind` & Glass Titlebars
    if (m_glassBlurBehind) {
        // 5a. Wayland client blur region (Plasma popups, Kickoff, notifications, Dolphin/Konsole blur)
        if (KWin::SurfaceInterface *surf = w->surface()) {
            const KWin::RegionF blur = surf->blurRegion();
            if (!blur.isEmpty()) {
                const KWin::RectF bounds = blur.boundingRect();
                if (bounds.width() >= 8.0 && bounds.height() >= 8.0) {
                    const bool isPopup = w->isPopupWindow() || w->isPopupMenu() || w->isDropdownMenu()
                        || w->isNotification() || w->isOnScreenDisplay() || w->isTooltip();
                    LibGlassRegion r = libglass_region_preset(
                        isPopup ? LIBGLASS_MATERIAL_POPOVER : LIBGLASS_MATERIAL_WINDOW,
                        m_isLightTheme);
                    r.flags &= ~LIBGLASS_FLAG_SHADOW;
                    r.flags &= ~LIBGLASS_FLAG_MAGNIFY;
                    r.canvas_pad      = 0.0f;
                    r.shadow_strength = 0.0f;
                    r.blur_sigma     *= m_blurStrength;

                    const float cr = isPopup ? 12.0f
                                             : (isWindowMaximized(w) ? 0.0f : m_windowCornerRadius);
                    const bool fullClient = (bounds.width() >= client.width() - 4.0
                                             && bounds.height() >= client.height() - 4.0);
                    if (fullClient) {
                        r.radii[0] = r.radii[1] = r.radii[2] = r.radii[3] = cr;
                    } else {
                        // Partial blur region (e.g., translucent sidebar or header inside a KDE app)
                        r.radii[0] = (bounds.left() <= 2.0 && bounds.top() <= 2.0) ? cr : 0.0f;
                        r.radii[1] = (bounds.right() >= client.width() - 2.0 && bounds.top() <= 2.0) ? cr : 0.0f;
                        r.radii[2] = (bounds.right() >= client.width() - 2.0 && bounds.bottom() >= client.height() - 2.0) ? cr : 0.0f;
                        r.radii[3] = (bounds.left() <= 2.0 && bounds.bottom() >= client.height() - 2.0) ? cr : 0.0f;
                    }

                    const KWin::RectF globalRect(client.x() + bounds.x(),
                                                 client.y() + bounds.y(),
                                                 bounds.width(),
                                                 bounds.height());
                    out.push_back(GlassPassSpec { globalRect, globalRect, r, focused });
                }
            }
        }

        // Standard SSD titlebars remain clean solid macOS chrome (no glass pass behind titlebar).
    }
}

// -----------------------------------------------------------------------------
// Frame Hooks
// -----------------------------------------------------------------------------

void LibGlassEffect::prePaintScreen(KWin::ScreenPrePaintData &data) {
    KWin::effects->prePaintScreen(data);
}

void LibGlassEffect::prePaintWindow(KWin::RenderView *view,
                                    KWin::EffectWindow *w,
                                    KWin::WindowPrePaintData &data) {
    if (w && !w->isDeleted()) {
        if (shouldRoundWindow(w) || w->isDock() || isDeclarativeGlassWindow(w)
            || m_shm.hasActivePid(static_cast<int32_t>(w->pid()))
            || (m_glassBlurBehind && w->hasDecoration())) {
            data.setTranslucent();
        }
    }
    KWin::effects->prePaintWindow(view, w, data);
}

bool LibGlassEffect::drawWindow(const KWin::RenderTarget &renderTarget,
                                const KWin::RenderViewport &viewport,
                                KWin::EffectWindow *w,
                                int mask,
                                const KWin::Region &deviceRegion,
                                KWin::WindowPaintData &data) {
    if (!w || w->isDeleted() || !renderTarget.framebuffer() || !ensureShaders()) {
        return KWin::effects->drawWindow(renderTarget, viewport, w, mask, deviceRegion, data);
    }

    const float winOpacity = static_cast<float>(data.opacity() * w->opacity());
    if (winOpacity <= 0.001f) {
        return KWin::effects->drawWindow(renderTarget, viewport, w, mask, deviceRegion, data);
    }

    // 1. Render all compositor-native Liquid Glass backdrops behind this window
    std::vector<GlassPassSpec> specs;
    collectGlassRegions(w, viewport, specs);
    for (const auto &spec : specs) {
        renderGlassRegion(renderTarget, viewport, deviceRegion, spec, winOpacity);
    }

    // 2. Render window itself — clipped to macOS Apple continuous corners when eligible
    if (shouldRoundWindow(w)) {
        return renderRoundedWindow(renderTarget, viewport, w, mask, deviceRegion, data);
    }

    return KWin::effects->drawWindow(renderTarget, viewport, w, mask, deviceRegion, data);
}

// -----------------------------------------------------------------------------
// GPU Liquid Glass 3-Pass Optical Pipeline (Capture -> Blur H/V -> Composite)
// -----------------------------------------------------------------------------

void LibGlassEffect::renderGlassRegion(const KWin::RenderTarget &renderTarget,
                                       const KWin::RenderViewport &viewport,
                                       const KWin::Region &deviceRegion,
                                       const GlassPassSpec &spec,
                                       float windowOpacity) {
    const double scale = std::max(viewport.scale(), 1.0);
    const KWin::RectF screenRect = viewport.renderRect();
    // Pad the backdrop capture by the Gaussian kernel radius so thin regions
    // (like 32px titlebars & floating docks) blur smoothly in 2D without edge clamping!
    const float blurMargin = std::clamp(std::ceil(spec.region.blur_sigma * 2.5f), 0.0f, 48.0f);
    const float extraPad   = std::max(0.0f, blurMargin - spec.region.canvas_pad);
    const KWin::RectF paddedCanvas(
        spec.canvasRect.x() - extraPad,
        spec.canvasRect.y() - extraPad,
        spec.canvasRect.width() + extraPad * 2.0,
        spec.canvasRect.height() + extraPad * 2.0);
    const KWin::RectF clippedCanvas = paddedCanvas.intersected(screenRect);
    if (clippedCanvas.width() < 2.0 || clippedCanvas.height() < 2.0) {
        return;
    }

    // Compute exact device pixel dimensions of the captured backdrop region
    const KWin::Rect srcLogical(
        static_cast<int>(std::floor(clippedCanvas.x())),
        static_cast<int>(std::floor(clippedCanvas.y())),
        std::max(1, static_cast<int>(std::ceil(clippedCanvas.right()) - std::floor(clippedCanvas.x()))),
        std::max(1, static_cast<int>(std::ceil(clippedCanvas.bottom()) - std::floor(clippedCanvas.y()))));

    // A single window may have independent sidebar and inspector passes.
    // Cull each capture before allocating scratch buffers or issuing GL calls.
    if (!deviceRegion.intersects(viewport.mapToDeviceCoordinatesAligned(srcLogical))) {
        return;
    }

    const int devW = std::clamp(static_cast<int>(std::ceil(srcLogical.width() * scale)), 2, MAX_SCRATCH_DIM);
    const int devH = std::clamp(static_cast<int>(std::ceil(srcLogical.height() * scale)), 2, MAX_SCRATCH_DIM);

    // Downsample blur buffers by 2x for crisp 240 Hz performance (matches libglass_hypr.cpp)
    const int blurW = std::max(2, (devW + 1) / 2);
    const int blurH = std::max(2, (devH + 1) / 2);

    if (!m_captureBuf.ensure(QSize(devW, devH))
        || !m_blurTempBuf.ensure(QSize(blurW, blurH))
        || !m_blurOutBuf.ensure(QSize(blurW, blurH))) {
        return;
    }

    // Save GL state that our custom passes modify
    GLint prevViewport[4] {};
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    const GLboolean prevBlend   = glIsEnabled(GL_BLEND);
    const GLboolean prevScissor = glIsEnabled(GL_SCISSOR_TEST);
    GLint prevVao = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);

    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);

    // Pass 0: Blit live screen backdrop into capture scratch FBO
    const KWin::Rect dstCaptureRect(0, 0, devW, devH);
    m_captureBuf.fbo->blitFromRenderTarget(renderTarget, viewport, srcLogical, dstCaptureRect);

    // Compute separable Gaussian kernel parameters at half-res blur buffer scale
    const float sigmaHalf = std::clamp(spec.region.blur_sigma * static_cast<float>(scale) * 0.5f, 0.75f, 24.0f);
    const float radius    = std::clamp(std::ceil(sigmaHalf * 2.5f), 2.0f, 32.0f);

    const float capScaleX = static_cast<float>(devW) / static_cast<float>(m_captureBuf.size.width());
    const float capScaleY = static_cast<float>(devH) / static_cast<float>(m_captureBuf.size.height());
    const float blurScaleX = static_cast<float>(blurW) / static_cast<float>(m_blurTempBuf.size.width());
    const float blurScaleY = static_cast<float>(blurH) / static_cast<float>(m_blurTempBuf.size.height());

    glBindVertexArray(m_emptyVao);

    // Pass 1: Horizontal Gaussian blur (captureBuf -> blurTempBuf)
    KWin::GLFramebuffer::pushFramebuffer(m_blurTempBuf.fbo.get());
    glViewport(0, 0, blurW, blurH);
    {
        KWin::ShaderBinder binder(m_blurShader.get());
        glActiveTexture(GL_TEXTURE0);
        m_captureBuf.tex->bind();

        const float tx = 1.0f / static_cast<float>(m_captureBuf.size.width());
        const float ty = 1.0f / static_cast<float>(m_captureBuf.size.height());
        m_blurShader->setUniform("u_tex", 0);
        m_blurShader->setUniform("u_uv_origin", QVector2D(0.0f, 0.0f));
        m_blurShader->setUniform("u_uv_size", QVector2D(capScaleX, capScaleY));
        m_blurShader->setUniform("u_uv_min", QVector2D(tx * 0.5f, ty * 0.5f));
        m_blurShader->setUniform("u_uv_max", QVector2D(capScaleX - tx * 0.5f, capScaleY - ty * 0.5f));
        m_blurShader->setUniform("u_dir_texel", QVector2D(tx * 2.0f, 0.0f));
        m_blurShader->setUniform("u_sigma", sigmaHalf);
        m_blurShader->setUniform("u_radius", radius);

        glDrawArrays(GL_TRIANGLES, 0, 3);
        m_captureBuf.tex->unbind();
    }
    KWin::GLFramebuffer::popFramebuffer();

    // Pass 2: Vertical Gaussian blur (blurTempBuf -> blurOutBuf)
    KWin::GLFramebuffer::pushFramebuffer(m_blurOutBuf.fbo.get());
    glViewport(0, 0, blurW, blurH);
    {
        KWin::ShaderBinder binder(m_blurShader.get());
        glActiveTexture(GL_TEXTURE0);
        m_blurTempBuf.tex->bind();

        const float tx = 1.0f / static_cast<float>(m_blurTempBuf.size.width());
        const float ty = 1.0f / static_cast<float>(m_blurTempBuf.size.height());
        m_blurShader->setUniform("u_tex", 0);
        m_blurShader->setUniform("u_uv_origin", QVector2D(0.0f, 0.0f));
        m_blurShader->setUniform("u_uv_size", QVector2D(blurScaleX, blurScaleY));
        m_blurShader->setUniform("u_uv_min", QVector2D(tx * 0.5f, ty * 0.5f));
        m_blurShader->setUniform("u_uv_max", QVector2D(blurScaleX - tx * 0.5f, blurScaleY - ty * 0.5f));
        m_blurShader->setUniform("u_dir_texel", QVector2D(0.0f, ty));
        m_blurShader->setUniform("u_sigma", sigmaHalf);
        m_blurShader->setUniform("u_radius", radius);

        glDrawArrays(GL_TRIANGLES, 0, 3);
        m_blurTempBuf.tex->unbind();
    }
    KWin::GLFramebuffer::popFramebuffer();

    // Restore viewport & VAO before drawing quad into the live screen renderTarget
    glBindVertexArray(prevVao);
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);

    // Pass 3: Composite Unified Liquid Glass onto screen framebuffer (premultiplied alpha)
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    const float effectiveOpacity = std::clamp(spec.region.opacity * windowOpacity, 0.0f, 1.0f);
    const bool  isLight          = (spec.region.flags & LIBGLASS_FLAG_LIGHT) != 0u;
    const bool  hasShadow        = (spec.region.flags & LIBGLASS_FLAG_SHADOW) != 0u;
    const bool  noRim            = (spec.region.flags & LIBGLASS_FLAG_NO_RIM) != 0u;
    const bool  focusRim         = (spec.region.flags & LIBGLASS_FLAG_FOCUS_RIM) != 0u;
    const bool  magnify          = (spec.region.flags & LIBGLASS_FLAG_MAGNIFY) != 0u;

    float specPower = spec.region.spec_power;
    if (focusRim && m_focusHairlineRim && !spec.focused) {
        specPower *= 0.35f;
    }

    const KWin::RectF drawRect(srcLogical.x(), srcLogical.y(), srcLogical.width(), srcLogical.height());
    const float glassPosX = static_cast<float>(spec.logicalRect.x() - drawRect.x());
    const float glassPosY = static_cast<float>(spec.logicalRect.y() - drawRect.y());

    {
        KWin::ShaderBinder binder(m_glassShader.get());
        glActiveTexture(GL_TEXTURE0);
        m_blurOutBuf.tex->bind();

        m_glassShader->setUniform("u_blur_tex", 0);
        m_glassShader->setUniform("u_buf_scale", QVector2D(blurScaleX, blurScaleY));
        m_glassShader->setUniform("u_canvas_size", QVector2D(static_cast<float>(drawRect.width()),
                                                             static_cast<float>(drawRect.height())));
        m_glassShader->setUniform("u_glass_pos", QVector2D(glassPosX, glassPosY));
        m_glassShader->setUniform("u_glass_size", QVector2D(static_cast<float>(spec.logicalRect.width()),
                                                            static_cast<float>(spec.logicalRect.height())));
        m_glassShader->setUniform("u_radii", QVector4D(spec.region.radii[0],
                                                       spec.region.radii[1],
                                                       spec.region.radii[2],
                                                       spec.region.radii[3]));
        m_glassShader->setUniform("u_shape_n", spec.region.shape_n > 0.5f ? spec.region.shape_n : 2.32f);
        m_glassShader->setUniform("u_opacity", effectiveOpacity);
        m_glassShader->setUniform("u_scale", spec.region.scale > 0.01f ? spec.region.scale : 1.0f);
        m_glassShader->setUniform("u_dpi_scale", static_cast<float>(scale));
        m_glassShader->setUniform("u_is_light", isLight ? 1.0f : 0.0f);
        m_glassShader->setUniform("u_tint", QVector4D(spec.region.tint[0],
                                                      spec.region.tint[1],
                                                      spec.region.tint[2],
                                                      spec.region.tint[3]));
        m_glassShader->setUniform("u_optics", QVector4D(spec.region.bevel_w,
                                                        spec.region.refract_px,
                                                        hasShadow ? spec.region.shadow_strength : 0.0f,
                                                        specPower));
        m_glassShader->setUniform("u_optics2", QVector4D(spec.region.adaptive_max,
                                                         spec.region.saturation > 0.01f ? spec.region.saturation : 1.16f,
                                                         magnify ? 0.018f : 0.0f,
                                                         noRim ? 0.0f : 1.0f));
        // KWin's blitFromRenderTarget preserves top-down texture orientation (visual top at t=0.0)
        m_glassShader->setUniform("u_flip_y", 0.0f);

        drawTexturedQuad(m_glassShader.get(), viewport, drawRect, false);
        m_blurOutBuf.tex->unbind();
    }

    if (!prevBlend) glDisable(GL_BLEND);
    if (prevScissor) glEnable(GL_SCISSOR_TEST);
}

// -----------------------------------------------------------------------------
// Apple Continuous-Corner Window Masking & Focus Hairline Rim Pass
// -----------------------------------------------------------------------------

bool LibGlassEffect::renderRoundedWindow(const KWin::RenderTarget &renderTarget,
                                         const KWin::RenderViewport &viewport,
                                         KWin::EffectWindow *w,
                                         int mask,
                                         const KWin::Region &deviceRegion,
                                         KWin::WindowPaintData &data) {
    const KWin::RectF frame = w->frameGeometry();
    const double      scale = std::max(viewport.scale(), 1.0);
    const int         devW  = static_cast<int>(std::ceil(frame.width() * scale));
    const int         devH  = static_cast<int>(std::ceil(frame.height() * scale));

    if (devW < 4 || devH < 4 || devW > MAX_SCRATCH_DIM || devH > MAX_SCRATCH_DIM
        || !m_windowOffscreenBuf.ensure(QSize(devW, devH))) {
        return KWin::effects->drawWindow(renderTarget, viewport, w, mask, deviceRegion, data);
    }

    GLint prevViewport[4] {};
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    const GLboolean prevBlend   = glIsEnabled(GL_BLEND);
    const GLboolean prevScissor = glIsEnabled(GL_SCISSOR_TEST);

    // 1. Render the window (titlebar + client) into the offscreen scratch FBO
    KWin::GLFramebuffer::pushFramebuffer(m_windowOffscreenBuf.fbo.get());
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, devW, devH);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    KWin::RenderTarget   offscreenTarget(m_windowOffscreenBuf.fbo.get(), renderTarget.colorDescription());
    KWin::RenderViewport offscreenViewport(frame, scale, offscreenTarget, QPoint(0, 0));

    KWin::WindowPaintData offData = data;
    offData.setOpacity(1.0);
    const KWin::Region fullLocal = KWin::Region::infinite();
    const bool drawn = KWin::effects->drawWindow(offscreenTarget, offscreenViewport, w,
                                                 mask, fullLocal, offData);
    KWin::GLFramebuffer::popFramebuffer();

    // 2. Composite the offscreen window back onto the live renderTarget with Apple continuous corners
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    if (prevScissor) glEnable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    const float uScaleX = static_cast<float>(devW) / static_cast<float>(m_windowOffscreenBuf.size.width());
    const float uScaleY = static_cast<float>(devH) / static_cast<float>(m_windowOffscreenBuf.size.height());
    const bool  focused = (KWin::effects && KWin::effects->activeWindow() == w);
    const float rimAlpha = m_focusHairlineRim ? (focused ? 0.16f : 0.07f) : 0.0f;

    {
        KWin::ShaderBinder binder(m_cornerShader.get());
        glActiveTexture(GL_TEXTURE0);
        m_windowOffscreenBuf.tex->bind();

        m_cornerShader->setUniform("u_win_tex", 0);
        m_cornerShader->setUniform("u_win_size", QVector2D(static_cast<float>(frame.width()),
                                                           static_cast<float>(frame.height())));
        m_cornerShader->setUniform("u_uv_scale", QVector2D(uScaleX, uScaleY));
        m_cornerShader->setUniform("u_radii", QVector4D(m_windowCornerRadius,
                                                        m_windowCornerRadius,
                                                        m_windowCornerRadius,
                                                        m_windowCornerRadius));
        m_cornerShader->setUniform("u_dpi_scale", static_cast<float>(scale));
        m_cornerShader->setUniform("u_opacity", static_cast<float>(data.opacity()));
        m_cornerShader->setUniform("u_rim_alpha", rimAlpha);
        m_cornerShader->setUniform("u_is_light", m_isLightTheme ? 1.0f : 0.0f);
        // KWin offscreen RenderTarget stores visual top at texture t=0.0
        m_cornerShader->setUniform("u_flip_y", 0.0f);

        drawTexturedQuad(m_cornerShader.get(), viewport, frame, false);

        m_windowOffscreenBuf.tex->unbind();
    }

    if (!prevBlend) glDisable(GL_BLEND);
    return drawn;
}

void LibGlassEffect::drawTexturedQuad(KWin::GLShader *shader,
                                      const KWin::RenderViewport &viewport,
                                      const KWin::RectF &logicalRect,
                                      bool flipTexY) {
    const KWin::RectF devRect = viewport.mapToRenderTarget(logicalRect);
    const float x0 = static_cast<float>(devRect.left());
    const float y0 = static_cast<float>(devRect.top());
    const float x1 = static_cast<float>(devRect.right());
    const float y1 = static_cast<float>(devRect.bottom());

    // In KWin's standard OpenGL FBO projection (pm(1,1) > 0), y0 = devRect.top() maps
    // to the visual BOTTOM of the rect and y1 = devRect.bottom() maps to the visual TOP.
    // Our fragment shaders expect v_uv.y == 0.0 at the visual TOP and 1.0 at the visual BOTTOM.
    const bool yUp = viewport.projectionMatrix()(1, 1) > 0.0f;
    const bool invertV = yUp ^ flipTexY;
    const float vAtY0 = invertV ? 1.0f : 0.0f;
    const float vAtY1 = invertV ? 0.0f : 1.0f;

    const std::array<KWin::GLVertex2D, 6> verts {{
        { QVector2D(x0, y0), QVector2D(0.0f, vAtY0) },
        { QVector2D(x1, y0), QVector2D(1.0f, vAtY0) },
        { QVector2D(x1, y1), QVector2D(1.0f, vAtY1) },
        { QVector2D(x0, y0), QVector2D(0.0f, vAtY0) },
        { QVector2D(x1, y1), QVector2D(1.0f, vAtY1) },
        { QVector2D(x0, y1), QVector2D(0.0f, vAtY1) },
    }};

    shader->setUniform("u_mvp", viewport.projectionMatrix());
    KWin::GLVertexBuffer *vbo = KWin::GLVertexBuffer::streamingBuffer();
    vbo->reset();
    vbo->setVertices(verts);
    vbo->render(GL_TRIANGLES);
}

} // namespace LibGlassKde

KWIN_EFFECT_FACTORY_SUPPORTED_ENABLED(LibGlassKde::LibGlassEffect,
                                      "metadata.json",
                                      return LibGlassKde::LibGlassEffect::supported();,
                                      return LibGlassKde::LibGlassEffect::enabledByDefault();)

#include "libglass_effect.moc"
