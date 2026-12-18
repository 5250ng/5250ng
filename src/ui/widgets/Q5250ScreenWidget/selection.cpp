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
#include <QFontMetrics>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QMap>
#include <QPaintEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QSet>
#include <algorithm>

namespace ui::widgets {

/**
 * Draw a border around the current selection rectangle, if any.
 * The border is a 2px rectangle in the theme's selection-border color
 * around the union of selected cells.
 */
void Q5250ScreenWidget::renderSelectionBorder(QPainter &painter) {
    if (!hasSelection() || !m_screenBuffer) {
        return;
    }

    // Normalize selection coordinates
    int startRow = qMin(m_selectionStart.y(), m_selectionEnd.y());
    int endRow = qMax(m_selectionStart.y(), m_selectionEnd.y());
    int startCol = qMin(m_selectionStart.x(), m_selectionEnd.x());
    int endCol = qMax(m_selectionStart.x(), m_selectionEnd.x());

    // Get the rectangle for the first and last cells
    QRect topLeftCell = cellRect(startRow, startCol);
    QRect bottomRightCell = cellRect(endRow, endCol);

    // Calculate the outer border rectangle
    QRect selectionRect =
        QRect(topLeftCell.topLeft(), bottomRightCell.bottomRight());

    // Draw themed border around the entire selection
    QPen borderPen(m_appearance.selectionBorder, 2);
    painter.setPen(borderPen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(selectionRect.adjusted(1, 1, -1, -1)); // Slightly inset
}

/**
 * Check whether a given cell is currently within the selection rectangle.
 */
bool Q5250ScreenWidget::isCellSelected(int row, int col) const {
    if (m_selectionStart.x() < 0 || m_selectionStart.y() < 0 ||
        m_selectionEnd.x() < 0 || m_selectionEnd.y() < 0) {
        return false;
    }

    // Normalize selection coordinates
    int startRow = qMin(m_selectionStart.y(), m_selectionEnd.y());
    int endRow = qMax(m_selectionStart.y(), m_selectionEnd.y());
    int startCol = qMin(m_selectionStart.x(), m_selectionEnd.x());
    int endCol = qMax(m_selectionStart.x(), m_selectionEnd.x());

    // Check if cell is within selection rectangle
    return row >= startRow && row <= endRow && col >= startCol && col <= endCol;
}

/**
 * Return true if there is a non-empty selection active.
 */
bool Q5250ScreenWidget::hasSelection() const {
    if (!m_selectionEnabled) {
        return false;
    }
    return m_selectionStart.x() >= 0 && m_selectionStart.y() >= 0 &&
           m_selectionEnd.x() >= 0 && m_selectionEnd.y() >= 0;
}

static QChar displayTextCell(const ScreenBuffer &buffer, const core::CodePage &page,
                             int row, int col) {
    const QChar ch = page.toUnicode(buffer.displayedCharacter(row, col));
    return ch.isPrint() ? ch : QLatin1Char(' ');
}

void Q5250ScreenWidget::copyDisplayRectangle(const QRect &cells) {
    const ScreenBuffer *buffer = displayedBuffer();
    if (!buffer)
        return;
    const QRect bounds(0, 0, buffer->cols(), buffer->rows());
    const QRect area = cells.intersected(bounds);
    if (area.isEmpty())
        return;

    const auto &page = displayedCodePage();
    QStringList lines;
    for (int row = area.top(); row <= area.bottom(); ++row) {
        QString line;
        line.reserve(area.width());
        for (int col = area.left(); col <= area.right(); ++col)
            line.append(displayTextCell(*buffer, page, row, col));
        lines.append(line);
    }
    QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
}

void Q5250ScreenWidget::copySelection() {
    if (!hasSelection())
        return;
    const QPoint first(qMin(m_selectionStart.x(), m_selectionEnd.x()),
                       qMin(m_selectionStart.y(), m_selectionEnd.y()));
    const QPoint last(qMax(m_selectionStart.x(), m_selectionEnd.x()),
                      qMax(m_selectionStart.y(), m_selectionEnd.y()));
    copyDisplayRectangle(QRect(first, last));
}

void Q5250ScreenWidget::copyScreen() {
    if (const auto *buffer = displayedBuffer())
        copyDisplayRectangle(QRect(0, 0, buffer->cols(), buffer->rows()));
}

void Q5250ScreenWidget::copyFieldsAsTable() {
    // Older history snapshots contain the presentation cells but no field table.
    if (!m_screenBuffer || isViewingHistory() || m_screenBuffer->fields().isEmpty())
        return;

    const auto &buffer = *m_screenBuffer;
    const int cols = buffer.cols();
    QMap<int, QMap<int, QString>> rows;
    QSet<int> columnSet;
    for (const auto &field : buffer.fields()) {
        const int start = field.startRow * cols + field.startCol;
        const int end = qMin(start + field.length, buffer.rows() * cols);
        if (start >= end)
            continue;
        QString value;
        for (int address = start; address < end; ++address)
            value.append(displayTextCell(buffer, m_codePage, address / cols, address % cols));
        while (value.endsWith(QLatin1Char(' ')))
            value.chop(1);
        rows[field.startRow][field.startCol] = value;
        columnSet.insert(field.startCol);
    }

    auto columns = columnSet.values();
    std::sort(columns.begin(), columns.end());
    QStringList lines;
    for (auto row = rows.cbegin(); row != rows.cend(); ++row) {
        QStringList values;
        for (const int col : columns)
            values.append(row->value(col));
        lines.append(values.join(QLatin1Char('\t')));
    }
    if (!lines.isEmpty())
        QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
}

void Q5250ScreenWidget::mouseDoubleClickEvent(QMouseEvent *event) {
    const QPoint cell = screenToCell(event->position().toPoint());
    if (!m_selectionEnabled || event->button() != Qt::LeftButton || cell.x() < 0 || cell.y() < 0) {
        QWidget::mouseDoubleClickEvent(event);
        return;
    }

    const ScreenBuffer &buffer = *displayedBuffer();
    const auto &page = displayedCodePage();
    auto isWord = [&](int col) {
        const QChar ch = displayTextCell(buffer, page, cell.y(), col);
        return ch.isLetterOrNumber() || ch == QLatin1Char('_');
    };
    int left = cell.x();
    int right = cell.x();
    if (isWord(cell.x())) {
        while (left > 0 && isWord(left - 1))
            --left;
        while (right + 1 < buffer.cols() && isWord(right + 1))
            ++right;
    }
    m_selectionStart = QPoint(left, cell.y());
    m_selectionEnd = QPoint(right, cell.y());
    m_selecting = false;
    update();
    event->accept();
}

/**
 * Clear any active selection and repaint.
 */
void Q5250ScreenWidget::clearSelection() {
    m_selectionStart = QPoint(-1, -1);
    m_selectionEnd = QPoint(-1, -1);
    m_selecting = false;
    update();
}

void Q5250ScreenWidget::selectAll() {
    if (!m_screenBuffer) return;
    const ScreenBuffer *buffer = displayedBuffer();
    m_selectionStart = QPoint(0, 0);
    m_selectionEnd = QPoint(buffer->cols() - 1, buffer->rows() - 1);
    m_selecting = false;
    update();
}

} // namespace ui::widgets
