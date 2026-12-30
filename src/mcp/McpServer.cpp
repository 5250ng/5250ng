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

#include "McpServer.h"
#include <QCoreApplication>
#include "McpHttpParser.h"
#include "mcp_request_guard.h"
#include "agent/tool_definitions.h"
#include "logger/logger.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QStringView>
#include <QTcpSocket>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <openssl/crypto.h>
#include <openssl/rand.h>

#define MCP_LOG(msg) logger::Logger::instance()->debug_with_prefix("[MCP]", msg)
#define MCP_INFO(msg) logger::Logger::instance()->info_with_prefix("[MCP]", msg)
#define MCP_ERROR(msg) logger::Logger::instance()->error_with_prefix("[MCP]", msg)

/// Escape non-printable characters as \xHH and wrap in double quotes.
static QString sanitizeForLog(const QString &s, int maxLen = 80) {
    QString out;
    out.reserve(qMin(s.length(), maxLen) * 2 + 2);
    out += '"';
    int count = 0;
    for (const QChar &ch : s) {
        if (count >= maxLen) { out += QStringLiteral("..."); break; }
        ushort code = ch.unicode();
        if (code >= 0x20 && code < 0x7F) {
            if (ch == '"') out += QStringLiteral("\\\"");
            else if (ch == '\\') out += QStringLiteral("\\\\");
            else out += ch;
        } else if (ch == '\n') {
            out += QStringLiteral("\\n");
        } else if (ch == '\r') {
            out += QStringLiteral("\\r");
        } else if (ch == '\t') {
            out += QStringLiteral("\\t");
        } else {
            // \uHHHH above 0xFF, so "\x202e" cannot be read as "\x20" + "2e"
            if (code > 0xFF)
                out += QStringLiteral("\\u") + QString::number(code, 16).rightJustified(4, '0');
            else
                out += QStringLiteral("\\x") + QString::number(code, 16).rightJustified(2, '0');
        }
        ++count;
    }
    out += '"';
    return out;
}

/// `s` itself when it is short printable ASCII, otherwise sanitizeForLog(s),
/// so ordinary method and tool names are logged unchanged.
static QString logSafe(const QString &s) {
    if (s.size() > 80)
        return sanitizeForLog(s);
    for (const QChar &ch : s) {
        if (ch.unicode() < 0x20 || ch.unicode() >= 0x7F)
            return sanitizeForLog(s);
    }
    return s;
}

