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
#include "mcp/McpServer.h"
#include "ui/widgets/QAgentPanelWidget/QAgentPanelWidget.h"
#include "ui/widgets/printer_session_widget.h"
#include <QCoreApplication>
#include <QMetaMethod>

void MainWindow::onCloseTabRequested(int index) {
    if (index < 0 || index >= m_sessions.size()) {
        return;
    }
    Session *s = m_sessions[index];
    if (s->closing)
        return;
    s->closing = true;
    if (s->commandHandler)
        s->commandHandler->cancelPcCommand();
    if (auto *printer = qobject_cast<ui::widgets::PrinterSessionWidget *>(s->container))
        printer->stop();
    // Notify MCP registry if this is an MCP-controlled session being closed by the user
    if (s->mcpControlled && !s->mcpSessionId.isEmpty() && m_mcpServer && s != m_closingForReconnect) {
        m_mcpServer->onSessionClosed(s->mcpSessionId);
    }
    if (s->videoRecorder) {
        s->videoRecorder->stop();
        s->videoRecorder->disconnect(this);
    }
    // Worker shutdown also finalizes PCAP. A blocking call here would
    // prevent the bounded thread shutdown if the worker has stalled.
    if (s->worker)
        QMetaObject::invokeMethod(s->worker, "stop", Qt::QueuedConnection);
    if (s->replayControls) {
        s->replayControls->disconnect(this);
        s->replayControls->stop();
        s->replayControls = nullptr;
    }
    // Disconnect cross-object signals within the session to prevent
    // queued signals from firing between objects during destruction. Only
    // the screen widget's own signals: a bare disconnect() also cuts the
    // destroyed() link through which Qt's style sheet style forgets the
    // widget, and the next style sheet change (a theme switch) then used
    // the deleted widget.
    if (s->displayWidget) {
        const QMetaObject &mo = ui::widgets::Q5250ScreenWidget::staticMetaObject;
        for (int i = mo.methodOffset(); i < mo.methodCount(); ++i) {
            const QMetaMethod method = mo.method(i);
            if (method.methodType() == QMetaMethod::Signal)
                QObject::disconnect(s->displayWidget, method, nullptr, QMetaMethod());
        }
    }
    if (s->commandHandler) {
        s->commandHandler->disconnect();
    }
    if (s->parser) {
        s->parser->disconnect();
    }
    // Stop macro playback if running
    if (s->macroRecorder) {
        s->macroRecorder->stopPlayback();
        s->macroRecorder->disconnect();
    }
    // Stop script execution if running
    if (s->scriptExecutor) {
        s->scriptExecutor->stop();
        s->scriptExecutor->disconnect();
    }
    // Stop session logging
    if (s->sessionLogger && s->sessionLogger->isActive()) {
        s->sessionLogger->stop();
    }
    // Null out pointers before deletion so any stale queued lambdas see nullptr
    s->displayWidget = nullptr;
    s->parser = nullptr;
    s->connectionStatus = nullptr;
    s->coordinatesLabel = nullptr;
    s->kbdStateLabel = nullptr;
    s->systemNameLabel = nullptr;
    s->historyLabel = nullptr;
    if (s->detachedAgentWindow) {
        s->detachedAgentWindow->hide();
        s->detachedAgentWindow->deleteLater();
    }
    s->agentPanel = nullptr;
    s->terminalContainer = nullptr;
    s->splitter = nullptr;
    stopSessionThread(s);
    s->worker = nullptr;
    m_sessions.remove(index);
    m_tabWidget->removeTab(index);
    // removeTab() does not destroy the page widget, and Session is a plain
    // struct whose delete does not cascade into its QObject members.
    // Schedule the container for destruction so Qt's parent-child cleanup
    // destroys the terminal view, screen buffer, parser, script executor,
    // session logger, match-replace engine and every other object that was
    // parented to the container.
    if (s->container) {
        s->container->deleteLater();
        s->container = nullptr;
    }
    // Drain queued MainWindow callbacks while the disconnected session
    // record still exists. Worker callbacks also verify the tab is open
    // before dereferencing a session that outlives the close event.
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
    delete s;
    if (!m_sessions.isEmpty()) {
        // Follow the tab the widget now shows. Closing a background tab (for
        // example an MCP one, #413) keeps the current tab current.
        int newIndex = m_tabWidget->currentIndex();
        if (newIndex < 0 || newIndex >= m_sessions.size())
            newIndex = qMin(index, m_sessions.size() - 1);
        setActiveSession(newIndex);
    } else {
        setActiveSession(-1);
    }
    updateEmptyState();
}
