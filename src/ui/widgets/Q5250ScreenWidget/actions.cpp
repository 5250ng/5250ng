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
#include <QPaintEvent>
#include <QPainter>
#include <QResizeEvent>

namespace ui::widgets {

void Q5250ScreenWidget::setMatchReplaceEngine(core::MatchReplaceEngine *engine) {
    m_matchReplace = engine;
}

void Q5250ScreenWidget::refreshMatchReplaceOverlay() {
    if (!m_matchReplace || !m_screenBuffer) return;
    int rows = m_screenBuffer->rows();
    int cols = m_screenBuffer->cols();
    QVector<QString> decodedLines;
    decodedLines.reserve(rows);
    for (int r = 0; r < rows; ++r) {
        QString line;
        line.reserve(cols);
        for (int c = 0; c < cols; ++c) {
            uint8_t ch = m_screenBuffer->character(r, c);
            // Non-display cells (passwords) take part as blanks: a rule
            // must not match their contents, nor shift them into
            // visible cells
            if (ch == 0x00 || m_screenBuffer->cell(r, c).attributes.nonDisplay)
                line.append(QChar(' '));
            else
                line.append(m_codePage.toUnicode(ch));
        }
        decodedLines.append(line);
    }
    m_matchReplace->rebuildOverlay(decodedLines, rows, cols);
    m_matchReplaceDirty = false;
}

void Q5250ScreenWidget::onScreenChanged() {
    if (m_hotspotDetector.isEnabled())
        refreshHotspots();
    // The match-and-replace overlay is rebuilt once, before the next
    // paint, not once per written cell
    m_matchReplaceDirty = true;
    update();
    if (m_hostScreenUpdateInProgress)
        m_hostScreenChangePending = true;
    else
        emit screenContentsChanged();
}

void Q5250ScreenWidget::onCursorMoved(const QPoint &pos) {
    if (pos != m_pendingFieldExit)
        m_pendingFieldExit = QPoint(-1, -1);
    updateCursorWidget();
    update();
}

void Q5250ScreenWidget::onBlinkTimer() {
    m_cursorBlinkState = !m_cursorBlinkState;
    m_blinkTextState = !m_blinkTextState;
    updateCursorWidget();
    update();
}

} // namespace ui::widgets
