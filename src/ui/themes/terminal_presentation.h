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

#include "terminal_theme.h"
#include <QImage>

class QPainter;

namespace ui::themes {

QImage loadTerminalBackgroundImage(const TerminalTheme &theme);
void paintTerminalBackgroundImage(QPainter &painter, const QRect &bounds, const QImage &image,
                                  TerminalTheme::BackgroundImageLayout layout, double opacity);

struct TerminalCrtSettings {
    double scanlineIntensity = 0.0;
    double glowRadius = 0.0;
    double curvature = 0.0;
    double phosphorBloom = 0.0;
    QColor glowColor{Qt::green};
};

// Return the reduced-resolution bloom texture. The paint pass scales it to
// the presentation bounds with the same filtering as the live overlay.
QImage terminalBloomImage(const QImage &content);
void paintTerminalCrt(QPainter &painter, const QRect &bounds, const TerminalCrtSettings &settings,
                      const QImage &bloom = {});

} // namespace ui::themes
