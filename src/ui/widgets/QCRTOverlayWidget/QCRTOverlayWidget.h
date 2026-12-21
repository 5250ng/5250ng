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

#pragma once

#include "ui/themes/terminal_presentation.h"
#include <QColor>
#include <QImage>
#include <QPointer>
#include <QWidget>

namespace ui::widgets {

class Q5250ScreenWidget;

// Transparent overlay widget that renders CRT post-processing effects
// (scanlines, phosphor bloom, glow, curvature vignette) over the entire parent area.
// Must be raised above siblings and resized to match the parent.
class QCRTOverlayWidget : public QWidget {
    Q_OBJECT
  public:
    QCRTOverlayWidget(QWidget *parent, Q5250ScreenWidget *display);

    void setEnabled(bool enabled);
    void setScanlineIntensity(double intensity);
    void setGlowRadius(double radius);
    void setGlowColor(const QColor &color);
    void setCurvature(double curvature);
    void setPhosphorBloom(double bloom);

    // Call when underlying content changes so bloom cache is invalidated
    void invalidateBloom();

  protected:
    void paintEvent(QPaintEvent *event) override;

  private:
    QImage grabForBloom();
    QPointer<Q5250ScreenWidget> m_display;

    bool m_enabled = false;
    ui::themes::TerminalCrtSettings m_settings;

    // Bloom cache
    QImage m_bloomCache;
    QSize m_bloomBounds;
    bool m_bloomDirty = true;
    bool m_painting = false; // recursion guard for grab
};

} // namespace ui::widgets
