/*
 * glass_decoration.h — KDecoration3 macOS Unified Liquid Glass window decoration.
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <KDecoration3/Decoration>
#include <KDecoration3/DecorationButtonGroup>

#include <QColor>
#include <QVariantList>
#include <memory>

namespace LibGlassKde {

struct SidebarSplitInfo {
    bool  found   = false;
    qreal width   = 0.0;
    bool  isLight = false;
};

class GlassDecoration : public KDecoration3::Decoration {
    Q_OBJECT

public:
    explicit GlassDecoration(QObject *parent = nullptr, const QVariantList &args = QVariantList());
    ~GlassDecoration() override;

    bool init() override;
    void paint(QPainter *painter, const QRectF &repaintArea) override;

    bool isButtonGroupHovered() const { return m_buttonGroupHovered; }
    void setButtonGroupHovered(bool hovered);
    void refreshButtonGroupHover();
    bool isLightSurface() const;

private:
    void loadConfig();
    void recalculateBorders();
    void updateButtonsGeometry();
    void updateBlurAndRadius();
    void updateShadow();
    void refreshSidebarSplit();
    SidebarSplitInfo detectSidebarSplit() const;

    QColor titleBarFillColor() const;
    QColor titleTextColor() const;

    KDecoration3::DecorationButtonGroup *m_leftButtons  = nullptr;
    KDecoration3::DecorationButtonGroup *m_rightButtons = nullptr;

    qreal m_titleBarHeight     = 32.0;
    qreal m_cornerRadius       = 14.0;
    bool  m_glassTitleBar      = false;
    bool  m_unifiedTitleBar    = true;
    bool  m_buttonGroupHovered = false;
    SidebarSplitInfo m_cachedSplit {};
};

} // namespace LibGlassKde
