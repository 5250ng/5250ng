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

#include <QHash>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>

namespace ui::widgets { class Q5250ScreenWidget; }

namespace mcp {

enum class McpConnectionState { Connecting, Negotiating, Ready, Failed, Disconnected };

QString connectionStateName(McpConnectionState state);

struct McpSessionInfo {
    QString sessionId;
    QString hostname;
    quint16 port = 23;
    bool useTLS = false;
    // QPointer: auto-nulls when the widget is destroyed (e.g. tab closed while
    // an MCP tool call is in flight), so lookups after destruction return
    // cleanly instead of dereferencing a dangling pointer.
    QPointer<ui::widgets::Q5250ScreenWidget> displayWidget;
    McpConnectionState state = McpConnectionState::Connecting;
    QString connectionError;
    bool firstDisplayReceived = false;
    // Displays the host has sent to this session since it was opened
    int displaySequence = 0;

    // Keep the historical list_sessions flag for clients that use it.
    bool connected() const {
        return state == McpConnectionState::Ready || state == McpConnectionState::Negotiating;
    }
};

/// Registry mapping MCP session IDs to their display widgets and metadata.
class McpSessionRegistry : public QObject {
    Q_OBJECT
  public:
    explicit McpSessionRegistry(QObject *parent = nullptr);

    /// Register a session. The sessionId in info must already be set.
    void addSession(const McpSessionInfo &info);

    /// Remove a session by ID. Returns false if not found.
    bool removeSession(const QString &sessionId);

    /// Look up a session. Returns a snapshot copy; if the session is not
    /// found, the returned info has an empty sessionId. Returning a value
    /// (rather than a pointer into the internal QHash) avoids a footgun where
    /// a later mutation of the hash could invalidate a stored pointer.
    McpSessionInfo session(const QString &sessionId) const;

    /// Return all registered sessions.
    QList<McpSessionInfo> allSessions() const;

    /// Update the connection state and preserve the failure across socket teardown.
    void setConnectionState(const QString &sessionId, McpConnectionState state,
                            const QString &error = {});

    void markFirstDisplayReceived(const QString &sessionId);

    /// Count a display the host sent. Emits no sessionChanged: the
    /// connection state is the same.
    void noteHostDisplay(const QString &sessionId);

    /// Update the display widget pointer for a session.
    void setDisplayWidget(const QString &sessionId,
                          ui::widgets::Q5250ScreenWidget *widget);

    bool hasSession(const QString &sessionId) const;

  signals:
    void sessionChanged(const QString &sessionId);
    void hostDisplayCounted(const QString &sessionId);
    void sessionRemoved(const QString &sessionId);

  private:
    QHash<QString, McpSessionInfo> m_sessions;
};

} // namespace mcp