namespace mcp {

namespace {

const QString kMarchProtocol = QStringLiteral("2025-03-26");
const QString kJuneProtocol = QStringLiteral("2025-06-18");

bool isSupportedProtocol(const QString &version) {
    return version == kMarchProtocol || version == kJuneProtocol;
}

} // namespace

static QByteArray generateBearerToken() {
    constexpr int tokenBytes = 32;
    QByteArray bytes(tokenBytes, Qt::Uninitialized);
    if (RAND_bytes(reinterpret_cast<unsigned char *>(bytes.data()), tokenBytes) != 1)
        return {};
    return bytes.toHex();
}

static QByteArray loadBearerToken() {
    const QByteArray token = qgetenv("MCP_5250NG_TOKEN");
    if (token.isNull())
        return generateBearerToken();

    constexpr int minTokenLength = 32;
    constexpr int maxTokenLength = 4096;
    if (token.size() < minTokenLength) {
        logger::Logger::instance()->warning_with_prefix(
            "[MCP]", "Ignoring MCP_5250NG_TOKEN because it is shorter than 32 characters. "
                     "Using a generated token.");
    } else if (token.size() > maxTokenLength) {
        logger::Logger::instance()->warning_with_prefix(
            "[MCP]", "Ignoring MCP_5250NG_TOKEN because it is longer than 4096 characters. "
                     "Using a generated token.");
    } else if (!std::all_of(token.cbegin(), token.cend(), [](char ch) { return ch >= '!' && ch <= '~'; })) {
        // Match the bearer credential format accepted by the bundled Python client.
        logger::Logger::instance()->warning_with_prefix(
            "[MCP]", "Ignoring MCP_5250NG_TOKEN because it must be printable ASCII without spaces. "
                     "Using a generated token.");
    } else {
        return token;
    }

    return generateBearerToken();
}

McpServer::McpServer(QObject *parent)
    : QObject(parent),
      m_server(new QTcpServer(this)),
      m_registry(new McpSessionRegistry(this)),
      m_toolHandler(new McpToolHandler(m_registry, this)),
      m_bearerToken(loadBearerToken()) {
    connect(m_server, &QTcpServer::newConnection, this, &McpServer::onNewConnection);
    connect(m_toolHandler, &McpToolHandler::createSessionRequested,
            this, &McpServer::createSessionRequested);
    connect(m_toolHandler, &McpToolHandler::closeSessionRequested,
            this, &McpServer::closeSessionRequested);
}

void McpServer::onSessionCreated(const QString &sessionId,
                                 ui::widgets::Q5250ScreenWidget *widget) {
    MCP_LOG(QString("Session created: %1").arg(sessionId));
    m_toolHandler->onSessionCreated(sessionId, widget);
}

void McpServer::onSessionClosed(const QString &sessionId) {
    MCP_LOG(QString("Session closed (user): %1").arg(sessionId));
    m_registry->removeSession(sessionId);
}

void McpServer::onFirstDisplayReceived(const QString &sessionId) {
    m_registry->markFirstDisplayReceived(sessionId);
}

void McpServer::updateSessionStatus(const QString &sessionId, McpConnectionState state,
                                    const QString &error) {
    MCP_LOG(QString("Session %1: %2").arg(sessionId, connectionStateName(state)));
    m_registry->setConnectionState(sessionId, state, error);
}

void McpServer::setPasswordPrompt(McpToolHandler::PasswordPrompt prompt) {
    m_toolHandler->setPasswordPrompt(std::move(prompt));
}

void McpServer::setPcapVideoHandler(McpToolHandler::PcapVideoHandler handler) {
    m_toolHandler->setPcapVideoHandler(std::move(handler));
}

void McpServer::setSessionThemeHandler(McpToolHandler::SessionThemeHandler handler) {
    m_toolHandler->setSessionThemeHandler(std::move(handler));
}

void McpServer::setHeadless(bool enabled) {
    m_toolHandler->setHeadless(enabled);
}

void McpServer::openSession(const session::SessionConfig &config) {
    m_toolHandler->openSession(QUuid::createUuid().toString(QUuid::WithoutBraces), config, true);
}

bool McpServer::start(quint16 port) {
    if (m_server->isListening()) return true;

    if (m_bearerToken.isEmpty()) {
        MCP_ERROR("Could not generate an access token");
        emit error("MCP server could not generate an access token.");
        return false;
    }

    if (!m_server->listen(QHostAddress::LocalHost, port)) {
        MCP_ERROR(QString("Failed to start: %1").arg(m_server->errorString()));
        emit error("MCP server failed to start: " + m_server->errorString());
        return false;
    }
    MCP_INFO(QString("Listening on localhost:%1").arg(m_server->serverPort()));
    emit started(m_server->serverPort());
    return true;
}

void McpServer::stop() {
    if (m_server->isListening()) {
        MCP_INFO("Stopping server");
        m_server->close();
        // close() only stops accepting new connections. Drop the clients
        // already connected too, or a keep-alive client could go on calling
        // tools after the user turned the server off. Accepted sockets are
        // children of the QTcpServer.
        const auto clients = m_server->findChildren<QTcpSocket *>(QString(), Qt::FindDirectChildrenOnly);
        for (QTcpSocket *socket : clients) {
            disconnect(socket, &QTcpSocket::readyRead, this, &McpServer::onClientData);
            socket->abort();
        }
        m_protocolSessions.clear();
        emit stopped();
    }
}

bool McpServer::isRunning() const {
    return m_server->isListening();
}

quint16 McpServer::port() const {
    return m_server->serverPort();
}

void McpServer::setProtocolSessionLimits(int capacity, int idleTimeoutMs) {
    m_protocolSessions.setMaxCost(qMax(1, capacity));
    m_protocolSessionIdleTimeoutMs = qMax(0, idleTimeoutMs);
    cancelEvictedSessionRequests();
}

QString McpServer::touchProtocolSession(const QString &sessionId) {
    auto *stored = m_protocolSessions.object(sessionId);
    if (!stored)
        return {};
    if (stored->idleDeadline.hasExpired()) {
        m_protocolSessions.remove(sessionId);
        cancelSessionRequests(sessionId);
        return {};
    }
    stored->idleDeadline.setRemainingTime(m_protocolSessionIdleTimeoutMs);
    return stored->version;
}

// MCP requires a string or integer ID. Only a missing ID is a notification.
static bool isRpcRequestId(const QJsonValue &id) {
    return id.isString() || (id.isDouble() && std::trunc(id.toDouble()) == id.toDouble());
}

QJsonObject McpServer::invalidRpcRequest(const QJsonObject &request) {
    const auto id = request.value("id");
    const auto params = request.value("params");
    if (request.value("jsonrpc").toString() == QLatin1String("2.0")
        && request.value("method").isString()
        && (params.isUndefined() || params.isObject())
        && (id.isUndefined() || isRpcRequestId(id))) {
        return {};
    }
    return jsonRpcError(isRpcRequestId(id) ? id : QJsonValue(QJsonValue::Null),
                        -32600, QStringLiteral("Invalid Request"));
}

static QByteArray requestIdKey(const QJsonValue &id) {
    if (!isRpcRequestId(id))
        return {};
    return QJsonDocument(QJsonArray{id}).toJson(QJsonDocument::Compact);
}

void McpServer::forgetRequest(const QString &sessionId, const QByteArray &id,
                              const McpRequestCancellation *request) {
    auto activeSession = m_activeRequests.find(sessionId);
    if (activeSession == m_activeRequests.end())
        return;
    auto activeRequest = activeSession->find(id);
    if (activeRequest != activeSession->end() &&
        (activeRequest->isNull() || *activeRequest == request))
        activeSession->erase(activeRequest);
    if (activeSession->isEmpty())
        m_activeRequests.erase(activeSession);
}

void McpServer::cancelSessionRequests(const QString &sessionId) {
    const auto requests = m_activeRequests.value(sessionId);
    for (const auto &request : requests) {
        if (request)
            request->cancel();
    }
}

void McpServer::cancelEvictedSessionRequests() {
    // QCache evicts entries when inserting or shrinking. Check only
    // sessions with running requests. Cancellation can finish those requests
    // synchronously and mutate the table, so iterate a snapshot of the keys.
    const auto activeSessions = m_activeRequests.keys();
    for (const auto &sessionId : activeSessions) {
        if (!m_protocolSessions.contains(sessionId))
            cancelSessionRequests(sessionId);
    }
}

bool McpServer::hasValidBearerToken(const QString &authorization) const {
    constexpr QStringView scheme = u"Bearer ";
    QStringView candidate(authorization);
    if (m_bearerToken.isEmpty() || !candidate.startsWith(scheme, Qt::CaseInsensitive))
        return false;
    candidate = candidate.sliced(scheme.size());
    while (candidate.startsWith(QLatin1Char(' ')))
        candidate = candidate.sliced(1);
    if (candidate.size() != m_bearerToken.size())
        return false;
    const QByteArray supplied = candidate.toLatin1();
    return CRYPTO_memcmp(supplied.constData(), m_bearerToken.constData(),
                         static_cast<size_t>(m_bearerToken.size())) == 0;
}

void McpServer::onNewConnection() {
    while (QTcpSocket *socket = m_server->nextPendingConnection()) {
        // A pending tool result leaves pipelined input in this buffer. A
        // finite buffer applies TCP backpressure while requests wait in order.
        socket->setReadBufferSize(McpHttpParser::kMaxHeaderSize);
        MCP_LOG(QString("New connection from %1:%2")
                    .arg(socket->peerAddress().toString()).arg(socket->peerPort()));
        // QueuedConnection is CRITICAL here.  Tool handlers (run_script,
        // create_session) enter a nested QEventLoop.  During that nested
        // loop, the client may disconnect and Qt will process the
        // resulting DeferredDelete event — destroying the socket while
        // its own readyRead signal emission is still active on the outer
        // call stack.  A direct (auto) connection would then crash in
        // Qt's signal dispatcher when the nested loop returns and the
        // dispatcher tries to touch the freed sender metadata.  A queued
        // connection decouples our slot from the emission stack, so the
        // socket can be safely destroyed mid-tool-call.  It does not stop
        // a tool's nested event loop from delivering readyRead again; the
        // busy guard in onClientData() handles that re-entry.
        connect(socket, &QTcpSocket::readyRead, this, &McpServer::onClientData,
                Qt::QueuedConnection);
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);

        // Responses keep the connection open, so close one that stays
        // quiet. The timer is stopped while a request is being handled
        // (onClientData), so a long tool call is never cut off.
        if (idleTimeoutMs() > 0) {
            auto *idle = new QTimer(socket);
            idle->setObjectName(QStringLiteral("_mcp_idle"));
            idle->setSingleShot(true);
            idle->setInterval(idleTimeoutMs());
            connect(idle, &QTimer::timeout, socket, [socket, idle]() {
                if (socket->property("_mcp_busy").toBool()) {
                    idle->start();
                    return;
                }
                MCP_LOG(QString("Closing idle connection from %1:%2")
                            .arg(socket->peerAddress().toString()).arg(socket->peerPort()));
                socket->disconnectFromHost();
            });
            idle->start();
        }
    }
}

