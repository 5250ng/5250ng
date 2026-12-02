// 5250ng - A modern IBM TN5250 terminal emulator
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "mcp/McpServer.h"
#include <QByteArray>
#include <QElapsedTimer>
#include <QTcpSocket>
#include <QtTest/QTest>

namespace mcp_test {

inline QByteArray headerValue(const QByteArray &headers, const QByteArray &name) {
    for (const auto &line : headers.split('\n')) {
        const auto colon = line.indexOf(':');
        if (colon > 0 && line.left(colon).compare(name, Qt::CaseInsensitive) == 0)
            return line.mid(colon + 1).trimmed();
    }
    return {};
}

inline QByteArray sessionHeader(const QByteArray &sessionId) {
    if (sessionId.isEmpty())
        return {};
    return "Mcp-Session-Id: " + sessionId + "\r\n";
}

inline QByteArray authorizationHeader(const mcp::McpServer &server) {
    return "Authorization: Bearer " + server.bearerToken() + "\r\n";
}

inline QByteArray requestHeaders(const mcp::McpServer &server, const QByteArray &sessionId) {
    return authorizationHeader(server) + sessionHeader(sessionId);
}

inline QByteArray send(mcp::McpServer &server, const QByteArray &request) {
    QTcpSocket client;
    client.connectToHost(QHostAddress::LocalHost, server.port());
    if (!client.waitForConnected(5000))
        return {};
    client.write(request);

    QByteArray response;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 3000) {
        QTest::qWait(20);
        response += client.readAll();
        const auto split = response.indexOf("\r\n\r\n");
        if (split >= 0) {
            const auto bodySize = headerValue(response.left(split), "Content-Length").toLongLong();
            if (response.size() >= split + 4 + bodySize)
                return response;
        }
        if (client.state() == QAbstractSocket::UnconnectedState)
            break;
    }
    return response;
}

inline QByteArray post(mcp::McpServer &server, const QByteArray &body,
                       const QByteArray &sessionId = {}) {
    return send(server, "POST /mcp HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\n"
                + requestHeaders(server, sessionId) + "Content-Length: " + QByteArray::number(body.size())
                + "\r\n\r\n" + body);
}

inline QByteArray initialize(mcp::McpServer &server) {
    const QByteArray response = post(server,
        R"({"jsonrpc":"2.0","id":0,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{},"clientInfo":{"name":"QtTest","version":"1"}}})");
    const auto split = response.indexOf("\r\n\r\n");
    if (!response.startsWith("HTTP/1.1 200") || split < 0)
        return {};
    const QByteArray sessionId = headerValue(response.left(split), "Mcp-Session-Id");
    if (sessionId.isEmpty() || !post(server,
            R"({"jsonrpc":"2.0","method":"notifications/initialized"})", sessionId)
                .startsWith("HTTP/1.1 202"))
        return {};
    return sessionId;
}

} // namespace mcp_test
