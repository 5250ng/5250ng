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

#include "../main_window.h"
#include "ui/widgets/QAgentPanelWidget/QAgentPanelWidget.h"
#include <QTabBar>
#include <QToolButton>

void MainWindow::onToggleAgentPanel() {
    if (m_activeIndex < 0 || m_activeIndex >= m_sessions.size())
        return;

    Session *s = m_sessions[m_activeIndex];
    if (!s || !s->agentPanel || !s->splitter)
        return;

    const bool show = s->agentPanel->isHidden();
    setAgentPanelVisible(s, show);
    persistViewOption(&session::SessionViewOptions::agentPanelVisible, show);
    if (show) {
        if (s->agentPanelDetached) {
            s->agentPanel->raise();
            s->agentPanel->activateWindow();
        }
        s->agentPanel->focusPanel();
    }
    if (m_agentPanelAction)
        m_agentPanelAction->setChecked(show);
}

void MainWindow::setAgentPanelVisible(Session *session, bool visible) {
    session->agentPanel->setVisible(visible);
    const bool dockVisible = visible && !session->agentPanelDetached;
    session->splitter->setHandleWidth(dockVisible ? 4 : 0);
    if (dockVisible) {
        // The splitter may not have been laid out when a session first opens.
        session->splitter->setSizes({700, 300});
    }
}

MainWindow::Session *MainWindow::sessionForAgentPanel(ui::widgets::QAgentPanelWidget *panel) const {
    for (auto *session : m_sessions) {
        if (session->agentPanel == panel)
            return session;
    }
    return nullptr;
}

void MainWindow::detachAgentPanel(ui::widgets::QAgentPanelWidget *panel, bool detached) {
    auto *session = sessionForAgentPanel(panel);
    if (!session || session->agentPanelDetached == detached)
        return;

    const QSize panelSize = panel->size();
    session->agentPanelDetached = detached;
    if (detached) {
        panel->setParent(this, Qt::Window);
        panel->setAttribute(Qt::WA_QuitOnClose, false);
        updateDetachedAgentTitle(session);
        panel->resize(panelSize.expandedTo(QSize(360, 480)));
    } else {
        panel->setParent(session->splitter, Qt::Widget);
        session->splitter->addWidget(panel);
    }
    panel->setDetached(detached);
    setAgentPanelVisible(session, true);
    if (detached) {
        panel->raise();
        panel->activateWindow();
    }
    panel->focusPanel();
    if (m_agentPanelAction && m_sessions.value(m_activeIndex) == session)
        m_agentPanelAction->setChecked(true);
}

void MainWindow::updateDetachedAgentTitle(Session *session) {
    if (!session || !session->agentPanelDetached)
        return;
    const int index = m_tabWidget->indexOf(session->container);
    if (index >= 0)
        session->agentPanel->setWindowTitle(tr("Agent: %1").arg(m_tabWidget->tabText(index)));
}

static void revealSessionTab(QTabBar *bar, int index) {
    const auto buttons = bar->findChildren<QToolButton *>(QString(), Qt::FindDirectChildrenOnly);
    for (int step = 0; step < bar->count(); ++step) {
        QRect visible = bar->rect();
        for (auto *button : buttons) {
            if (!button->isVisible())
                continue;
            const auto geometry = button->geometry();
            if (geometry.center().x() >= bar->rect().center().x())
                visible.setRight(qMin(visible.right(), geometry.left() - 1));
            else
                visible.setLeft(qMax(visible.left(), geometry.right() + 1));
        }

        const QRect tab = bar->tabRect(index);
        const bool widerThanViewport = tab.width() > visible.width();
        const int left = widerThanViewport ? tab.center().x() : tab.left();
        const int right = widerThanViewport ? left : tab.right();
        if (left >= visible.left() && right <= visible.right())
            return;

        const auto direction = left < visible.left() ? Qt::LeftArrow : Qt::RightArrow;
        for (auto *button : buttons) {
            if (button->isVisible() && button->isEnabled() && button->arrowType() == direction) {
                button->click();
                break;
            }
        }
        if (bar->tabRect(index) == tab)
            return;
    }
}

void MainWindow::showAgentPanelSession(ui::widgets::QAgentPanelWidget *panel) {
    const auto *session = sessionForAgentPanel(panel);
    if (!session || !session->agentPanelDetached)
        return;
    if (isMinimized())
        setWindowState(windowState() & ~Qt::WindowMinimized);
    show();
    raise();
    activateWindow();

    auto *bar = m_tabWidget->tabBar();
    const QPointer<QWidget> page = session->container;
    const int index = m_tabWidget->indexOf(page);
    if (index < 0)
        return;
    revealSessionTab(bar, index);
    const auto generation = ++m_agentTabBlink;
    auto data = bar->tabData(index).toMap();
    data.insert("agentBlink", true);
    data.insert("agentBlinkGeneration", generation);
    bar->setTabData(index, data);
    bar->update();

    for (int step = 1; step <= 5; ++step) {
        QTimer::singleShot(350 * step, this, [this, page, generation, step] {
            const int index = page ? m_tabWidget->indexOf(page) : -1;
            if (index < 0)
                return;
            auto *bar = m_tabWidget->tabBar();
            auto data = bar->tabData(index).toMap();
            if (data.value("agentBlinkGeneration").toULongLong() != generation)
                return;
            if (step == 5) {
                data.remove("agentBlink");
                data.remove("agentBlinkGeneration");
            } else {
                data.insert("agentBlink", step % 2 == 0);
            }
            bar->setTabData(index, data);
            bar->update();
        });
    }
}