void McpServer::onClientData() {
    if (auto *socket = qobject_cast<QTcpSocket *>(sender()))
        readClientData(socket);
}

void McpServer::readClientData(QTcpSocket *client) {
    QPointer<QTcpSocket> socket(client);
    // A readyRead queued before stop() must not run a request either.
    if (!m_server->isListening()) {
        socket->abort();
        return;
    }

    // A tool call running a nested event loop (scripts, wait_for_text)
    // lets this socket's readyRead in again before the outer call has reset
    // the parser, which would dispatch the in-flight request a second time.
    // Leave the new bytes in the socket: the outer call's drain loop below
    // reads them once the current request is done, keeping requests in order.
    if (socket->property("_mcp_busy").toBool())
        return;
    socket->setProperty("_mcp_busy", true);
    auto *idle = socket->findChild<QTimer *>(QStringLiteral("_mcp_idle"));
    if (idle)
        idle->stop();
    struct BusyGuard {
        QPointer<QTcpSocket> s;
        QPointer<QTimer> idle;
        ~BusyGuard() {
            if (!s || s->property("_mcp_pending").toBool())
                return;
            s->setProperty("_mcp_busy", false);
            // The idle period starts once the request is answered
            if (idle && s->state() == QAbstractSocket::ConnectedState) idle->start();
        }
    } busyGuard{socket, idle};

    // Store parser as a property on the socket
    auto *parser = socket->findChild<QObject *>("_mcp_parser");
    McpHttpParser *httpParser;
    if (!parser) {
        auto *wrapper = new QObject(socket);
        wrapper->setObjectName("_mcp_parser");
        httpParser = new McpHttpParser();
        wrapper->setProperty("ptr", QVariant::fromValue(reinterpret_cast<quintptr>(httpParser)));
        connect(socket, &QObject::destroyed, wrapper, [httpParser]() { delete httpParser; });
    } else {
        httpParser = reinterpret_cast<McpHttpParser *>(parser->property("ptr").value<quintptr>());
    }

    // Local helper: write the parser's error response and disconnect the
    // socket. Used by both the first-request error branch and the
    // pipelined-drain error branch so the two paths stay in sync.
    auto sendParseError = [&]() {
        MCP_ERROR(QString("HTTP parse error: %1").arg(httpParser->errorMessage()));
        HttpResponse resp;
        resp.statusCode = httpParser->errorStatusCode();
        switch (resp.statusCode) {
        case 400: resp.statusText = QStringLiteral("Bad Request"); break;
        case 501: resp.statusText = QStringLiteral("Not Implemented"); break;
        default:
            resp.statusCode = 413;
            resp.statusText = QStringLiteral("Payload Too Large");
            break;
        }
        resp.headers["Content-Type"] = "application/json";
        QJsonObject err;
        err["error"] = httpParser->errorMessage();
        resp.body = QJsonDocument(err).toJson(QJsonDocument::Compact);
        resp.headers["Connection"] = "close";
        socket->write(resp.toBytes());
        socket->flush();
        socket->disconnectFromHost();
    };

    if (httpParser->feed(socket->readAll())) {
        handleHttpRequest(socket);
        // The socket (and its httpParser) may have been destroyed during
        // handleHttpRequest if a nested event loop ran and the client
        // disconnected.  Only reset the parser if the socket is still alive.
        if (!socket.isNull())
            httpParser->reset();
        // Drain any additional requests: those that arrived in the same TCP
        // read (reset() keeps the parser's leftover bytes past the parsed
        // body) and those that arrived while the request ran, which the
        // re-entry guard above left unread in the socket.
        // A response that closes the connection ends the loop: no further
        // request on it may run (RFC 9112 section 9.6). handleHttpRequest()
        // refuses one on a closing socket too, but with abort(), which
        // would drop response bytes not yet sent
        while (!socket.isNull() && socket->state() == QAbstractSocket::ConnectedState
               && !socket->property("_mcp_pending").toBool()
               && httpParser->feed(socket->readAll())) {
            handleHttpRequest(socket);
            if (!socket.isNull()) httpParser->reset();
        }
        // A malformed pipelined request (oversized header, bad
        // Content-Length, oversized body) leaves the parser in error
        // state and breaks out of the drain loop. Respond with the same
        // error response + close as the first-request error branch, otherwise the
        // client is left waiting for a response that never comes.
        if (!socket.isNull() && httpParser->hasError()) {
            sendParseError();
        }
    } else if (httpParser->hasError()) {
        sendParseError();
    }
}

