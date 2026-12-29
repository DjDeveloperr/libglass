/*
 * traffic_light_button.h — Authentic macOS traffic-light window control button
 * for KDecoration3 (`org.kde.libglass`).
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <KDecoration3/DecorationButton>

namespace LibGlassKde {

class GlassDecoration;

class TrafficLightButton : public KDecoration3::DecorationButton {
    Q_OBJECT

public:
    TrafficLightButton(KDecoration3::DecorationButtonType type,
                       GlassDecoration *decoration,
                       QObject *parent = nullptr);
    ~TrafficLightButton() override = default;

    static TrafficLightButton *create(KDecoration3::DecorationButtonType type,
                                      KDecoration3::Decoration *decoration,
                                      QObject *parent = nullptr);

    void paint(QPainter *painter, const QRectF &repaintArea) override;

protected:
    void hoverEnterEvent(QHoverEvent *event) override;
    void hoverLeaveEvent(QHoverEvent *event) override;

private:
    GlassDecoration *m_deco = nullptr;
};

} // namespace LibGlassKde
