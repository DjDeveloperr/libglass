// SPDX-License-Identifier: MIT
#pragma once

#include "shm_host.h"
#include <effect/effect.h>
#include <effect/effecthandler.h>
#include <effect/effectwindow.h>
#include <QTimer>
#include <epoxy/gl.h>
#include <map>

namespace KWin {
class BackgroundEffectItem;
class GLFramebuffer;
class GLShader;
class GLTexture;
}

namespace LibGlassKde {

class LibGlassEffect : public KWin::Effect {
    Q_OBJECT
public:
    LibGlassEffect();
    ~LibGlassEffect() override;
    static bool supported();
    bool isActive() const override;
    bool blocksDirectScanout() const override { return false; }
    int requestedEffectChainPosition() const override { return 20; }
    void prePaintScreen(KWin::ScreenPrePaintData &data) override;
    void prePaintWindow(KWin::RenderView *, KWin::EffectWindow *, KWin::WindowPrePaintData &) override;
    bool drawWindow(const KWin::RenderTarget &, const KWin::RenderViewport &, KWin::EffectWindow *,
                    int, const KWin::Region &, KWin::WindowPaintData &) override;
    void reconfigure(ReconfigureFlags flags) override;

private:
    struct ScratchBuffer {
        std::unique_ptr<KWin::GLTexture> tex;
        std::unique_ptr<KWin::GLFramebuffer> fbo;
        bool ensure(QSize size);
    };
    struct Backdrop {
        std::unique_ptr<KWin::BackgroundEffectItem> item;
        KWin::RectF bounds;
        std::vector<LibGlassRegion> regions;
    };
    void refresh();
    bool initGL();
    void render(const KWin::RenderTarget &, const KWin::RenderViewport &, const KWin::Region &,
                KWin::EffectWindow *, LibGlassRegion, float opacity);

    GlassShmHost m_host;
    QTimer m_timer;
    std::map<KWin::EffectWindow *, Backdrop> m_windows;
    std::unique_ptr<KWin::GLShader> m_blurShader, m_glassShader;
    int m_remainingPixels = 0;
    int m_cornerRadius = 12;
    GLuint m_vao = 0;
    ScratchBuffer m_capture, m_temp, m_blurred;
};
} // namespace LibGlassKde
