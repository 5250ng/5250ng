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

#include "McpSessionRegistry.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include <climits>

namespace mcp {

QString connectionStateName(McpConnectionState state) {
    switch (state) {
    case McpConnectionState::Connecting: return QStringLiteral("connecting");
    case McpConnectionState::Negotiating: return QStringLiteral("negotiating");
    case McpConnectionState::Ready: return QStringLiteral("ready");
    case McpConnectionState::Failed: return QStringLiteral("failed");
    case McpConnectionState::Disconnected: return QStringLiteral("disconnected");
    }
    Q_UNREACHABLE();
}

McpSessionRegistry::McpSessionRegistry(QObject *parent) : QObject(parent) {}

void McpSessionRegistry::addSession(const McpSessionInfo &info) {
    m_sessions.insert(info.sessionId, info);
}

bool McpSessionRegistry::removeSession(const QString &sessionId) {
    if (m_sessions.remove(sessionId)) {
        emit sessionRemoved(sessionId);
        return true;
    }
    return false;
}

McpSessionInfo McpSessionRegistry::session(const QString &sessionId) const {
    auto it = m_sessions.constFind(sessionId);
    if (it == m_sessions.constEnd()) return {};
    return it.value();
}

QList<McpSessionInfo> McpSessionRegistry::allSessions() const {
    return m_sessions.values();
}

void McpSessionRegistry::setConnectionState(const QString &sessionId, McpConnectionState state,
                                            const QString &error) {
    auto it = m_sessions.find(sessionId);
    if (it == m_sessions.end())
        return;
    if (state == McpConnectionState::Disconnected && error.isEmpty() &&
        (it->state == McpConnectionState::Failed ||
         (it->state == McpConnectionState::Disconnected && !it->connectionError.isEmpty())))
        return;
    if (state != McpConnectionState::Ready)
        it->firstDisplayReceived = false;
    it->state = state;
    it->connectionError = error;
    emit sessionChanged(sessionId);
}

void McpSessionRegistry::markFirstDisplayReceived(const QString &sessionId) {
    auto it = m_sessions.find(sessionId);
    if (it == m_sessions.end() || it->state != McpConnectionState::Ready || it->firstDisplayReceived)
        return;
    it->firstDisplayReceived = true;
    emit sessionChanged(sessionId);
}

void McpSessionRegistry::noteHostDisplay(const QString &sessionId) {
    auto it = m_sessions.find(sessionId);
    if (it == m_sessions.end() || it->displaySequence == INT_MAX)
        return;
    ++it->displaySequence;
    emit hostDisplayCounted(sessionId);
}

void McpSessionRegistry::setDisplayWidget(const QString &sessionId,
                                          ui::widgets::Q5250ScreenWidget *widget) {
    auto it = m_sessions.find(sessionId);
    if (it != m_sessions.end()) {
        it->displayWidget = widget;
        emit sessionChanged(sessionId);
    }
}

bool McpSessionRegistry::hasSession(const QString &sessionId) const {
    return m_sessions.contains(sessionId);
}

} // namespace mcp
