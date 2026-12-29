/*
 * libglass_effect.h — KWin 6 Liquid Glass compositor effect.
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "shm_host.h"

#include <effect/effect.h>
#include <effect/effecthandler.h>
#include <effect/effectwindow.h>

#include <QPointer>
#include <QSet>
#include <QStringList>
#include <epoxy/gl.h>
#include <memory>
#include <vector>

namespace KWin {
class GLFramebuffer;
class GLShader;
class GLTexture;
} // namespace KWin

namespace LibGlassKde {

class LibGlassEffect : public KWin::Effect {
    Q_OBJECT

public:
    LibGlassEffect();
    ~LibGlassEffect() override;

    static bool supported();
    static bool enabledByDefault() { return true; }

    void reconfigure(ReconfigureFlags flags) override;
    bool provides(Feature feature) override;
    bool isActive() const override { return true; }
    int requestedEffectChainPosition() const override { return 20; }
    bool blocksDirectScanout() const override { return false; }

    void prePaintScreen(KWin::ScreenPrePaintData &data) override;
    void prePaintWindow(KWin::RenderView *view,
                        KWin::EffectWindow *w,
                        KWin::WindowPrePaintData &data) override;
    bool drawWindow(const KWin::RenderTarget &renderTarget,
                    const KWin::RenderViewport &viewport,
                    KWin::EffectWindow *w,
                    int mask,
                    const KWin::Region &deviceRegion,
                    KWin::WindowPaintData &data) override;

private:
    struct ScratchBuffer {
        std::unique_ptr<KWin::GLTexture>     tex;
        std::unique_ptr<KWin::GLFramebuffer> fbo;
        QSize                                size;

        bool ensure(const QSize &needed);
        void reset();
    };

    struct GlassPassSpec {
        KWin::RectF     logicalRect;      // Region rect in global logical coordinates
        KWin::RectF     canvasRect;       // Capture + draw rect (includes canvas_pad)
        LibGlassRegion  region;           // Optical parameters
        bool            focused = true;
    };

    bool ensureShaders();
    void destroyGL();
    void refreshThemeMode();

    bool shouldRoundWindow(KWin::EffectWindow *w) const;
    bool isWindowMaximized(KWin::EffectWindow *w) const;
    bool isDeclarativeGlassWindow(KWin::EffectWindow *w) const;

    void collectGlassRegions(KWin::EffectWindow *w,
                             const KWin::RenderViewport &viewport,
                             std::vector<GlassPassSpec> &out) const;

    void renderGlassRegion(const KWin::RenderTarget &renderTarget,
                           const KWin::RenderViewport &viewport,
                           const KWin::Region &deviceRegion,
                           const GlassPassSpec &spec,
                           float windowOpacity);

    bool renderRoundedWindow(const KWin::RenderTarget &renderTarget,
                             const KWin::RenderViewport &viewport,
                             KWin::EffectWindow *w,
                             int mask,
                             const KWin::Region &deviceRegion,
                             KWin::WindowPaintData &data);

    void drawTexturedQuad(KWin::GLShader *shader,
                          const KWin::RenderViewport &viewport,
                          const KWin::RectF &logicalRect,
                          bool flipTexY = false);

    GlassShmHost m_shm;
    QPointer<KWin::EffectWindow> m_lastActiveWindow;

    // Compiled GLSL shaders (supports both GL 3.30 Core and GLES 3.00)
    std::unique_ptr<KWin::GLShader> m_blurShader;
    std::unique_ptr<KWin::GLShader> m_glassShader;
    std::unique_ptr<KWin::GLShader> m_cornerShader;
    GLuint                          m_emptyVao = 0;
    bool                            m_shadersAttempted = false;
    bool                            m_shadersReady     = false;

    // Reusable GPU scratch buffers for blur & window corner clipping
    ScratchBuffer m_captureBuf;
    ScratchBuffer m_blurTempBuf;
    ScratchBuffer m_blurOutBuf;
    ScratchBuffer m_windowOffscreenBuf;

    // Configuration (kwinrc -> [Effect-libglass])
    bool        m_roundWindows        = true;
    float       m_windowCornerRadius  = 14.0f;
    bool        m_glassPanels         = true;
    float       m_panelCornerRadius   = 14.0f;
    float       m_blurStrength        = 1.0f;
    bool        m_focusHairlineRim    = true;
    bool        m_glassBlurBehind     = true;
    bool        m_isLightTheme        = false;
    QStringList m_glassWindowClasses;
    QStringList m_roundExcludedClasses;
};

} // namespace LibGlassKde
