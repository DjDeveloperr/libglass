/*
 * traffic_light_button.cpp — Authentic macOS Sequoia/Tahoe traffic lights with
 * group-hover glyph reveal, unfocused graphite dimming, and crisp vector icons.
 *
 * SPDX-License-Identifier: MIT
 */

#include "traffic_light_button.h"
#include "glass_decoration.h"

#include <KDecoration3/DecoratedWindow>

#include <QColor>
#include <QHoverEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>

namespace LibGlassKde {

TrafficLightButton::TrafficLightButton(KDecoration3::DecorationButtonType type,
                                       GlassDecoration *decoration,
                                       QObject *parent)
    : KDecoration3::DecorationButton(type, decoration, parent)
    , m_deco(decoration)
{
    const qreal hitSize  = 20.0;
    setGeometry(QRectF(0, 0, hitSize, hitSize));
}

TrafficLightButton *TrafficLightButton::create(KDecoration3::DecorationButtonType type,
                                               KDecoration3::Decoration *decoration,
                                               QObject *parent) {
    auto *glassDeco = qobject_cast<GlassDecoration *>(decoration);
    if (!glassDeco) {
        return nullptr;
    }

    auto *win = glassDeco->window();
    if (!win) {
        return nullptr;
    }

    // KDecoration tracks capability changes, action dispatch and visibility.
    // A window can become maximizable after its initial configure.
    if (type == KDecoration3::DecorationButtonType::Custom) return nullptr;
    return new TrafficLightButton(type, glassDeco, parent);
}

void TrafficLightButton::hoverEnterEvent(QHoverEvent *event) {
    KDecoration3::DecorationButton::hoverEnterEvent(event);
    if (m_deco) {
        m_deco->setButtonGroupHovered(true);
    }
}

void TrafficLightButton::hoverLeaveEvent(QHoverEvent *event) {
    KDecoration3::DecorationButton::hoverLeaveEvent(event);
    if (m_deco) {
        m_deco->refreshButtonGroupHover();
    }
}

void TrafficLightButton::paint(QPainter *painter, const QRectF &repaintArea) {
    Q_UNUSED(repaintArea);
    if (!m_deco || !m_deco->window() || !isVisible() || type() == KDecoration3::DecorationButtonType::Spacer) return;

    const auto *win        = m_deco->window();
    const bool  active     = win->isActive();
    const bool  groupHover = m_deco->isButtonGroupHovered();
    const bool  pressed    = isPressed();
    const bool  isLight    = m_deco->isLightSurface();

    // Base macOS traffic light fill, ring, and glyph colors
    QColor fill;
    QColor ring;
    QColor glyph;

    switch (type()) {
    case KDecoration3::DecorationButtonType::Close:
        fill  = QColor(0xFF, 0x5F, 0x57);
        ring  = QColor(0xE0, 0x44, 0x3E);
        glyph = QColor(0x4D, 0x00, 0x00, 215);
        break;
    case KDecoration3::DecorationButtonType::Minimize:
        fill  = QColor(0xFE, 0xBC, 0x2E);
        ring  = QColor(0xD8, 0x9E, 0x24);
        glyph = QColor(0x63, 0x40, 0x00, 215);
        break;
    case KDecoration3::DecorationButtonType::Maximize:
        fill  = QColor(0x28, 0xC8, 0x40);
        ring  = QColor(0x1A, 0xAB, 0x29);
        glyph = QColor(0x00, 0x4B, 0x0D, 215);
        break;
    case KDecoration3::DecorationButtonType::KeepAbove:
        fill  = isChecked() ? QColor(0x0A, 0x84, 0xFF) : QColor(0x8E, 0x8E, 0x93);
        ring  = fill.darker(118);
        glyph = QColor(0xFF, 0xFF, 0xFF, 225);
        break;
    case KDecoration3::DecorationButtonType::KeepBelow:
        fill  = isChecked() ? QColor(0xAF, 0x52, 0xDE) : QColor(0x8E, 0x8E, 0x93);
        ring  = fill.darker(118);
        glyph = QColor(0xFF, 0xFF, 0xFF, 225);
        break;
    default:
        fill  = isLight ? QColor(0, 0, 0, 42) : QColor(255, 255, 255, 48);
        ring  = isLight ? QColor(0, 0, 0, 58) : QColor(255, 255, 255, 64);
        glyph = isLight ? QColor(0, 0, 0, 175) : QColor(255, 255, 255, 195);
        break;
    }

    // Unfocused windows dim traffic lights to translucent graphite unless hovered
    if (!isEnabled() || (!active && !groupHover)) {
        fill = isLight ? QColor(0, 0, 0, 34) : QColor(255, 255, 255, 44);
        ring = isLight ? QColor(0, 0, 0, 46) : QColor(255, 255, 255, 58);
    } else if (pressed) {
        fill = fill.darker(122);
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    const QRectF  g = geometry();
    const QPointF c = g.center();
    const qreal   r = 6.0; // Authentic 12pt macOS traffic light diameter

    // Traffic light disc
    painter->setPen(QPen(ring, 0.75));
    painter->setBrush(fill);
    painter->drawEllipse(c, r, r);

    // Subtle specular top crescent on active / hovered traffic lights
    if (active || groupHover) {
        QLinearGradient sheen(c.x(), c.y() - r, c.x(), c.y());
        sheen.setColorAt(0.0, QColor(255, 255, 255, 58));
        sheen.setColorAt(1.0, QColor(255, 255, 255, 0));
        painter->setPen(Qt::NoPen);
        painter->setBrush(sheen);
        painter->drawEllipse(c, r - 0.5, r - 0.5);
    }

    // macOS group-hover vector glyphs
    using Button = KDecoration3::DecorationButtonType;
    if (groupHover || (type() != Button::Close && type() != Button::Minimize && type() != Button::Maximize)) {
        QPen glyphPen(glyph, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        painter->setPen(glyphPen);
        painter->setBrush(Qt::NoBrush);

        switch (type()) {
        case KDecoration3::DecorationButtonType::Close: {
            const qreal d = 2.65;
            painter->drawLine(QPointF(c.x() - d, c.y() - d), QPointF(c.x() + d, c.y() + d));
            painter->drawLine(QPointF(c.x() + d, c.y() - d), QPointF(c.x() - d, c.y() + d));
            break;
        }
        case KDecoration3::DecorationButtonType::Minimize: {
            const qreal d = 3.1;
            painter->drawLine(QPointF(c.x() - d, c.y()), QPointF(c.x() + d, c.y()));
            break;
        }
        case KDecoration3::DecorationButtonType::Maximize: {
            // Crisp diagonal expand/restore triangles like macOS zoom button
            painter->setPen(Qt::NoPen);
            painter->setBrush(glyph);
            const qreal d = 2.75;
            if (win->isMaximized()) {
                // Inward arrows when already maximized
                QPainterPath p1;
                p1.moveTo(c.x() - 0.3, c.y() - 0.3);
                p1.lineTo(c.x() - d,   c.y() - 0.3);
                p1.lineTo(c.x() - 0.3, c.y() - d);
                p1.closeSubpath();
                painter->drawPath(p1);

                QPainterPath p2;
                p2.moveTo(c.x() + 0.3, c.y() + 0.3);
                p2.lineTo(c.x() + d,   c.y() + 0.3);
                p2.lineTo(c.x() + 0.3, c.y() + d);
                p2.closeSubpath();
                painter->drawPath(p2);
            } else {
                // Outward top-left / bottom-right triangles
                QPainterPath p1;
                p1.moveTo(c.x() - d, c.y() - d);
                p1.lineTo(c.x() + 0.6, c.y() - d);
                p1.lineTo(c.x() - d, c.y() + 0.6);
                p1.closeSubpath();
                painter->drawPath(p1);

                QPainterPath p2;
                p2.moveTo(c.x() + d, c.y() + d);
                p2.lineTo(c.x() - 0.6, c.y() + d);
                p2.lineTo(c.x() + d, c.y() - 0.6);
                p2.closeSubpath();
                painter->drawPath(p2);
            }
            break;
        }
        case KDecoration3::DecorationButtonType::KeepAbove: {
            const qreal d = 2.4;
            painter->drawLine(QPointF(c.x() - d, c.y() + 1.0), QPointF(c.x(), c.y() - 1.6));
            painter->drawLine(QPointF(c.x(), c.y() - 1.6), QPointF(c.x() + d, c.y() + 1.0));
            break;
        }
        case KDecoration3::DecorationButtonType::KeepBelow: {
            const qreal d = 2.4;
            painter->drawLine(QPointF(c.x() - d, c.y() - 1.0), QPointF(c.x(), c.y() + 1.6));
            painter->drawLine(QPointF(c.x(), c.y() + 1.6), QPointF(c.x() + d, c.y() - 1.0));
            break;
        }
        default: {
            if (type() == Button::Menu || type() == Button::ApplicationMenu) {
                for (int y : {-2, 0, 2}) painter->drawLine(c + QPointF(-3, y), c + QPointF(3, y));
            } else if (type() == Button::ContextHelp) {
                QFont font = painter->font();
                font.setPixelSize(10);
                painter->setFont(font);
                painter->drawText(g, Qt::AlignCenter, QStringLiteral("?"));
            } else {
                painter->drawEllipse(c, 2.5, 2.5);
                if (isChecked()) painter->drawPoint(c);
            }
            break;
        }
        }
    }

    painter->restore();
}

} // namespace LibGlassKde
