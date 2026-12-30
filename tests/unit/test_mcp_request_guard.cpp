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

#include "mcp_test_transport.h"
#include "mcp/mcp_request_guard.h"
#include "logger/logger.h"
#include <QApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QtTest/QtTest>

// Web pages must not be able to drive the localhost MCP server, neither by
// a cross-site POST nor after DNS rebinding; MCP clients keep working.
class TestMcpRequestGuard : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        qunsetenv("MCP_5250NG_TOKEN");
    }

    void hostHeader_data() {
        QTest::addColumn<QString>("host");
        QTest::addColumn<bool>("allowed");
        QTest::newRow("localhost:port") << "localhost:9250" << true;
        QTest::newRow("127.0.0.1") << "127.0.0.1" << true;
        QTest::newRow("[::1]:9250") << "[::1]:9250" << true;
        QTest::newRow("LOCALHOST") << "LOCALHOST:9250" << true;
        QTest::newRow("absent") << "" << true;
        QTest::newRow("rebound name") << "rebind.attacker.example:9250" << false;
        QTest::newRow("localhost suffix") << "localhost.attacker.example" << false;
        QTest::newRow("other address") << "192.168.1.10:9250" << false;
        QTest::newRow("userinfo") << "localhost@evil.example" << false;
    }
    void hostHeader() {
        QFETCH(QString, host);
        QFETCH(bool, allowed);
        QCOMPARE(mcp::isAllowedHostHeader(host), allowed);
    }

    void origin_data() {
        QTest::addColumn<QString>("origin");
        QTest::addColumn<bool>("allowed");
        QTest::newRow("absent") << "" << true;
        QTest::newRow("loopback") << "http://127.0.0.1:6274" << true;
        QTest::newRow("localhost") << "http://localhost:3000" << true;
        QTest::newRow("foreign") << "http://evil.example" << false;
        QTest::newRow("null") << "null" << false;
        QTest::newRow("file") << "file://" << false;
    }
    void origin() {
        QFETCH(QString, origin);
        QFETCH(bool, allowed);
        QCOMPARE(mcp::isAllowedOrigin(origin), allowed);
    }

    void contentType() {
        QVERIFY(mcp::isJsonContentType("application/json"));
        QVERIFY(mcp::isJsonContentType("Application/JSON; charset=utf-8"));
        QVERIFY(!mcp::isJsonContentType("text/plain"));
        QVERIFY(!mcp::isJsonContentType("application/x-www-form-urlencoded"));
        QVERIFY(!mcp::isJsonContentType(""));
    }

    // The issue's request: a page posting text/plain with a foreign Origin
    // and a rebound Host gets no tool result, each check alone is enough,
    // and a normal MCP client request still works.
    void serverRefusesBrowserRequests() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray call =
            R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"list_sessions","arguments":{}}})";
        const QByteArray local = "Host: 127.0.0.1\r\n";

        QByteArray r = post(server, "Origin: http://evil.example\r\nHost: rebind.attacker.example\r\n"
                                    "Content-Type: text/plain\r\n", call);
        QVERIFY2(r.startsWith("HTTP/1.1 403") && !r.contains("\"result\""), r.constData());
        r = post(server, "Host: rebind.attacker.example\r\nContent-Type: application/json\r\n"
                     + mcp_test::authorizationHeader(server), call);
        QVERIFY2(r.startsWith("HTTP/1.1 403"), r.constData());
        r = post(server, local + "Origin: http://evil.example\r\nContent-Type: application/json\r\n"
                     + mcp_test::authorizationHeader(server), call);
        QVERIFY2(r.startsWith("HTTP/1.1 403"), r.constData());
        r = post(server, local + "Content-Type: text/plain\r\n"
                     + mcp_test::authorizationHeader(server), call);
        QVERIFY2(r.startsWith("HTTP/1.1 415"), r.constData());

        const QByteArray sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());
        r = post(server, local + "Content-Type: application/json\r\n"
                     + mcp_test::requestHeaders(server, sessionId), call);
        QVERIFY2(r.startsWith("HTTP/1.1 200") && r.contains("\"result\""), r.constData());
    }

    // Issue #429: there is no SSE stream, so a client asking for one gets
    // 405 (MCP Streamable HTTP); a plain GET keeps its health check
    void getEventStreamIs405() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());
        const QByteArray streamRequest =
            "GET /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nAccept: text/event-stream\r\n"
            + mcp_test::authorizationHeader(server);
        QByteArray r = mcp_test::send(server, streamRequest + "\r\n");
        QVERIFY2(r.startsWith("HTTP/1.1 400"), r.constData());
        r = mcp_test::send(server, streamRequest + mcp_test::sessionHeader("unknown-session") + "\r\n");
        QVERIFY2(r.startsWith("HTTP/1.1 404"), r.constData());
        r = mcp_test::send(server, streamRequest + mcp_test::sessionHeader(sessionId)
                                 + "Connection: close\r\n\r\n");
        QVERIFY2(r.startsWith("HTTP/1.1 405"), r.constData());
        QVERIFY2(r.contains("Allow: GET, POST, DELETE"), r.constData());
        QVERIFY2(r.contains("Connection: close"), r.constData());
        r = mcp_test::send(server, "GET /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                         "Accept: application/json, Text/Event-Stream\r\n"
                         + mcp_test::requestHeaders(server, sessionId) + "\r\n");
        QVERIFY2(r.startsWith("HTTP/1.1 405"), r.constData());
        r = mcp_test::send(server, "GET /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                                 "Accept: application/json\r\n"
                                 + mcp_test::authorizationHeader(server) + "\r\n");
        QVERIFY2(r.startsWith("HTTP/1.1 200") && r.contains("\"status\":\"ok\""), r.constData());
    }

    // A client reads the release it talks to from initialize and from the
    // health check.
    void serverReportsTheApplicationVersion() {
        const QString original = QCoreApplication::applicationVersion();
        const auto restore = qScopeGuard([original] { QCoreApplication::setApplicationVersion(original); });
        QCoreApplication::setApplicationVersion(QStringLiteral("9.8.7"));
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const auto json = [](const QByteArray &response) {
            return QJsonDocument::fromJson(response.mid(response.indexOf("\r\n\r\n") + 4)).object();
        };

        const QByteArray initializeRequest =
            R"({"jsonrpc":"2.0","id":0,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{},"clientInfo":{"name":"QtTest","version":"1"}}})";
        const QJsonObject serverInfo = json(mcp_test::post(server, initializeRequest))
            .value("result").toObject().value("serverInfo").toObject();
        QCOMPARE(serverInfo.value("name").toString(), QStringLiteral("5250ng-mcp"));
        QCOMPARE(serverInfo.value("version").toString(), QStringLiteral("9.8.7"));

        const QByteArray get = "GET /mcp HTTP/1.1\r\nHost: localhost\r\n" + mcp_test::authorizationHeader(server) + "\r\n";
        const QJsonObject health = json(mcp_test::send(server, get));
        QCOMPARE(health.value("status").toString(), QStringLiteral("ok"));
        QCOMPARE(health.value("version").toString(), QStringLiteral("9.8.7"));
    }

    void bearerAuthenticationPrecedesSessionDispatch() {
        auto *log = logger::Logger::instance();
        const auto oldLevel = log->logLevel();
        const auto restoreLevel = qScopeGuard([&] { log->setLogLevel(oldLevel); });
        log->setLogLevel(logger::LogLevel::Debug);

        mcp::McpServer server;
        QVERIFY(server.start(0));
        QVERIFY(server.bearerToken().size() == 64);
        QSignalSpy dispatch(&server, &mcp::McpServer::requestLog);
        const QByteArray init = R"({"jsonrpc":"2.0","id":1,"method":"initialize"})";
        const QByteArray headers = "Host: localhost\r\nContent-Type: application/json\r\n";
        QByteArray wrongToken = server.bearerToken();
        wrongToken[0] = wrongToken.at(0) == '0' ? '1' : '0';

        for (const QByteArray &authorization : {QByteArray(), "Authorization: Bearer " + wrongToken + "\r\n",
                                                  "Authorization: Basic " + server.bearerToken() + "\r\n"}) {
            const auto response = post(server, headers + authorization, init);
            QVERIFY(response.startsWith("HTTP/1.1 401"));
            QVERIFY(response.contains("WWW-Authenticate: Bearer\r\n"));
            QVERIFY(!response.contains("Mcp-Session-Id:"));
            QVERIFY(!response.contains(server.bearerToken()) && !response.contains(wrongToken));
        }
        QCOMPARE(dispatch.size(), 0);

        const auto validAuth = "Authorization: bearer  " + server.bearerToken() + "\r\n";
        auto response = post(server, headers + validAuth + validAuth, init);
        QVERIFY(response.startsWith("HTTP/1.1 400"));
        QCOMPARE(dispatch.size(), 0);

        response = post(server, headers + validAuth, init);
        QVERIFY(response.startsWith("HTTP/1.1 200"));
        const QByteArray sessionId = mcp_test::headerValue(response.left(response.indexOf("\r\n\r\n")),
                                                           "Mcp-Session-Id");
        QVERIFY(!sessionId.isEmpty());
        QVERIFY(!response.contains(server.bearerToken()));
        QCOMPARE(dispatch.size(), 2);

        const QByteArray get = "GET /mcp HTTP/1.1\r\nHost: localhost\r\n";
        QVERIFY(mcp_test::send(server, get + "\r\n").startsWith("HTTP/1.1 401"));
        QVERIFY(mcp_test::send(server, get + validAuth + "\r\n").startsWith("HTTP/1.1 200"));
        const QByteArray deleteWithoutToken = "DELETE /mcp HTTP/1.1\r\nHost: localhost\r\n"
            + mcp_test::sessionHeader(sessionId) + "\r\n";
        QVERIFY(mcp_test::send(server, deleteWithoutToken).startsWith("HTTP/1.1 401"));
        const QByteArray ping = R"({"jsonrpc":"2.0","id":2,"method":"ping"})";
        QVERIFY(mcp_test::post(server, ping, sessionId).startsWith("HTTP/1.1 200"));
        const auto tokenInTarget = "GET /mcp?access_token=" + server.bearerToken()
            + " HTTP/1.1\r\nHost: localhost\r\n\r\n";
        const auto invalidTarget = mcp_test::send(server, tokenInTarget);
        QVERIFY(invalidTarget.startsWith("HTTP/1.1 404"));
        QVERIFY(!invalidTarget.contains(server.bearerToken()));
        const QString diagnostics = log->recentLogs().join('\n');
        QVERIFY(!diagnostics.contains(QString::fromLatin1(server.bearerToken())));
        QVERIFY(!diagnostics.contains(QString::fromLatin1(wrongToken)));
    }

    void accessTokenLastsForTheServerLifetime() {
        mcp::McpServer server;
        const QByteArray token = server.bearerToken();
        QVERIFY(token.size() == 64);
        QVERIFY(server.start(0));
        server.stop();
        QVERIFY(server.start(0));
        QVERIFY(server.bearerToken() == token);

        mcp::McpServer nextLaunch;
        QVERIFY(nextLaunch.bearerToken().size() == 64);
        QVERIFY(nextLaunch.bearerToken() != token);
    }

    void launcherTokenAuthenticatesRequests() {
        const QByteArray token = QByteArray(15, 'a') + '-' + QByteArray(16, 'Z');
        QVERIFY(qputenv("MCP_5250NG_TOKEN", token));
        const auto clearToken = qScopeGuard([] { qunsetenv("MCP_5250NG_TOKEN"); });

        mcp::McpServer server;
        QCOMPARE(server.bearerToken(), token);
        QVERIFY(server.start(0));
        const QByteArray request = "GET /mcp HTTP/1.1\r\nHost: localhost\r\n";
        QVERIFY(mcp_test::send(server, request + "\r\n").startsWith("HTTP/1.1 401"));
        auto response = mcp_test::send(server, request + "Authorization: Bearer " + token + "\r\n\r\n");
        QVERIFY(response.startsWith("HTTP/1.1 200"));
        QVERIFY(!response.contains(token));
    }

    void invalidLauncherTokenFallsBack_data() {
        QTest::addColumn<QByteArray>("token");
        const QByteArray base = "synthetic-invalid-token-for-tests";
        QTest::newRow("too short") << base.left(31);
        QTest::newRow("too long") << base.leftJustified(4097, 'x');
        QTest::newRow("newline") << (base + '\n');
        QTest::newRow("non-ASCII") << (base + '\xE9');
        QTest::newRow("leading space") << (' ' + base);
        QTest::newRow("trailing space") << (base + ' ');
        QTest::newRow("embedded space") << (base + " x");
    }

    void invalidLauncherTokenFallsBack() {
        QFETCH(QByteArray, token);
        QVERIFY(qputenv("MCP_5250NG_TOKEN", token));
        const auto clearToken = qScopeGuard([] { qunsetenv("MCP_5250NG_TOKEN"); });

        QSignalSpy logs(logger::Logger::instance(), &logger::Logger::logMessage);
        mcp::McpServer server;
        QVERIFY(server.bearerToken().size() == 64);
        QVERIFY(server.bearerToken() != token);
        QCOMPARE(logs.size(), 1);
        const QString diagnostic = logs.first().at(1).toString();
        QVERIFY(diagnostic.contains("Ignoring MCP_5250NG_TOKEN"));
        QVERIFY(!diagnostic.contains("synthetic-invalid-token-for-test"));

        QVERIFY(server.start(0));
        QVERIFY(!mcp_test::initialize(server).isEmpty());
    }

  private:
    static QByteArray post(mcp::McpServer &server, const QByteArray &headers, const QByteArray &body) {
        return mcp_test::send(server, "POST /mcp HTTP/1.1\r\n" + headers + "Content-Length: "
                                 + QByteArray::number(body.size()) + "\r\n\r\n" + body);
    }
};

QTEST_MAIN(TestMcpRequestGuard)
#include "test_mcp_request_guard.moc"
