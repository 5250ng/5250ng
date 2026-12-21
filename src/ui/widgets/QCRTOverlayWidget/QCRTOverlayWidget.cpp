// 5250ng - A modern IBM TN5250 terminal emulator                                                                                                                                                            
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)                                                                                                                                                          
//                                                                                                                                                                                                           
// This program is free software: you can redistribute it and/or modify                                                                                                                                      
// it under the terms of the GNU General Public License as published by                                                                                                                                      
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.                                                                                                                                                                       
//                                                                                                                                                                                                           
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include "QCRTOverlayWidget.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include <QPainter>

namespace ui::widgets {

QCRTOverlayWidget::QCRTOverlayWidget(QWidget *parent, Q5250ScreenWidget *display)
    : QWidget(parent), m_display(display) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_TranslucentBackground);
    setFocusPolicy(Qt::NoFocus);
}

void QCRTOverlayWidget::setEnabled(bool enabled) {
    if (m_enabled == enabled) return;
    m_enabled = enabled;
    setVisible(m_enabled);
    m_bloomDirty = true;
    update();
}

void QCRTOverlayWidget::setScanlineIntensity(double intensity) {
    m_settings.scanlineIntensity = intensity;
    update();
}

void QCRTOverlayWidget::setGlowRadius(double radius) {
    m_settings.glowRadius = radius;
    update();
}

void QCRTOverlayWidget::setGlowColor(const QColor &color) {
    m_settings.glowColor = color;
    update();
}

void QCRTOverlayWidget::setCurvature(double curvature) {
    m_settings.curvature = curvature;
    update();
}

void QCRTOverlayWidget::setPhosphorBloom(double bloom) {
    m_settings.phosphorBloom = bloom;
    m_bloomDirty = true;
    update();
}

void QCRTOverlayWidget::invalidateBloom() {
    m_bloomDirty = true;
}

// Keep link highlights out of the cached bloom shared by live and captured paint.
QImage QCRTOverlayWidget::grabForBloom() {
    QWidget *parent = parentWidget();
    if (!parent)
        return {};

    m_painting = true;
    hide();
    const QImage content = (m_display ? m_display->grabSessionImage(*parent) : parent->grab()).toImage();
    show();
    raise();
    m_painting = false;
    return ui::themes::terminalBloomImage(content);
}

void QCRTOverlayWidget::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    if (!m_enabled || m_painting)
        return;

    if (m_settings.phosphorBloom > 0.01
        && (m_bloomDirty || m_bloomCache.isNull() || m_bloomBounds != size())) {
        m_bloomCache = grabForBloom();
        m_bloomBounds = size();
        m_bloomDirty = false;
    }
    QPainter painter(this);
    ui::themes::paintTerminalCrt(painter, rect(), m_settings, m_bloomCache);
}

} // namespace ui::widgets