void McpServer::finishPendingRequest(QTcpSocket *socket) {
    socket->setProperty("_mcp_pending", false);
    socket->setProperty("_mcp_busy", false);
    if (socket->state() == QAbstractSocket::ConnectedState)
        readClientData(socket);
}

struct McpServer::BatchRequest {
    QPointer<QTcpSocket> socket;
    QString sessionId;
    QJsonArray requests;
    QJsonArray responses;
    qsizetype next = 0;
    std::function<void(const QJsonDocument &)> respond;
    std::function<void()> rejectUnknownSession;
};

void McpServer::continueBatch(const std::shared_ptr<BatchRequest> &batch) {
    const auto &socket = batch->socket;
    while (socket && m_server->isListening() && socket->state() == QAbstractSocket::ConnectedState) {
        if (batch->next == batch->requests.size()) {
            batch->respond(batch->responses.isEmpty() ? QJsonDocument() : QJsonDocument(batch->responses));
            break;
        }
        if (touchProtocolSession(batch->sessionId).isEmpty()) {
            batch->rejectUnknownSession();
            break;
        }
        const QJsonValue member = batch->requests.at(batch->next++);
        if (!member.isObject()) {
            batch->responses.append(jsonRpcError(QJsonValue::Null, -32600,
                                                 "Invalid Request: batch member is not an object"));
            continue;
        }
        const QJsonObject request = member.toObject();
        const auto invalid = invalidRpcRequest(request);
        if (!invalid.isEmpty()) {
            batch->responses.append(invalid);
            continue;
        }
        if (request.value("method").toString() == QLatin1String("initialize")) {
            const QJsonValue id = request.value("id");
            if (!id.isUndefined()) {
                batch->responses.append(jsonRpcError(id, -32600,
                                                     "Invalid Request: initialize cannot be batched"));
            }
            continue;
        }
        const auto deferredResult = [this, batch](const QJsonObject &response) {
            if (!response.isEmpty())
                batch->responses.append(response);
            continueBatch(batch);
        };
        const auto response = handleJsonRpc(request, socket, batch->sessionId, deferredResult);
        if (!response) {
            if (socket)
                socket->setProperty("_mcp_pending", true);
            return;
        }
        if (!response->isEmpty())
            batch->responses.append(*response);
    }

    if (socket && socket->property("_mcp_pending").toBool())
        finishPendingRequest(socket);
}

