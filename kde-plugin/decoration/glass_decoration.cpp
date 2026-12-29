/*
 * glass_decoration.cpp — KDecoration3 macOS Unified Liquid Glass window decoration.
 *
 * Brings a unified macOS Sequoia/Tahoe titlebar language to all server-side
 * decorated windows on KDE Plasma 6:
 *   - Authentic left-aligned macOS traffic lights with group-hover glyph reveal
 *   - Seamless translucent Liquid Glass titlebar (paired with KWin `libglass`
 *     effect via `setBlurRegion` + `setBorderRadius` + `setOpaque(false)`)
 *   - Blends naturally with the window's palette so KDE/Qt/XWayland apps share
 *     the same visual grammar as our `cupertino-kit` CSD apps
 *   - Zero side/bottom frame borders with comfortable 6px invisible resize edges
 *   - Soft macOS Core Animation ambient + contact drop shadow
 *
 * SPDX-License-Identifier: MIT
 */

#include "glass_decoration.h"
#include "traffic_light_button.h"
#include "libglass.h"

#include <KDecoration3/DecoratedWindow>
#include <KDecoration3/DecorationSettings>
#include <KDecoration3/DecorationShadow>

#include <KConfigGroup>
#include <KPluginFactory>
#include <KSharedConfig>

#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QRadialGradient>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace LibGlassKde {

namespace {

// Builds a reusable 9-slice macOS Core Animation ambient + contact drop shadow
std::shared_ptr<KDecoration3::DecorationShadow> createMacShadow(bool active, qreal cornerRadius) {
    const int padTop    = active ? 22 : 16;
    const int padSide   = active ? 32 : 24;
    const int padBottom = active ? 42 : 30;
    const int innerSize = static_cast<int>(std::ceil(cornerRadius * 2.0)) + 24;

    const int imgW = padSide * 2 + innerSize;
    const int imgH = padTop + padBottom + innerSize;

    QImage img(imgW, imgH, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);

    const QRectF winRect(padSide, padTop, innerSize, innerSize);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);

    // Multi-layered soft ambient drop shadow (approximates macOS Core Animation shadow)
    const int layers = active ? 14 : 10;
    const qreal maxSpread = active ? 26.0 : 18.0;
    const qreal yShift    = active ? 10.0 : 6.0;
    const qreal baseAlpha = active ? 0.055 : 0.032;

    for (int i = layers; i >= 1; --i) {
        const qreal t = static_cast<qreal>(i) / static_cast<qreal>(layers);
        const qreal spread = t * maxSpread;
        const qreal alpha  = baseAlpha * (1.0 - t * 0.72);
        QRectF r = winRect.adjusted(-spread, -spread + yShift * t, spread, spread + yShift * t);
        QPainterPath path;
        path.addRoundedRect(r, cornerRadius + spread * 0.65, cornerRadius + spread * 0.65);
        p.setBrush(QColor::fromRgbF(0.0, 0.0, 0.0, alpha));
        p.drawPath(path);
    }

    // Tight contact shadow directly around window edge
    {
        QPainterPath contact;
        contact.addRoundedRect(winRect.adjusted(-1.0, 0.5, 1.0, 2.0), cornerRadius + 1.0, cornerRadius + 1.0);
        p.setBrush(QColor::fromRgbF(0.0, 0.0, 0.0, active ? 0.22 : 0.12));
        p.drawPath(contact);
    }

    // Punch out the interior window rect so shadow never tints translucent glass panes
    p.setCompositionMode(QPainter::CompositionMode_Clear);
    QPainterPath cutout;
    cutout.addRoundedRect(winRect, cornerRadius, cornerRadius);
    p.fillPath(cutout, Qt::transparent);
    p.end();

    auto shadow = std::make_shared<KDecoration3::DecorationShadow>();
    shadow->setShadow(img);
    shadow->setPadding(QMarginsF(padSide, padTop, padSide, padBottom));
    shadow->setInnerShadowRect(winRect);
    return shadow;
}

// Process-wide read-only handle to `/dev/shm/libglass-<euid>` so KDecoration3 can
// align split-view titlebars seamlessly over apps with a left Liquid Glass sidebar.
const LibGlassShm *sharedGlassShm() {
    static const LibGlassShm *s_shm = []() -> const LibGlassShm * {
        char name[64];
        libglass_shm_name(name, sizeof(name));
        int fd = shm_open(name, O_RDONLY, 0);
        if (fd < 0) return nullptr;
        struct stat st {};
        if (fstat(fd, &st) != 0 || static_cast<size_t>(st.st_size) < sizeof(LibGlassShm)) {
            close(fd);
            return nullptr;
        }
        void *ptr = mmap(nullptr, sizeof(LibGlassShm), PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (ptr == MAP_FAILED) return nullptr;
        return static_cast<const LibGlassShm *>(ptr);
    }();
    return s_shm;
}

} // namespace

