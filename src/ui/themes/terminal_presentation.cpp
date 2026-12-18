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

#include "terminal_presentation.h"

#include <QPainter>

namespace ui::themes {

QImage loadTerminalBackgroundImage(const TerminalTheme &theme) {
    if (theme.backgroundMode != TerminalTheme::Image)
        return {};
    QImage image;
    if (!theme.backgroundImagePath.isEmpty())
        image.load(theme.backgroundImagePath);
    if (image.isNull() && !theme.backgroundImageData.isEmpty())
        image.loadFromData(theme.backgroundImageData);
    return image;
}

void paintTerminalBackgroundImage(QPainter &painter, const QRect &bounds, const QImage &image,
                                  TerminalTheme::BackgroundImageLayout layout, double opacity) {
    if (image.isNull() || bounds.isEmpty() || opacity <= 0.0)
        return;

    painter.save();
    painter.setClipRect(bounds, Qt::IntersectClip);
    painter.setOpacity(qBound(0.0, opacity, 1.0));
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    if (layout == TerminalTheme::Tile) {
        QBrush tile;
        tile.setTextureImage(image);
        painter.setBrushOrigin(bounds.topLeft());
        painter.fillRect(bounds, tile);
    } else {
        QRect target = bounds;
        if (layout != TerminalTheme::Stretch) {
            const QSize naturalSize = image.deviceIndependentSize().toSize();
            target.setSize(layout == TerminalTheme::Fit
                ? naturalSize.scaled(bounds.size(), Qt::KeepAspectRatio) : naturalSize);
            target.moveCenter(bounds.center());
        }
        painter.drawImage(target, image);
    }
    painter.restore();
}

QImage terminalBloomImage(const QImage &content) {
    if (content.isNull())
        return {};
    const auto reducedSize = [](const QSize &size) {
        return QSize(qMax(1, size.width() / 4), qMax(1, size.height() / 4));
    };
    QImage reduced = content.scaled(reducedSize(content.size()), Qt::IgnoreAspectRatio,
                                    Qt::SmoothTransformation);
    return reduced.scaled(reducedSize(reduced.size()), Qt::IgnoreAspectRatio,
                          Qt::SmoothTransformation);
}

void paintTerminalCrt(QPainter &painter, const QRect &bounds, const TerminalCrtSettings &settings,
                      const QImage &bloom) {
    if (bounds.isEmpty())
        return;
    painter.save();
    painter.setClipRect(bounds, Qt::IntersectClip);

    if (settings.phosphorBloom > 0.01 && !bloom.isNull()) {
        painter.save();
        painter.setCompositionMode(QPainter::CompositionMode_Plus);
        painter.setOpacity(settings.phosphorBloom * 0.7);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(bounds, bloom);
        painter.restore();
    }

    if (settings.scanlineIntensity > 0.01) {
        const QColor scanline(0, 0, 0, int(settings.scanlineIntensity * 180));
        for (int y = bounds.top(); y <= bounds.bottom(); y += 2)
            painter.fillRect(bounds.left(), y, bounds.width(), 1, scanline);
    }

    const int diameter = qMax(bounds.width(), bounds.height());
    if (settings.glowRadius > 0.01) {
        QColor glow = settings.glowColor;
        glow.setAlpha(int(settings.glowRadius * 40));
        QRadialGradient gradient(bounds.center(), diameter * 0.7);
        gradient.setColorAt(0.0, glow);
        gradient.setColorAt(1.0, Qt::transparent);
        painter.setCompositionMode(QPainter::CompositionMode_Plus);
        painter.fillRect(bounds, gradient);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    }

    if (settings.curvature > 0.01) {
        QRadialGradient vignette(bounds.center(), diameter * 0.6);
        vignette.setColorAt(0.0, Qt::transparent);
        vignette.setColorAt(0.7, Qt::transparent);
        vignette.setColorAt(1.0, QColor(0, 0, 0, int(settings.curvature * 255)));
        painter.fillRect(bounds, vignette);
    }
    painter.restore();
}

} // namespace ui::themes