void McpServer::handleHttpRequest(QTcpSocket *sock) {
    // Guard with QPointer: tool calls (e.g. run_script) enter a nested
    // QEventLoop, during which the client may disconnect and the socket
    // gets destroyed via deleteLater.  Without this guard, writing the
    // response after the tool call returns would be a use-after-free.
    QPointer<QTcpSocket> socket = sock;

    // Every request goes through here, including pipelined ones drained
    // from the parser after an earlier request's tool call (whose nested
    // event loop may have run stop()). None may run once the server is off.
    if (!m_server->isListening() || socket->state() != QAbstractSocket::ConnectedState) {
        socket->abort();
        return;
    }

    auto *wrapper = socket->findChild<QObject *>("_mcp_parser");
    auto *parser = reinterpret_cast<McpHttpParser *>(wrapper->property("ptr").value<quintptr>());
    HttpRequest req = parser->request();
    // Every response to a request that asks to close says so, and the
    // connection is closed once it is written
    auto sendResponse = [socket, closeAfter = req.wantsClose()](HttpResponse &resp) {
        if (!socket || socket->state() != QAbstractSocket::ConnectedState)
            return;
        if (closeAfter)
            resp.headers["Connection"] = "close";
        socket->write(resp.toBytes());
        socket->flush();
        if (closeAfter)
            socket->disconnectFromHost();
    };

    // Accept requests to /mcp or / (some MCP clients use the root)
    if (req.path != "/mcp" && req.path != "/") {
        HttpResponse resp;
        resp.statusCode = 404;
        resp.statusText = "Not Found";
        resp.headers["Content-Type"] = "application/json";
        resp.body = R"({"error":"Not found"})";
        sendResponse(resp);
        return;
    }
    MCP_LOG(QString("HTTP %1 %2").arg(logSafe(req.method), req.path));

    // Refuse requests from web pages: a foreign Origin (cross-site request)
    // or a foreign Host (DNS rebinding). Any page in the user's browser could
    // otherwise call the tools (files, sessions, typing into IBM i).
    auto refuse = [socket, sendResponse, method = req.method](int code, const QString &text,
                                                             const QString &reason) {
        MCP_ERROR(QString("Refused %1 request: %2").arg(logSafe(method), reason));
        HttpResponse resp;
        resp.statusCode = code;
        resp.statusText = text;
        resp.headers["Content-Type"] = "application/json";
        if (code == 401)
            resp.headers["WWW-Authenticate"] = "Bearer";
        QJsonObject err;
        err["error"] = reason;
        resp.body = QJsonDocument(err).toJson(QJsonDocument::Compact);
        resp.headers["Connection"] = "close";
        sendResponse(resp);
        if (socket)
            socket->disconnectFromHost();
    };
    if (!isAllowedHostHeader(req.headers.value("host"))) {
        refuse(403, QStringLiteral("Forbidden"), QStringLiteral("Host must be localhost"));
        return;
    }
    if (!isAllowedOrigin(req.headers.value("origin"))) {
        refuse(403, QStringLiteral("Forbidden"), QStringLiteral("Cross-origin requests are not allowed"));
        return;
    }
    if (!hasValidBearerToken(req.headers.value("authorization"))) {
        refuse(401, QStringLiteral("Unauthorized"),
               QStringLiteral("A valid MCP access token is required"));
        return;
    }
    if (req.method == "POST" && !isJsonContentType(req.headers.value("content-type"))) {
        refuse(415, QStringLiteral("Unsupported Media Type"),
               QStringLiteral("Content-Type must be application/json"));
        return;
    }

    const QString sessionId = req.headers.value("mcp-session-id");
    const auto rejectMissingSession = [&] {
        refuse(400, QStringLiteral("Bad Request"), QStringLiteral("Mcp-Session-Id is required"));
    };
    const auto rejectUnknownSession = [refuse] {
        refuse(404, QStringLiteral("Not Found"), QStringLiteral("MCP protocol session not found"));
    };
    const QString sessionVersion = sessionId.isEmpty() ? QString() : touchProtocolSession(sessionId);
    if (!sessionId.isEmpty() && sessionVersion.isEmpty()) {
        rejectUnknownSession();
        return;
    }
    const QString versionHeader = QStringLiteral("mcp-protocol-version");
    if (req.headers.contains(versionHeader)) {
        const QString version = req.headers.value(versionHeader);
        if (!isSupportedProtocol(version) || (!sessionVersion.isEmpty() && version != sessionVersion)) {
            refuse(400, QStringLiteral("Bad Request"),
                   QStringLiteral("MCP-Protocol-Version must match a supported negotiated version"));
            return;
        }
    }

    // DELETE terminates this protocol session, independently of terminal tabs.
    if (req.method == "DELETE") {
        if (sessionId.isEmpty()) {
            rejectMissingSession();
            return;
        }
        m_protocolSessions.remove(sessionId);
        cancelSessionRequests(sessionId);
        HttpResponse resp;
        resp.statusCode = 202;
        resp.statusText = "Accepted";
        sendResponse(resp);
        return;
    }

    // Handle GET (health check). There is no server-to-client SSE stream,
    // so a Streamable HTTP client asking for one gets 405, as the MCP
    // transport specifies for a server that does not offer it.
    if (req.method == "GET") {
        if (req.headers.value("accept").contains(QLatin1String("text/event-stream"),
                                                 Qt::CaseInsensitive)) {
            if (sessionId.isEmpty()) {
                rejectMissingSession();
                return;
            }
            HttpResponse resp;
            resp.statusCode = 405;
            resp.statusText = "Method Not Allowed";
            // GET stays allowed: without an event-stream Accept it is
            // the health check
            resp.headers["Allow"] = "GET, POST, DELETE";
            sendResponse(resp);
            return;
        }
        HttpResponse resp;
        resp.statusCode = 200;
        resp.headers["Content-Type"] = "application/json";
        resp.body = QJsonDocument(QJsonObject{{"status", "ok"},
                                              {"server", "5250ng-mcp"},
                                              {"version", QCoreApplication::applicationVersion()}})
                        .toJson(QJsonDocument::Compact);
        sendResponse(resp);
        return;
    }

    // Only POST for JSON-RPC
    if (req.method != "POST") {
        HttpResponse resp;
        resp.statusCode = 405;
        resp.statusText = "Method Not Allowed";
        resp.headers["Allow"] = "GET, POST, DELETE";
        sendResponse(resp);
        return;
    }

    // Answer with a JSON-RPC response: an object, a batch array, or
    // nothing (only notifications), which is 202 Accepted with no body
    auto respond = [this, sendResponse, socket](const QJsonDocument &rpc, const QString &newSessionId = {}) {
        HttpResponse resp;
        resp.statusCode = 200;
        resp.headers["Content-Type"] = "application/json";
        if (!newSessionId.isEmpty())
            resp.headers["Mcp-Session-Id"] = newSessionId;
        if (!rpc.isNull()) {
            resp.body = rpc.toJson(QJsonDocument::Compact);
        } else {
            resp.statusCode = 202;
            resp.statusText = "Accepted";
        }
        sendResponse(resp);

        // A quit in a batch can be followed by a deferred response. Close
        // down after the whole HTTP reply, when its bytes have been written.
        const auto shutdownRequested = [](const QJsonValue &response) {
            return response.toObject().value("result").toObject()
                .value("_meta").toObject().value("5250ng/shutdown").toBool();
        };
        bool shutdown = shutdownRequested(rpc.object());
        if (rpc.isArray()) {
            const auto responses = rpc.array();
            shutdown = std::any_of(responses.cbegin(), responses.cend(), shutdownRequested);
        }
        if (shutdown) {
            const auto shutdownServer = [this] {
                stop();
                QTimer::singleShot(0, QCoreApplication::instance(), &QCoreApplication::quit);
            };
            if (socket && socket->bytesToWrite() > 0) {
                connect(socket, &QTcpSocket::disconnected, this, shutdownServer, Qt::QueuedConnection);
                socket->disconnectFromHost();
            } else {
                QMetaObject::invokeMethod(this, shutdownServer, Qt::QueuedConnection);
            }
        }
    };

    // Parse JSON-RPC request
    QJsonParseError parseError;
    QJsonDocument doc = QJsonDocument::fromJson(req.body, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        // QJsonDocument refuses a top-level scalar (1, "x", null) as an
        // illegal value, but that is valid JSON, just not a request
        QJsonParseError wrappedError;
        const QJsonDocument wrapped =
            QJsonDocument::fromJson("[" + req.body + "]", &wrappedError);
        if (wrappedError.error == QJsonParseError::NoError && wrapped.array().size() == 1) {
            respond(QJsonDocument(jsonRpcError(
                QJsonValue::Null, -32600,
                "Invalid Request: expected a JSON-RPC request object or a non-empty batch array")));
            return;
        }
        MCP_ERROR(QString("JSON parse error: %1").arg(parseError.errorString()));
        respond(QJsonDocument(
            jsonRpcError(QJsonValue::Null, -32700, "Parse error: " + parseError.errorString())));
        return;
    }

    // A batch (JSON-RPC 2.0 section 6, supported by MCP 2025-03-26):
    // each member is handled in order, and the responses that are not to
    // notifications are returned as one array
    if (doc.isArray() && !doc.array().isEmpty()) {
        if (sessionId.isEmpty()) {
            rejectMissingSession();
            return;
        }
        if (sessionVersion != kMarchProtocol) {
            refuse(400, QStringLiteral("Bad Request"),
                   QStringLiteral("The negotiated MCP version requires one JSON-RPC message per request"));
            return;
        }
        // Each member costs a response, so a body of tiny members would
        // otherwise make the GUI thread build a response many times its size
        if (doc.array().size() > kMaxBatchSize) {
            respond(QJsonDocument(jsonRpcError(
                QJsonValue::Null, -32600,
                QString("Invalid Request: a batch may hold at most %1 messages").arg(kMaxBatchSize))));
            return;
        }
        auto batch = std::make_shared<BatchRequest>();
        batch->socket = socket;
        batch->sessionId = sessionId;
        batch->requests = doc.array();
        batch->respond = [respond](const QJsonDocument &response) { respond(response); };
        batch->rejectUnknownSession = rejectUnknownSession;
        continueBatch(batch);
        return;
    }

    // Valid JSON that is neither a request object nor a non-empty batch
    if (!doc.isObject()) {
        respond(QJsonDocument(jsonRpcError(
            QJsonValue::Null, -32600,
            "Invalid Request: expected a JSON-RPC request object or a non-empty batch array")));
        return;
    }

    const QJsonObject request = doc.object();
    const auto invalid = invalidRpcRequest(request);
    if (!invalid.isEmpty()) {
        respond(QJsonDocument(invalid));
        return;
    }
    const bool initialize = request.value("method").toString() == QLatin1String("initialize");
    if (sessionId.isEmpty() && !initialize) {
        rejectMissingSession();
        return;
    }
    if (initialize) {
        if (!sessionId.isEmpty()) {
            refuse(400, QStringLiteral("Bad Request"),
                   QStringLiteral("Omit Mcp-Session-Id to initialize a new session"));
            return;
        }
        if (request.value("id").isUndefined()) {
            respond(QJsonDocument(jsonRpcError(QJsonValue::Null, -32600,
                "Invalid Request: initialize must be a JSON-RPC request with an id")));
            return;
        }
    }

    const auto deferredResult = [this, socket, respond](const QJsonObject &response) {
        if (!socket || !m_server->isListening() || socket->state() != QAbstractSocket::ConnectedState)
            return;
        respond(response.isEmpty() ? QJsonDocument() : QJsonDocument(response));
        if (socket)
            finishPendingRequest(socket);
    };
    const auto rpcResponse = handleJsonRpc(request, socket, sessionId, deferredResult);
    if (!rpcResponse) {
        if (socket)
            socket->setProperty("_mcp_pending", true);
        return;
    }

    // The client may have disconnected while a tool call was running
    // inside a nested event loop (e.g. run_script, create_session).
    if (socket.isNull() || socket->state() != QAbstractSocket::ConnectedState ||
        !m_server->isListening()) {
        MCP_LOG("Client disconnected before response could be sent");
        return;
    }

    // Only send body if there is a response (notifications have no response)
    QString newSessionId;
    if (initialize && rpcResponse->contains("result")) {
        do {
            newSessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        } while (m_protocolSessions.contains(newSessionId));
        // The least recently used entry is discarded when the cache is full.
        m_protocolSessions.insert(newSessionId, new ProtocolSession{
            QDeadlineTimer(m_protocolSessionIdleTimeoutMs),
            rpcResponse->value("result").toObject().value("protocolVersion").toString(),
        });
        cancelEvictedSessionRequests();
        MCP_LOG("Initialized MCP protocol session");
    }
    respond(rpcResponse->isEmpty() ? QJsonDocument() : QJsonDocument(*rpcResponse), newSessionId);
}