GlassDecoration::GlassDecoration(QObject *parent, const QVariantList &args)
    : KDecoration3::Decoration(parent, args)
{
}

GlassDecoration::~GlassDecoration() = default;

void GlassDecoration::loadConfig() {
    KSharedConfig::Ptr cfg = KSharedConfig::openConfig(QStringLiteral("kwinrc"));
    KConfigGroup decoGrp(cfg, QStringLiteral("org.kde.libglass"));
    KConfigGroup effGrp(cfg, QStringLiteral("Effect-libglass"));

    m_titleBarHeight  = std::clamp(decoGrp.readEntry("TitleBarHeight", 32.0), 26.0, 44.0);
    m_cornerRadius    = std::clamp(effGrp.readEntry("CornerRadius", 14.0), 0.0, 28.0);
    m_glassTitleBar   = decoGrp.readEntry("GlassTitleBar", false);
    m_unifiedTitleBar = decoGrp.readEntry("UnifiedTitleBar", true);
}

SidebarSplitInfo GlassDecoration::detectSidebarSplit() const {
    SidebarSplitInfo info {};
    const auto *win = window();
    const LibGlassShm *shm = sharedGlassShm();
    if (!win || !shm) return info;

    if (__atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE) != LIBGLASS_MAGIC
        || __atomic_load_n(&shm->version, __ATOMIC_ACQUIRE) != LIBGLASS_VERSION
        || __atomic_load_n(&shm->plugin_alive, __ATOMIC_ACQUIRE) != 1u) {
        return info;
    }

    const qreal clientW = win->width();
    const qreal clientH = win->height();
    if (clientW < 240.0 || clientH < 120.0) return info;

    for (uint32_t i = 0; i < LIBGLASS_MAX_REGIONS; ++i) {
        const LibGlassRegion *src = &shm->regions[i];
        int32_t pid = __atomic_load_n(&src->pid, __ATOMIC_ACQUIRE);
        if (pid <= 0) continue;

        LibGlassRegion copy {};
        bool ok = false;
        for (int attempt = 0; attempt < 4; ++attempt) {
            uint32_t s1 = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
            if (s1 & 1u) continue;
            std::memcpy(&copy, src, sizeof(LibGlassRegion));
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            uint32_t s2 = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
            if (s1 == s2) { ok = true; break; }
        }
        if (!ok) continue;
        if (!(copy.flags & LIBGLASS_FLAG_ACTIVE)) continue;
        if (copy.opacity <= 0.01f) continue;

        // Match left-docked full-height sidebar region for this window size
        if (copy.x > 2.5f || copy.y > 2.5f) continue;
        if (copy.w < 100.0f || copy.w > static_cast<float>(clientW) - 100.0f) continue;
        if (copy.win_w <= 1.0f || copy.win_h <= 1.0f) continue;
        if (std::fabs(copy.win_w - static_cast<float>(clientW)) > 16.0f) continue;
        if (std::fabs(copy.win_h - static_cast<float>(clientH)) > 48.0f) continue;
        if (copy.h < copy.win_h - 8.0f) continue;

        info.found   = true;
        info.width   = static_cast<qreal>(copy.w);
        info.isLight = (copy.flags & LIBGLASS_FLAG_LIGHT) != 0u;
        return info;
    }
    return info;
}

