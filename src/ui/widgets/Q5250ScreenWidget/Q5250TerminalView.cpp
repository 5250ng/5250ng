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

#include "Q5250TerminalView.h"
#include <QScrollArea>
#include <QScrollBar>
#include <QVBoxLayout>
#include <QWheelEvent>

namespace ui::widgets {

Q5250TerminalView::Q5250TerminalView(QWidget *parent)
    : QWidget(parent),
      m_scroll(new QScrollArea(this)),
      m_content(new QWidget()),
      m_screen(new Q5250ScreenWidget(m_content)),
      m_rule(new Q5250HRule(m_content)) {
    auto *contentLayout = new QVBoxLayout(m_content);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(0);
    m_screen->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_rule->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    contentLayout->addWidget(m_screen, 1);
    contentLayout->addWidget(m_rule);

    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setAlignment(Qt::AlignCenter);
    m_scroll->setFocusPolicy(Qt::NoFocus);
    m_scroll->setWidget(m_content);
    m_scroll->viewport()->setAutoFillBackground(false);
    m_content->setAutoFillBackground(false);
    m_screen->installEventFilter(this);
    m_scroll->viewport()->installEventFilter(this);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_scroll);
    connect(m_screen->screenBuffer(), &ScreenBuffer::cursorMoved,
            this, &Q5250TerminalView::revealCursor);
    auto revealAfterLayout = [this]() {
        QMetaObject::invokeMethod(this, &Q5250TerminalView::revealCursor, Qt::QueuedConnection);
    };
    connect(m_screen, &Q5250ScreenWidget::cellSizeChanged, this, revealAfterLayout);
    connect(m_scroll->horizontalScrollBar(), &QScrollBar::rangeChanged, this, revealAfterLayout);
    connect(m_scroll->verticalScrollBar(), &QScrollBar::rangeChanged, this, revealAfterLayout);
}

void Q5250TerminalView::setZoomPercent(int percent) {
    m_zoomPercent = percent;
    updateZoomSize();
}

void Q5250TerminalView::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    updateZoomSize();
}

void Q5250TerminalView::updateZoomSize() {
    // Use the area before scrollbars so their appearance does not feed back
    // into the zoom level. At 100% the grid fits the view as before.
    m_content->resize((size() * (m_zoomPercent / 100.0)).expandedTo(QSize(1, 1)));
}

void Q5250TerminalView::revealCursor() {
    if (m_zoomPercent <= 100 || m_screen->isViewingHistory())
        return;
    const QRect cell = m_screen->cursorCellRect();
    const QPoint center = m_screen->mapTo(m_content, cell.center());
    m_scroll->ensureVisible(center.x(), center.y(), cell.width() / 2 + 2, cell.height() / 2 + 2);
}

bool Q5250TerminalView::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() != QEvent::Wheel)
        return QWidget::eventFilter(watched, event);
    auto *wheel = static_cast<QWheelEvent *>(event);
    if (!wheel->modifiers().testFlag(Qt::ControlModifier)) {
        m_wheelRemainder = 0;
        return QWidget::eventFilter(watched, event);
    }
    const int delta = wheel->angleDelta().y();
    const int step = QWheelEvent::DefaultDeltasPerStep;
    if (wheel->phase() == Qt::ScrollBegin || wheel->phase() == Qt::ScrollEnd)
        m_wheelRemainder = 0;
    if (delta != 0 && (m_wheelRemainder > 0) != (delta > 0))
        m_wheelRemainder = 0;
    m_wheelRemainder += delta;
    const int steps = m_wheelRemainder / step;
    m_wheelRemainder %= step;
    if (steps != 0) emit zoomStepsRequested(steps);
    wheel->accept();
    return true;
}

void Q5250TerminalView::setScreenSize(int rows, int cols) {
    m_screen->setScreenSize(rows, cols);
}

void Q5250TerminalView::setFont(const QFont &font) {
    m_screen->setFont(font);
}

void Q5250TerminalView::applyTerminalTheme(const ui::themes::TerminalTheme &theme) {
    bool transparent = (theme.backgroundMode == ui::themes::TerminalTheme::Image
                        && theme.screenBackgroundOpacity < 1.0);
    setAttribute(Qt::WA_TranslucentBackground, transparent);
    QPalette colors = palette();
    colors.setColor(QPalette::Window, theme.backgroundColor);
    setPalette(colors);
    setAutoFillBackground(!transparent);

    m_rule->setAttribute(Qt::WA_TranslucentBackground, transparent);
    m_rule->setAutoFillBackground(false);

    m_screen->applyTerminalTheme(theme);

    QColor ruleColor = theme.hruleColor.isValid() ? theme.hruleColor : theme.colorGreen;
    ruleColor = theme.adjustColor(ruleColor);
    m_rule->setColor(ruleColor);
}

} // namespace ui::widgets