std::optional<QJsonObject> McpServer::handleJsonRpc(const QJsonObject &request, QTcpSocket *client,
                                                   const QString &sessionId,
                                                   McpToolHandler::DeferredResult deferredResult) {
    QPointer<QTcpSocket> socket(client);
    QString method = request.value("method").toString();
    QJsonValue id = request.value("id");
    QJsonObject params = request.value("params").toObject();

    QString ts = QDateTime::currentDateTime().toString("hh:mm:ss");
    const QString toolName = params.value("name").toString();
    const bool includeToolPreview = toolName != agent::kToolReadFile;
    const auto logResponse = [this, ts, method, includeToolPreview](const QJsonObject &response) {
        logJsonRpcResponse(ts, method, response, includeToolPreview);
    };

    // Build log prefix. The method and tool name come from the client, so
    // anything but short printable ASCII is escaped before it is logged.
    QString logMethod = logSafe(method);
    if (method == "tools/call")
        logMethod += ": " + logSafe(toolName);

    emit requestLog(QString("[%1] -> %2").arg(ts, logMethod));

    // Cancellation targets an in-progress request owned by the authenticated
    // protocol session. A late or malformed notification is still one-way.
    if (method == "notifications/cancelled" && id.isUndefined()) {
        const auto cancellation = m_activeRequests.value(sessionId)
                                      .value(requestIdKey(params.value("requestId")));
        if (cancellation)
            cancellation->cancel();
        return QJsonObject();
    }

    // Other notifications have no response.
    if (id.isUndefined()) {
        return QJsonObject();
    }

    QJsonObject response;
    if (method == "initialize") {
        const QJsonValue requested = params.value("protocolVersion");
        if (!requested.isUndefined() && (!requested.isString() || requested.toString().isEmpty())) {
            response = jsonRpcError(id, -32602, QStringLiteral("Invalid protocolVersion"));
        } else {
            // Legacy callers that omit a version retain the March behavior.
            const QString version = requested.toString(kMarchProtocol);
            response = jsonRpcResult(id, handleInitialize(isSupportedProtocol(version) ? version : kJuneProtocol));
        }
    } else if (method == "ping")       response = jsonRpcResult(id, handlePing());
    else if (method == "tools/list")   response = jsonRpcResult(id, handleToolsList(params));
    else if (method == "tools/call") {
        // An unknown tool is a protocol error (MCP tools "Error Handling"),
        // not a tool result with isError
        const QJsonValue nameValue = params.value("name");
        const QString &name = toolName;
        if (!nameValue.isString() || !m_toolHandler->hasTool(name))
            response = jsonRpcError(id, -32602, McpToolHandler::unknownToolMessage(name));
        else {
            const QByteArray idKey = requestIdKey(id);
            if (m_activeRequests.value(sessionId).contains(idKey)) {
                response = jsonRpcError(id, -32600, "Invalid Request: this request id is already active");
                logResponse(response);
                return response;
            }
            if (!socket || socket->state() != QAbstractSocket::ConnectedState)
                return QJsonObject();

            // The request-log signal above can reenter the server. An
            // evicted session must not start work after its cancellation sweep.
            if (!m_protocolSessions.contains(sessionId)) {
                response = jsonRpcError(id, -32000, "MCP protocol session no longer exists.");
                logResponse(response);
                return response;
            }

            const auto cancellation = std::make_shared<McpRequestCancellation>();
            m_activeRequests[sessionId].insert(idKey, cancellation.get());
            connect(cancellation.get(), &QObject::destroyed, this,
                    [this, sessionId, idKey, raw = cancellation.get()] {
                forgetRequest(sessionId, idKey, raw);
            });
            connect(socket, &QTcpSocket::disconnected, cancellation.get(), &McpRequestCancellation::cancel);
            const auto finish = [this, logResponse, id, sessionId, idKey, cancellation,
                                 callback = std::move(deferredResult)](const QJsonObject &result) {
                forgetRequest(sessionId, idKey, cancellation.get());
                if (cancellation->isCancelled()) {
                    callback({});
                    return;
                }
                const QJsonObject response = jsonRpcResult(id, result);
                logResponse(response);
                callback(response);
            };
            const auto result = m_toolHandler->callTool(name, params.value("arguments").toObject(),
                                                       {socket, cancellation.get(), finish});
            if (result.isEmpty())
                return std::nullopt;
            forgetRequest(sessionId, idKey, cancellation.get());
            if (cancellation->isCancelled())
                return QJsonObject();
            response = jsonRpcResult(id, result);
        }
    }
    else                               response = jsonRpcError(id, -32601, "Method not found: " + method);

    logResponse(response);
    return response;
}

