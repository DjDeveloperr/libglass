// SPDX-License-Identifier: MIT
#include "glass_decoration.h"
#include "traffic_light_button.h"

#include <KDecoration3/DecoratedWindow>
#include <KDecoration3/DecorationSettings>
#include <KDecoration3/DecorationShadow>

#include <KConfigGroup>
#include <KPluginFactory>
#include <KSharedConfig>

#include <QFont>
#include <QFontMetricsF>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <algorithm>
#include <cmath>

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
    shadow->setInnerShadowRect(QRectF(winRect.center(), QSizeF(1, 1)));
    return shadow;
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

    m_titleBarHeight  = std::clamp(decoGrp.readEntry("TitleBarHeight", 32), 26, 48);
    m_cornerRadius    = std::clamp(effGrp.readEntry("CornerRadius", 14), 0, 24);
    if (settings()) m_titleBarHeight = std::max(m_titleBarHeight, std::ceil(QFontMetricsF(settings()->font()).height()) + 8);
    m_glassTitleBar   = decoGrp.readEntry("GlassTitleBar", false);
    m_unifiedTitleBar = decoGrp.readEntry("UnifiedTitleBar", true);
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

    for (auto *group : {m_leftButtons, m_rightButtons}) {
        connect(group, &KDecoration3::DecorationButtonGroup::geometryChanged, this, [this]() {
            updateButtonsGeometry();
            update(titleBar());
        }, Qt::QueuedConnection);
    }
    connect(win, &KDecoration3::DecoratedWindow::resizeableChanged, this, [this]() { recalculateBorders(); });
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

    return true;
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
    const QColor base = titleBarFillColor();
    const qreal luma = 0.2126 * base.redF() + 0.7152 * base.greenF() + 0.0722 * base.blueF();
    return luma > 0.50;
}

QColor GlassDecoration::titleBarFillColor() const {
    const auto *win = window();
    if (!win) return QColor(22, 22, 26, 215);

    const bool active  = win->isActive();
    QColor base = m_unifiedTitleBar
        ? win->palette().color(active ? QPalette::Active : QPalette::Inactive, QPalette::Window)
        : win->color(active ? KDecoration3::ColorGroup::Active : KDecoration3::ColorGroup::Inactive,
                     KDecoration3::ColorRole::TitleBar);

    if (m_glassTitleBar) {
        // Dense, velvety macOS vibrant chrome — lets a refined whisper of deeply-blurred
        // backdrop warmth bleed through without ever looking like a cheap transparent strip.
        base.setAlphaF(active ? 0.90 : 0.96);
    } else {
        base.setAlphaF(1.0);
    }
    return base;
}

QColor GlassDecoration::titleTextColor() const {
    const auto *win = window();
    const bool active = win && win->isActive();
    if (isLightSurface()) {
        return active ? QColor(24, 24, 28, 200) : QColor(24, 24, 28, 158);
    }
    return active ? QColor(242, 242, 246, 198) : QColor(242, 242, 246, 158);
}

void GlassDecoration::recalculateBorders() {
    const auto *win = window();
    const bool maximized = win && win->isMaximized();
    setBorders(QMarginsF(0.0, m_titleBarHeight, 0.0, 0.0));
    setResizeOnlyBorders(maximized || !win || !win->isResizeable() ? QMarginsF(0, 0, 0, 0) : QMarginsF(6, 6, 6, 6));
}

void GlassDecoration::updateButtonsGeometry() {
    const auto *win = window();
    if (!win) return;

    const qreal w = size().width();
    const qreal h = m_titleBarHeight;
    setTitleBar(QRectF(0.0, 0.0, w, h));

    const qreal groupWidth = m_leftButtons->geometry().width() + m_rightButtons->geometry().width();
    const qreal edgeInset = std::clamp((w - groupWidth) / 2, 0.0, 12.0);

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
    const qreal r = maximized ? 0.0 : std::min(m_cornerRadius, size().width() / 2);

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
    const bool isLight   = isLightSurface();
    const qreal r        = maximized ? 0.0 : std::min(m_cornerRadius, bar.width() / 2);

    painter->save();
    painter->setClipRect(repaintArea.intersected(bar), Qt::IntersectClip);
    painter->setRenderHint(QPainter::Antialiasing, true);

    {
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
            const qreal leftReserved  = !m_leftButtons->geometry().isEmpty() ? (m_leftButtons->geometry().right() + 14.0) : 16.0;
            const qreal rightReserved = !m_rightButtons->geometry().isEmpty() ? (bar.width() - m_rightButtons->geometry().left() + 14.0) : 16.0;
            const qreal symMargin     = std::max(leftReserved, rightReserved);

            QRectF textRect = bar.adjusted(symMargin, 0.0, -symMargin, 0.0);
            if (textRect.width() < 60.0) {
                textRect = bar.adjusted(leftReserved, 0.0, -rightReserved, 0.0);
            }

            if (textRect.width() > 24.0) {
                QFont titleFont = settings() ? settings()->font() : QFont(QStringLiteral("Inter"));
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