bool GlassDecoration::init() {
    loadConfig();
    setOpaque(false);

    auto *win = window();
    if (!win) {
        return false;
    }

    m_leftButtons = new KDecoration3::DecorationButtonGroup(
        KDecoration3::DecorationButtonGroup::Position::Left,
        this,
        &TrafficLightButton::create);
    m_leftButtons->setSpacing(2.0);

    m_rightButtons = new KDecoration3::DecorationButtonGroup(
        KDecoration3::DecorationButtonGroup::Position::Right,
        this,
        &TrafficLightButton::create);
    m_rightButtons->setSpacing(2.0);

    connect(win, &KDecoration3::DecoratedWindow::widthChanged, this, [this]() {
        updateButtonsGeometry();
        updateBlurAndRadius();
        update();
    });
    connect(win, &KDecoration3::DecoratedWindow::heightChanged, this, [this]() {
        updateBlurAndRadius();
        update();
    });
    connect(win, &KDecoration3::DecoratedWindow::maximizedChanged, this, [this]() {
        recalculateBorders();
        updateButtonsGeometry();
        updateBlurAndRadius();
        updateShadow();
        update();
    });
    connect(win, &KDecoration3::DecoratedWindow::activeChanged, this, [this]() {
        refreshSidebarSplit();
        updateShadow();
        update();
    });
    connect(win, &KDecoration3::DecoratedWindow::captionChanged, this, [this]() {
        update(titleBar());
    });
    connect(win, &KDecoration3::DecoratedWindow::paletteChanged, this, [this]() {
        update();
    });

    if (const auto s = settings()) {
        connect(s.get(), &KDecoration3::DecorationSettings::reconfigured, this, [this]() {
            loadConfig();
            recalculateBorders();
            updateButtonsGeometry();
            updateBlurAndRadius();
            updateShadow();
            update();
        });
        connect(s.get(), &KDecoration3::DecorationSettings::decorationButtonsLeftChanged, this, [this]() {
            updateButtonsGeometry();
            update();
        });
        connect(s.get(), &KDecoration3::DecorationSettings::decorationButtonsRightChanged, this, [this]() {
            updateButtonsGeometry();
            update();
        });
    }

    recalculateBorders();
    updateButtonsGeometry();
    updateBlurAndRadius();
    updateShadow();
    refreshSidebarSplit();

    // Apps publish their libglass SHM sidebar on their first rendered frame (shortly
    // after window creation); check a few times so the split titlebar syncs automatically.
    for (int ms : {150, 500, 1200, 2500}) {
        QTimer::singleShot(ms, this, [this]() { refreshSidebarSplit(); });
    }
    return true;
}

void GlassDecoration::refreshSidebarSplit() {
    const SidebarSplitInfo now = detectSidebarSplit();
    if (now.found != m_cachedSplit.found
        || std::fabs(now.width - m_cachedSplit.width) > 0.5
        || now.isLight != m_cachedSplit.isLight) {
        m_cachedSplit = now;
        update(titleBar());
    }
}

void GlassDecoration::setButtonGroupHovered(bool hovered) {
    if (m_buttonGroupHovered == hovered) return;
    m_buttonGroupHovered = hovered;
    update(titleBar());
}

void GlassDecoration::refreshButtonGroupHover() {
    bool anyHovered = false;
    auto checkGroup = [&](KDecoration3::DecorationButtonGroup *grp) {
        if (!grp) return;
        for (auto *btn : grp->buttons()) {
            if (btn && btn->isHovered()) {
                anyHovered = true;
                return;
            }
        }
    };
    checkGroup(m_leftButtons);
    if (!anyHovered) checkGroup(m_rightButtons);
    setButtonGroupHovered(anyHovered);
}

bool GlassDecoration::isLightSurface() const {
    const auto *win = window();
    if (!win) return false;
    const QColor base = win->palette().color(QPalette::Active, QPalette::Window);
    const qreal luma = 0.2126 * base.redF() + 0.7152 * base.greenF() + 0.0722 * base.blueF();
    return luma > 0.50;
}

QColor GlassDecoration::titleBarFillColor() const {
    const auto *win = window();
    if (!win) return QColor(22, 22, 26, 215);

    const bool active  = win->isActive();
    const bool isLight = isLightSurface();
    QColor base = m_unifiedTitleBar
        ? win->palette().color(active ? QPalette::Active : QPalette::Inactive, QPalette::Window)
        : win->color(active ? KDecoration3::ColorGroup::Active : KDecoration3::ColorGroup::Inactive,
                     KDecoration3::ColorRole::TitleBar);

    if (m_glassTitleBar) {
        // Dense, velvety macOS vibrant chrome — lets a refined whisper of deeply-blurred
        // backdrop warmth bleed through without ever looking like a cheap transparent strip.
        base.setAlphaF(active ? (isLight ? 0.80 : 0.78)
                              : (isLight ? 0.88 : 0.86));
    } else {
        base.setAlphaF(1.0);
    }
    return base;
}

QColor GlassDecoration::titleTextColor() const {
    const auto *win = window();
    const bool active = win && win->isActive();
    if (isLightSurface()) {
        return active ? QColor(24, 24, 28, 200) : QColor(24, 24, 28, 102);
    }
    return active ? QColor(242, 242, 246, 198) : QColor(242, 242, 246, 98);
}