void McpServer::logJsonRpcResponse(const QString &ts, const QString &method,
                                   const QJsonObject &response, bool includeToolPreview) {
    bool isError = response.contains("error");
    if (isError) {
        QString errMsg = response["error"].toObject()["message"].toString();
        emit requestLog(QString("[%1] <- ERROR: %2").arg(ts, sanitizeForLog(errMsg)));
    } else {
        QJsonObject result = response["result"].toObject();
        if (method == "tools/call") {
            bool toolError = result.value("isError").toBool();
            QJsonArray content = result.value("content").toArray();
            const QString status = toolError ? QStringLiteral("TOOL ERROR") : QStringLiteral("OK");
            if (includeToolPreview && !content.isEmpty()) {
                const QString preview = sanitizeForLog(content[0].toObject()["text"].toString());
                emit requestLog(QString("[%1] <- %2 (%3)").arg(ts, status, preview));
            } else {
                emit requestLog(QString("[%1] <- %2").arg(ts, status));
            }
        } else if (method == "tools/list") {
            int count = result.value("tools").toArray().size();
            emit requestLog(QString("[%1] <- OK (%2 tools)").arg(ts).arg(count));
        } else {
            emit requestLog(QString("[%1] <- OK").arg(ts));
        }
    }

}

QJsonObject McpServer::handleInitialize(const QString &version) {
    QJsonObject capabilities;
    QJsonObject toolsCap;
    toolsCap["listChanged"] = false;
    capabilities["tools"] = toolsCap;

    QJsonObject serverInfo;
    serverInfo["name"] = "5250ng-mcp";
    serverInfo["version"] = QCoreApplication::applicationVersion();

    QJsonObject result;
    result["protocolVersion"] = version;
    result["capabilities"] = capabilities;
    result["serverInfo"] = serverInfo;
    return result;
}

QJsonObject McpServer::handlePing() {
    return QJsonObject();
}

QJsonObject McpServer::handleToolsList(const QJsonObject &params) {
    Q_UNUSED(params);
    QJsonObject result;
    result["tools"] = m_toolHandler->listTools();
    return result;
}

QJsonObject McpServer::jsonRpcResult(const QJsonValue &id, const QJsonObject &result) {
    QJsonObject resp;
    resp["jsonrpc"] = "2.0";
    resp["id"] = id;
    resp["result"] = result;
    return resp;
}

QJsonObject McpServer::jsonRpcError(const QJsonValue &id, int code, const QString &message) {
    QJsonObject err;
    err["code"] = code;
    err["message"] = message;

    QJsonObject resp;
    resp["jsonrpc"] = "2.0";
    resp["id"] = id;
    resp["error"] = err;
    return resp;
}

} // namespace mcp
