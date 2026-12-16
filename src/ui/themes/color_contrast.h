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

#include <QColor>
#include <cmath>

namespace ui::themes {

inline double relativeLuminance(const QColor &color) {
    const auto linear = [](double channel) {
        return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) +
        0.0722 * linear(color.blueF());
}

inline double contrastRatio(const QColor &foreground, const QColor &background) {
    const double fg = relativeLuminance(foreground);
    const double bg = relativeLuminance(background);
    return (qMax(fg, bg) + 0.05) / (qMin(fg, bg) + 0.05);
}

inline QColor readableTextColor(const QColor &color, const QColor &background) {
    constexpr double minimum = 4.5;
    const QColor base(color.rgb());
    if (contrastRatio(base, background) >= minimum)
        return base;

    // Keep as much of the original hue as possible while reaching the contrast target.
    const int endpoint = contrastRatio(Qt::white, background) >= contrastRatio(Qt::black, background) ? 255 : 0;
    double low = 0.0;
    double high = 1.0;
    QColor result(endpoint, endpoint, endpoint);
    for (int step = 0; step < 8; ++step) {
        const double mix = (low + high) / 2.0;
        const auto channel = [mix, endpoint](int value) {
            return qRound(value + (endpoint - value) * mix);
        };
        // Test the same 8-bit RGB value that will be written into the HTML.
        const QColor candidate(channel(base.red()), channel(base.green()), channel(base.blue()));
        if (contrastRatio(candidate, background) >= minimum) {
            result = candidate;
            high = mix;
        } else {
            low = mix;
        }
    }
    return result;
}

} // namespace ui::themes