void GlassDecoration::recalculateBorders() {
    const auto *win = window();
    const bool maximized = win && win->isMaximized();
    setBorders(QMarginsF(0.0, m_titleBarHeight, 0.0, 0.0));
    setResizeOnlyBorders(maximized ? QMarginsF(0, 0, 0, 0) : QMarginsF(6, 6, 6, 6));
}

void GlassDecoration::updateButtonsGeometry() {
    const auto *win = window();
    if (!win) return;

    const qreal w = size().width();
    const qreal h = m_titleBarHeight;
    setTitleBar(QRectF(0.0, 0.0, w, h));

    const qreal edgeInset = 12.0;

    if (m_leftButtons) {
        const qreal bh = m_leftButtons->geometry().height();
        const qreal y  = std::round((h - bh) * 0.5);
        m_leftButtons->setPos(QPointF(edgeInset, y));
    }

    if (m_rightButtons) {
        const qreal bw = m_rightButtons->geometry().width();
        const qreal bh = m_rightButtons->geometry().height();
        const qreal y  = std::round((h - bh) * 0.5);
        m_rightButtons->setPos(QPointF(std::max(0.0, w - bw - edgeInset), y));
    }
}

void GlassDecoration::updateBlurAndRadius() {
    const auto *win = window();
    const bool maximized = win && win->isMaximized();
    const qreal r = maximized ? 0.0 : m_cornerRadius;

    setBorderRadius(KDecoration3::BorderRadius(r, r, r, r));

    if (m_glassTitleBar && size().width() > 0 && m_titleBarHeight > 0) {
        setBlurRegion(QRegion(0, 0,
                              static_cast<int>(std::ceil(size().width())),
                              static_cast<int>(std::ceil(m_titleBarHeight))));
    } else {
        setBlurRegion(QRegion());
    }
}

void GlassDecoration::updateShadow() {
    const auto *win = window();
    if (!win || win->isMaximized()) {
        setShadow(nullptr);
        return;
    }
    setShadow(createMacShadow(win->isActive(), m_cornerRadius));
}

