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

#include "McpSessionRegistry.h"
#include "McpToolHandler.h"
#include <QByteArray>
#include <QCache>
#include <QDeadlineTimer>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QTcpServer>
#include <memory>
#include <optional>

namespace ui::widgets { class Q5250ScreenWidget; }

namespace mcp {

/// MCP server exposing 5250ng terminal tools over HTTP+JSON-RPC.
/// Listens on a TCP port and handles the MCP Streamable HTTP transport.
class McpServer : public QObject {
    Q_OBJECT
  public:
    explicit McpServer(QObject *parent = nullptr);

    /// Most messages accepted in one JSON-RPC batch
    static constexpr int kMaxBatchSize = 1000;

    bool start(quint16 port = 9250);
    void stop();
    bool isRunning() const;
    quint16 port() const;

    /// Access token for this application launch.
    const QByteArray &bearerToken() const { return m_bearerToken; }

    /// Called by MainWindow when an MCP session tab has been created.
    void onSessionCreated(const QString &sessionId,
                          ui::widgets::Q5250ScreenWidget *widget);

    /// Called by MainWindow when a user manually closes an MCP tab.
    void onSessionClosed(const QString &sessionId);

    /// Called by MainWindow when an MCP session's connection state changes.
    void onFirstDisplayReceived(const QString &sessionId);
    /// Called by MainWindow for every display the host sends to an MCP session.
    void onHostDisplayCommitted(const QString &sessionId);
    void updateSessionStatus(const QString &sessionId, McpConnectionState state,
                             const QString &error = {});

    /// Connections are persistent (HTTP/1.1). One with no request in
    /// flight is closed after this long without a new request.
    static constexpr int kDefaultIdleTimeoutMs = 60000;
    /// 0 selects kDefaultIdleTimeoutMs and a negative value disables the
    /// idle timeout. Applies to connections accepted afterwards.
    void setIdleTimeoutMs(int ms) { m_idleTimeoutMs = ms; }
    int idleTimeoutMs() const { return m_idleTimeoutMs == 0 ? kDefaultIdleTimeoutMs : m_idleTimeoutMs; }

    /// Limit retained protocol sessions independently of TCP connections.
    void setProtocolSessionLimits(int capacity, int idleTimeoutMs);

    /// Installs the GUI prompt login uses when the client omits the password.
    void setPasswordPrompt(McpToolHandler::PasswordPrompt prompt);
    void setHeadless(bool enabled);
    void setPcapVideoHandler(McpToolHandler::PcapVideoHandler handler);
    void setSessionThemeHandler(McpToolHandler::SessionThemeHandler handler);
    void openSession(const session::SessionConfig &config);

  signals:
    void started(quint16 port);
    void stopped();
    void error(const QString &msg);
    /// Emitted when create_session tool is called.
    void createSessionRequested(const QString &sessionId, const session::SessionConfig &config);
    /// Emitted when close_session tool is called.
    void closeSessionRequested(const QString &sessionId);
    void requestLog(const QString &entry);

  private:
    struct BatchRequest;
    struct ProtocolSession {
        QDeadlineTimer idleDeadline;
        QString version;
    };
    void onNewConnection();
    void onClientData();
    void readClientData(QTcpSocket *socket);
    void finishPendingRequest(QTcpSocket *socket);
    void handleHttpRequest(QTcpSocket *socket);
    void continueBatch(const std::shared_ptr<BatchRequest> &batch);
    bool hasValidBearerToken(const QString &authorization) const;
    QString touchProtocolSession(const QString &sessionId);
    void forgetRequest(const QString &sessionId, const QByteArray &id,
                       const McpRequestCancellation *request);
    void cancelSessionRequests(const QString &sessionId);
    void cancelEvictedSessionRequests();

    std::optional<QJsonObject> handleJsonRpc(const QJsonObject &request, QTcpSocket *socket,
                                             const QString &sessionId,
                                             McpToolHandler::DeferredResult deferredResult);
    void logJsonRpcResponse(const QString &time, const QString &method,
                            const QJsonObject &response, bool includeToolPreview);
    static QJsonObject handleInitialize(const QString &version);
    QJsonObject handleToolsList(const QJsonObject &params);
    QJsonObject handlePing();

    static QJsonObject invalidRpcRequest(const QJsonObject &request);
    static QJsonObject jsonRpcResult(const QJsonValue &id, const QJsonObject &result);
    static QJsonObject jsonRpcError(const QJsonValue &id, int code, const QString &message);

    QTcpServer *m_server = nullptr;
    McpSessionRegistry *m_registry = nullptr;
    McpToolHandler *m_toolHandler = nullptr;
    const QByteArray m_bearerToken;
    QCache<QString, ProtocolSession> m_protocolSessions{1024};
    QHash<QString, QHash<QByteArray, QPointer<McpRequestCancellation>>> m_activeRequests;
    int m_protocolSessionIdleTimeoutMs = 60 * 60 * 1000;
    int m_idleTimeoutMs = 0;
};

} // namespace mcp
