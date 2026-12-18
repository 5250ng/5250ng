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

#include "Q5250ScreenWidget.h"
#include <QApplication>
#include <QClipboard>
#include <QDebug>
#include <QFocusEvent>
#include <QFontInfo>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QtMath>

namespace ui::widgets {

// Fixed cell aspect ratio
// This gives identical cell proportions on all platforms regardless of
// font metric differences between Windows and Linux rasterizers.
static constexpr double kCellAspectRatio = 1.0 / 1.9; // width / height

QSize Q5250ScreenWidget::sizeHint() const {
    if (m_screenBuffer) {
        QFontMetrics fm(m_font);
        int cellWidth = fm.horizontalAdvance('M');
        int cellHeight = fm.height();
        const QSize grid = displayedGridSize();
        return QSize(cellWidth * grid.width(), cellHeight * grid.height());
    }
    return QSize(640, 480);
}

QSize Q5250ScreenWidget::minimumSizeHint() const {
    return QSize(100, 100);
}

/**
 * Compute character cell size and font scaling to fit the widget dimensions.
 *
 * In Packed mode, the cell aspect ratio is fixed and the grid is centered
 * within the widget (some horizontal or vertical space is unused).
 *
 * In Wide mode, cells are stretched to fill the entire widget width and height.
 * The font fits the cell height and width in both modes.
 */
void Q5250ScreenWidget::calculateCellSize(QSize pixelSize) {
    if (!m_screenBuffer) {
        return;
    }

    const QSize widgetSize = pixelSize.isValid() ? pixelSize : size();
    if (widgetSize.width() <= 0 || widgetSize.height() <= 0) {
        QFontMetrics fm(m_appearance.baseFont);
        m_cellSize = QSize(fm.horizontalAdvance('M'), fm.height());
        m_font = m_appearance.baseFont;
        return;
    }

    const QSize grid = displayedGridSize();
    const int cols = grid.width();
    const int rows = grid.height();

    if (cols <= 0 || rows <= 0) {
        QFontMetrics fm(m_appearance.baseFont);
        m_cellSize = QSize(fm.horizontalAdvance('M'), fm.height());
        m_font = m_appearance.baseFont;
        return;
    }

    if (m_appearance.gridMode == ui::themes::TerminalTheme::Wide) {
        // Wide mode: cells fill the entire widget
        m_cellWidthF = static_cast<qreal>(widgetSize.width()) / cols;
        m_cellHeightF = static_cast<qreal>(widgetSize.height()) / rows;
        if (m_cellWidthF < 1.0) m_cellWidthF = 1.0;
        if (m_cellHeightF < 1.0) m_cellHeightF = 1.0;
    } else {
        // Packed mode: preserve cell aspect ratio
        double idealCellWidth = static_cast<double>(widgetSize.width()) / cols;
        double idealCellHeight = static_cast<double>(widgetSize.height()) / rows;

        double cellAspectRatio = idealCellWidth / idealCellHeight;

        double finalCellWidth, finalCellHeight;
        if (cellAspectRatio > kCellAspectRatio) {
            finalCellHeight = idealCellHeight;
            finalCellWidth = finalCellHeight * kCellAspectRatio;
        } else {
            finalCellWidth = idealCellWidth;
            finalCellHeight = finalCellWidth / kCellAspectRatio;
        }

        m_cellWidthF = finalCellWidth;
        m_cellHeightF = finalCellHeight;
    }
    m_cellSize = QSize(qRound(m_cellWidthF), qRound(m_cellHeightF));

    // Adjacent cell boundaries are rounded individually. Fit the smallest
    // resulting rectangle so a glyph fits regardless of its row or column.
    const int width = qMax(1, qFloor(m_cellWidthF));
    const int height = qMax(1, qFloor(m_cellHeightF));
    const QFontMetricsF baseMetrics(m_appearance.baseFont, this);
    const int basePixels = QFontInfo(m_appearance.baseFont).pixelSize();
    m_font = m_appearance.baseFont;
    int smallest = 1;
    int largest = qMax(1, qRound(basePixels * (height / baseMetrics.height())));
    const auto &codePage = displayedCodePage();
    auto fitsCell = [&](int pixels) {
        m_font.setPixelSize(pixels);
        const QFontMetricsF metrics(m_font, this);
        if (metrics.height() > height)
            return false;
        for (int byte = 0; byte < 256; ++byte) {
            const QChar ch = codePage.toUnicode(static_cast<uint8_t>(byte));
            if (!ch.isPrint() || ch.isSpace())
                continue;
            const QRectF ink = metrics.boundingRect(ch);
            const qreal halfAdvance = metrics.horizontalAdvance(ch) / 2;
            // Text is centered by its advance. Include any ink beyond either
            // edge of that centered glyph, including negative bearings.
            if (halfAdvance - ink.left() > width / 2.0 || ink.right() - halfAdvance > width / 2.0)
                return false;
        }
        return true;
    };
    while (smallest < largest) {
        const int pixels = smallest + (largest - smallest + 1) / 2;
        if (fitsCell(pixels))
            smallest = pixels;
        else
            largest = pixels - 1;
    }
    m_font.setPixelSize(smallest);
}

void Q5250ScreenWidget::overrideCellWidth(qreal w) {
    m_cellWidthF = w;
    m_cellSize.setWidth(qRound(w));
    updateCursorWidget();
    update();
}

void Q5250ScreenWidget::overrideCellHeight(qreal h) {
    m_cellHeightF = h;
    m_cellSize.setHeight(qRound(h));
    updateCursorWidget();
    update();
}

} // namespace ui::widgets