void GlassDecoration::paint(QPainter *painter, const QRectF &repaintArea) {
    const auto *win = window();
    if (!win) return;

    const QRectF bar = titleBar();
    if (!bar.intersects(repaintArea)) return;

    const bool maximized = win->isMaximized();
    const bool active    = win->isActive();
    const bool isLight   = isLightSurface();
    const qreal r        = maximized ? 0.0 : m_cornerRadius;
    const SidebarSplitInfo split = detectSidebarSplit();

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    if (split.found) {
        // macOS NSSplitViewController full-size-content-view style:
        //   - Left [0 .. sidebarW] paints the EXACT cupertino-kit sidebar overlay tint
        //     (`0x0C0C0E38` dark / `0xF7F7F976` light) so the compositor's full-height
        //     Liquid Glass sidebar rises seamlessly behind the traffic lights with ZERO seam.
        //   - Right [sidebarW .. right] paints solid unified content chrome matching the canvas.
        const qreal splitX = std::clamp(split.width, 64.0, bar.width() - 64.0);

        QPainterPath leftPath;
        if (r > 0.5) {
            leftPath.moveTo(bar.left(), bar.bottom());
            leftPath.lineTo(bar.left(), bar.top() + r);
            leftPath.quadTo(bar.left(), bar.top(), bar.left() + r, bar.top());
            leftPath.lineTo(splitX, bar.top());
            leftPath.lineTo(splitX, bar.bottom());
            leftPath.closeSubpath();
        } else {
            leftPath.addRect(QRectF(bar.left(), bar.top(), splitX - bar.left(), bar.height()));
        }
        const QColor sidebarOverlay = split.isLight
            ? QColor(0xF7, 0xF7, 0xF9, 0x76)
            : QColor(0x0C, 0x0C, 0x0E, 0x38);
        painter->fillPath(leftPath, sidebarOverlay);

        QPainterPath rightPath;
        if (r > 0.5) {
            rightPath.moveTo(splitX, bar.bottom());
            rightPath.lineTo(splitX, bar.top());
            rightPath.lineTo(bar.right() - r, bar.top());
            rightPath.quadTo(bar.right(), bar.top(), bar.right(), bar.top() + r);
            rightPath.lineTo(bar.right(), bar.bottom());
            rightPath.closeSubpath();
        } else {
            rightPath.addRect(QRectF(splitX, bar.top(), bar.right() - splitX, bar.height()));
        }

        // Match dark obsidian / light canvas seamlessly (zero seam into content pane)
        QColor contentBg = split.isLight
            ? QColor(246, 246, 248, 255)
            : QColor(14, 14, 16, 255);
        painter->fillPath(rightPath, contentBg);

        // Exact cupertino-kit 1px vertical sidebar divider (`Color::WHITE.alpha(0.11)` at right edge of sidebar)
        painter->setPen(QPen(split.isLight ? QColor(0, 0, 0, 22) : QColor(255, 255, 255, 28), 1.0));
        painter->drawLine(QPointF(splitX - 0.5, bar.top()),
                          QPointF(splitX - 0.5, bar.bottom()));

        // Centered title cleanly inside the right content header
        const QString caption = win->caption();
        if (!caption.isEmpty()) {
            const qreal rightPad = m_rightButtons ? (bar.width() - m_rightButtons->geometry().left() + 14.0) : 16.0;
            const QRectF textRect(splitX + 16.0, bar.top(),
                                  std::max(0.0, bar.width() - splitX - 16.0 - rightPad), bar.height());
            if (textRect.width() > 32.0) {
                QFont titleFont = settings() ? settings()->font() : QFont(QStringLiteral("Inter"));
                titleFont.setPixelSize(13);
                titleFont.setWeight(QFont::Medium);
                painter->setFont(titleFont);
                QColor tc = split.isLight
                    ? (active ? QColor(24, 24, 28, 195) : QColor(24, 24, 28, 95))
                    : (active ? QColor(240, 240, 244, 185) : QColor(240, 240, 244, 90));
                painter->setPen(tc);
                const QFontMetricsF fm(titleFont);
                painter->drawText(textRect, Qt::AlignCenter | Qt::TextSingleLine,
                                  fm.elidedText(caption, Qt::ElideRight, textRect.width()));
            }
        }
    } else {
        // Clean, solid unified macOS titlebar (no glass blur behind regular titlebars)
        QPainterPath titlePath;
        if (r > 0.5) {
            titlePath.moveTo(bar.left(), bar.bottom());
            titlePath.lineTo(bar.left(), bar.top() + r);
            titlePath.quadTo(bar.left(), bar.top(), bar.left() + r, bar.top());
            titlePath.lineTo(bar.right() - r, bar.top());
            titlePath.quadTo(bar.right(), bar.top(), bar.right(), bar.top() + r);
            titlePath.lineTo(bar.right(), bar.bottom());
            titlePath.closeSubpath();
        } else {
            titlePath.addRect(bar);
        }

        painter->fillPath(titlePath, titleBarFillColor());

        // Whisper-thin 1px bottom hairline for crisp separation from content
        painter->setPen(QPen(isLight ? QColor(0, 0, 0, 18) : QColor(255, 255, 255, 14), 1.0));
        painter->drawLine(QPointF(bar.left(), bar.bottom() - 0.5),
                          QPointF(bar.right(), bar.bottom() - 0.5));

        // Centered Apple-style window title
        const QString caption = win->caption();
        if (!caption.isEmpty()) {
            const qreal leftReserved  = m_leftButtons  ? (m_leftButtons->geometry().right() + 14.0) : 16.0;
            const qreal rightReserved = m_rightButtons ? (bar.width() - m_rightButtons->geometry().left() + 14.0) : 16.0;
            const qreal symMargin     = std::max(leftReserved, rightReserved);

            QRectF textRect = bar.adjusted(symMargin, 0.0, -symMargin, 0.0);
            if (textRect.width() < 60.0) {
                textRect = bar.adjusted(leftReserved, 0.0, -rightReserved, 0.0);
            }

            if (textRect.width() > 24.0) {
                QFont titleFont = settings() ? settings()->font() : QFont(QStringLiteral("Inter"));
                titleFont.setPixelSize(13);
                titleFont.setWeight(QFont::Medium);
                painter->setFont(titleFont);
                painter->setPen(titleTextColor());

                const QFontMetricsF fm(titleFont);
                const QString elided = fm.elidedText(caption, Qt::ElideRight, textRect.width());
                painter->drawText(textRect, Qt::AlignCenter | Qt::TextSingleLine, elided);
            }
        }
    }

    // Traffic lights & window controls
    if (m_leftButtons)  m_leftButtons->paint(painter, repaintArea);
    if (m_rightButtons) m_rightButtons->paint(painter, repaintArea);

    painter->restore();
}

} // namespace LibGlassKde

K_PLUGIN_FACTORY_WITH_JSON(
    LibGlassDecorationFactory,
    "metadata.json",
    registerPlugin<LibGlassKde::GlassDecoration>();
)

#include "glass_decoration.moc"
