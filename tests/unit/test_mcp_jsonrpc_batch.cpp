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
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QtTest/QtTest>

// Regression tests for issue #427: a JSON-RPC batch, or any other valid
// JSON that is not an object, was answered with -32700 "Parse error: no
// error occurred".
class TestMcpJsonRpcBatch : public QObject {
    Q_OBJECT

    struct Reply {
        int status = 0;
        QByteArray body;
    };

    static Reply post(mcp::McpServer &server, const QByteArray &sessionId,
                      const QByteArray &body) {
        const auto response = mcp_test::post(server, body, sessionId);
        const auto split = response.indexOf("\r\n\r\n");
        if (split < 0)
            return {};
        return {response.mid(9, 3).toInt(), response.mid(split + 4)};
    }

    static QJsonObject errorOf(const QByteArray &body) {
        return QJsonDocument::fromJson(body).object().value("error").toObject();
    }

    static int deleteSession(mcp::McpServer &server, const QByteArray &sessionId) {
        return mcp_test::send(server, "DELETE /mcp HTTP/1.1\r\nHost: localhost\r\n"
                   + mcp_test::requestHeaders(server, sessionId) + "\r\n").mid(9, 3).toInt();
    }

  private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

    void protocolSessionsAreIndependent() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray first = mcp_test::initialize(server);
        const QByteArray second = mcp_test::initialize(server);
        QVERIFY(!first.isEmpty() && !second.isEmpty() && first != second);

        const QByteArray ping = R"({"jsonrpc":"2.0","id":7,"method":"ping"})";
        const auto firstReply = mcp_test::post(server, ping, first);
        QVERIFY(firstReply.startsWith("HTTP/1.1 200"));
        QVERIFY(firstReply.contains("\"result\""));
        QVERIFY(!firstReply.contains(second));
        QCOMPARE(post(server, second, ping).status, 200);
        QCOMPARE(post(server, {}, ping).status, 400);
        QCOMPARE(post(server, "unrecognized-session", ping).status, 404);
        QCOMPARE(deleteSession(server, {}), 400);
        QCOMPARE(deleteSession(server, "unrecognized-session"), 404);

        QCOMPARE(deleteSession(server, first), 202);
        QCOMPARE(deleteSession(server, first), 404);
        QCOMPARE(post(server, first, ping).status, 404);
        QCOMPARE(post(server, second, ping).status, 200);
        QVERIFY(!mcp_test::initialize(server).isEmpty());
    }

    void onlyStandaloneInitializeCanOpenASession() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray init = R"({"jsonrpc":"2.0","id":1,"method":"initialize"})";
        const QByteArray initialized = mcp_test::post(server, init);
        QVERIFY(initialized.startsWith("HTTP/1.1 200"));
        const auto sessionId = mcp_test::headerValue(initialized.left(initialized.indexOf("\r\n\r\n")),
                                                      "Mcp-Session-Id");
        QVERIFY(!sessionId.isEmpty());
        QCOMPARE(post(server, sessionId, init).status, 400);
        QCOMPARE(post(server, {}, "[" + init + "]").status, 400);
        QCOMPARE(post(server, "unrecognized-session", init).status, 404);
        const auto invalid = mcp_test::post(server, R"({"jsonrpc":"2.0","method":"initialize"})");
        QVERIFY(invalid.contains("\"code\":-32600"));
        QVERIFY(!invalid.contains("Mcp-Session-Id:"));

        const QByteArray duplicate = mcp_test::send(server,
            "DELETE /mcp HTTP/1.1\r\nHost: localhost\r\n" + mcp_test::requestHeaders(server, sessionId)
            + mcp_test::sessionHeader(sessionId) + "\r\n");
        QVERIFY(duplicate.startsWith("HTTP/1.1 400"));
        QCOMPARE(deleteSession(server, sessionId), 202);
    }

    void protocolVersionIsSelectedAndBoundToTheSession() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        auto initialize = [&server](const QJsonValue &version) {
            return mcp_test::post(server, QJsonDocument(QJsonObject{
                {"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                {"params", QJsonObject{{"protocolVersion", version}}},
            }).toJson(QJsonDocument::Compact));
        };
        auto sessionHeaderOf = [](const QByteArray &response) {
            return mcp_test::headerValue(response.left(response.indexOf("\r\n\r\n")), "Mcp-Session-Id");
        };
        const auto march = initialize("2025-03-26");
        const auto june = initialize("2025-06-18");
        const auto fallback = initialize("2030-01-01");
        const auto invalid = initialize(123);
        QVERIFY(march.contains("\"protocolVersion\":\"2025-03-26\""));
        QVERIFY(june.contains("\"protocolVersion\":\"2025-06-18\""));
        QVERIFY(fallback.contains("\"protocolVersion\":\"2025-06-18\""));
        QVERIFY(sessionHeaderOf(invalid).isEmpty());
        QVERIFY(invalid.contains("\"code\":-32602"));

        const auto marchId = sessionHeaderOf(march);
        const auto juneId = sessionHeaderOf(june);
        QVERIFY(!marchId.isEmpty() && !juneId.isEmpty() && marchId != juneId);
        const QByteArray ping = R"({"jsonrpc":"2.0","id":9,"method":"ping"})";
        const QByteArray batch = "[" + ping + "]";
        QVERIFY(post(server, marchId, batch).body.startsWith('['));
        QCOMPARE(post(server, juneId, batch).status, 400);
        QCOMPARE(post(server, juneId, ping).status, 200);
        auto withVersion = [&](const QByteArray &versionHeader) {
            return mcp_test::send(server,
                "POST /mcp HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\n"
                + mcp_test::requestHeaders(server, juneId) + versionHeader
                + "Content-Length: " + QByteArray::number(ping.size()) + "\r\n\r\n" + ping);
        };
        QVERIFY(withVersion("MCP-Protocol-Version: 2025-06-18\r\n").startsWith("HTTP/1.1 200"));
        QVERIFY(withVersion("MCP-Protocol-Version: 2025-03-26\r\n").startsWith("HTTP/1.1 400"));
        QVERIFY(withVersion("MCP-Protocol-Version: invalid\r\n").startsWith("HTTP/1.1 400"));
        QVERIFY(withVersion("MCP-Protocol-Version: 2025-06-18\r\nMCP-Protocol-Version: 2025-06-18\r\n")
                    .startsWith("HTTP/1.1 400"));
    }

    void stoppingClearsProtocolSessions() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray previous = mcp_test::initialize(server);
        QVERIFY(!previous.isEmpty());
        server.stop();
        QVERIFY(server.start(0));
        const QByteArray ping = R"({"jsonrpc":"2.0","id":1,"method":"ping"})";
        QCOMPARE(post(server, previous, ping).status, 404);
        const QByteArray current = mcp_test::initialize(server);
        QVERIFY(!current.isEmpty());
        QCOMPARE(post(server, current, ping).status, 200);
    }

    void expiredProtocolSessionReturns404() {
        mcp::McpServer server;
        server.setProtocolSessionLimits(2, 0);
        QVERIFY(server.start(0));
        const auto init = mcp_test::post(server,
            R"({"jsonrpc":"2.0","id":1,"method":"initialize"})");
        const QByteArray id = mcp_test::headerValue(init.left(init.indexOf("\r\n\r\n")),
                                                    "Mcp-Session-Id");
        QVERIFY(!id.isEmpty());
        QCOMPARE(post(server, id, R"({"jsonrpc":"2.0","id":2,"method":"ping"})").status, 404);
        QCOMPARE(deleteSession(server, id), 404);
    }

    void leastRecentlyUsedProtocolSessionIsEvicted() {
        mcp::McpServer server;
        server.setProtocolSessionLimits(2, 60000);
        QVERIFY(server.start(0));
        const QByteArray first = mcp_test::initialize(server);
        const QByteArray second = mcp_test::initialize(server);
        QVERIFY(!first.isEmpty() && !second.isEmpty());
        const QByteArray ping = R"({"jsonrpc":"2.0","id":1,"method":"ping"})";
        QCOMPARE(post(server, first, ping).status, 200);

        const QByteArray third = mcp_test::initialize(server);
        QVERIFY(!third.isEmpty());
        QCOMPARE(post(server, second, ping).status, 404);
        QCOMPARE(post(server, first, ping).status, 200);
        QCOMPARE(post(server, third, ping).status, 200);
    }

    void deletingDuringABatchStopsItsRemainingRequests() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());

        int handled = 0;
        int deleteStatus = 0;
        connect(&server, &mcp::McpServer::requestLog, this, [&](const QString &entry) {
            if (entry.endsWith(QStringLiteral("] -> ping")) && ++handled == 1)
                deleteStatus = deleteSession(server, sessionId);
        });
        const Reply reply = post(server, sessionId,
            R"([{"jsonrpc":"2.0","id":1,"method":"ping"},{"jsonrpc":"2.0","id":2,"method":"ping"}])");
        QCOMPARE(deleteStatus, 202);
        QCOMPARE(handled, 1);
        QCOMPARE(reply.status, 404);
    }

    void batchIsProcessedInOrder() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());
        const Reply r = post(server, sessionId, R"([{"jsonrpc":"2.0","id":1,"method":"ping"},)"
                                     R"({"jsonrpc":"2.0","method":"notifications/initialized"},)"
                                     R"({"jsonrpc":"2.0","id":"b","method":"tools/list"},)"
                                     R"({"jsonrpc":"2.0","id":3,"method":"no/such"}])");
        QCOMPARE(r.status, 200);
        const QJsonArray responses = QJsonDocument::fromJson(r.body).array();
        // The notification has no response
        QCOMPARE(responses.size(), 3);
        QCOMPARE(responses[0].toObject().value("id").toInt(), 1);
        QVERIFY(responses[0].toObject().contains("result"));
        QCOMPARE(responses[1].toObject().value("id").toString(), QStringLiteral("b"));
        QVERIFY(!responses[1].toObject().value("result").toObject().value("tools").toArray().isEmpty());
        QCOMPARE(responses[2].toObject().value("error").toObject().value("code").toInt(), -32601);
    }

    void nonObjectMembersAreInvalidRequests() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());
        const Reply r = post(server, sessionId, R"([1,{"jsonrpc":"2.0","id":2,"method":"ping"}])");
        QCOMPARE(r.status, 200);
        const QJsonArray responses = QJsonDocument::fromJson(r.body).array();
        QCOMPARE(responses.size(), 2);
        QCOMPARE(responses[0].toObject().value("error").toObject().value("code").toInt(), -32600);
        QVERIFY(responses[0].toObject().value("id").isNull());
        QCOMPARE(responses[1].toObject().value("id").toInt(), 2);
    }

    void invalidRequestEnvelopes_data() {
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QJsonValue>("responseId");
        const auto nullId = QJsonValue(QJsonValue::Null);
        QTest::newRow("missing-version")
            << QByteArray(R"({"id":41,"method":"tools/list"})") << QJsonValue(41);
        QTest::newRow("wrong-version")
            << QByteArray(R"({"jsonrpc":"1.0","id":"42","method":"tools/call","params":{"name":"list_sessions"}})")
            << QJsonValue("42");
        QTest::newRow("boolean-id") << QByteArray(R"({"jsonrpc":"2.0","id":true,"method":"ping"})") << nullId;
        QTest::newRow("object-id") << QByteArray(R"({"jsonrpc":"2.0","id":{},"method":"tools/list"})") << nullId;
        QTest::newRow("null-id") << QByteArray(R"({"jsonrpc":"2.0","id":null,"method":"ping"})") << nullId;
        QTest::newRow("fractional-id") << QByteArray(R"({"jsonrpc":"2.0","id":1.5,"method":"ping"})") << nullId;
        QTest::newRow("params-array")
            << QByteArray(R"({"jsonrpc":"2.0","id":5,"method":"tools/list","params":[]})") << QJsonValue(5);
        QTest::newRow("params-scalar")
            << QByteArray(R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":"bad"})") << nullId;
        QTest::newRow("method-not-string") << QByteArray(R"({"jsonrpc":"2.0","method":1})") << nullId;
    }

    void invalidRequestEnvelopes() {
        QFETCH(QByteArray, body);
        QFETCH(QJsonValue, responseId);
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const auto sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());
        QSignalSpy dispatch(&server, &mcp::McpServer::requestLog);

        const Reply reply = post(server, sessionId, body);
        QCOMPARE(reply.status, 200);
        const auto error = QJsonDocument::fromJson(reply.body).object();
        QCOMPARE(error.value("id"), responseId);
        QCOMPARE(error.value("error").toObject().value("code").toInt(), -32600);
        QCOMPARE(dispatch.size(), 0);

        const Reply batch = post(server, sessionId, "[" + body
            + R"(,{"jsonrpc":"2.0","method":"notifications/initialized"},{"jsonrpc":"2.0","id":43,"method":"ping"}])");
        QCOMPARE(batch.status, 200);
        const auto responses = QJsonDocument::fromJson(batch.body).array();
        QCOMPARE(responses.size(), 2);
        QCOMPARE(responses.at(0).toObject(), error);
        QCOMPARE(responses.at(1).toObject().value("id").toInt(), 43);
        QVERIFY(responses.at(1).toObject().contains("result"));
    }

    void malformedInitializeNeverCreatesProtocolSession() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const auto invalid = mcp_test::post(server,
            R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":null})");
        QVERIFY(invalid.contains("\"code\":-32600"));
        QVERIFY(!invalid.contains("Mcp-Session-Id:"));
        QVERIFY(!mcp_test::initialize(server).isEmpty());
    }

    // A batch of notifications only gets 202 with no body
    void notificationOnlyBatchIsAccepted() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());
        const Reply r = post(server, sessionId, R"([{"jsonrpc":"2.0","method":"notifications/initialized"}])");
        QCOMPARE(r.status, 202);
        QVERIFY(r.body.isEmpty());
    }

    void emptyBatchIsInvalidRequest() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());
        const Reply r = post(server, sessionId, "[]");
        QCOMPARE(errorOf(r.body).value("code").toInt(), -32600);
        QVERIFY(!errorOf(r.body).value("message").toString().contains("no error occurred"));
    }

    // Valid JSON that is not a request is an invalid request, not a
    // parse error
    void scalarBodyIsInvalidRequest_data() {
        QTest::addColumn<QByteArray>("body");
        QTest::newRow("number") << QByteArray("1");
        QTest::newRow("string") << QByteArray("\"x\"");
        QTest::newRow("null") << QByteArray("null");
    }
    void scalarBodyIsInvalidRequest() {
        QFETCH(QByteArray, body);
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());
        QCOMPARE(errorOf(post(server, sessionId, body).body).value("code").toInt(), -32600);
    }

    // More than kMaxBatchSize members is refused as a whole; the limit
    // itself is accepted
    void oversizedBatchIsRefused() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());
        auto batch = [](int n) {
            QByteArray b = "[";
            for (int i = 0; i < n; ++i)
                b += (i ? ",1" : "1");
            return b + "]";
        };
        const Reply over = post(server, sessionId, batch(mcp::McpServer::kMaxBatchSize + 1));
        QCOMPARE(errorOf(over.body).value("code").toInt(), -32600);
        QVERIFY(QJsonDocument::fromJson(over.body).isObject());
        const Reply at = post(server, sessionId, batch(mcp::McpServer::kMaxBatchSize));
        QCOMPARE(QJsonDocument::fromJson(at.body).array().size(), mcp::McpServer::kMaxBatchSize);
    }

    void initializeCannotBeBatched() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());
        const Reply r = post(server, sessionId, "[{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
                                     "\"params\":{}},{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"ping\"}]");
        const QJsonArray responses = QJsonDocument::fromJson(r.body).array();
        QCOMPARE(responses.size(), 2);
        QCOMPARE(responses[0].toObject().value("error").toObject().value("code").toInt(), -32600);
        QCOMPARE(responses[0].toObject().value("id").toInt(), 1);
        QVERIFY(responses[1].toObject().contains("result"));
        // As a notification it is dropped without an error entry
        const Reply n = post(server, sessionId, "[{\"jsonrpc\":\"2.0\",\"method\":\"initialize\"},"
                                     "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"ping\"}]");
        const QJsonArray only = QJsonDocument::fromJson(n.body).array();
        QCOMPARE(only.size(), 1);
        QCOMPARE(only[0].toObject().value("id").toInt(), 3);
    }

    // Stopping the server while a batch runs stops the batch: no further
    // member is handled, as for a pipelined request (#254)
    void stopDuringBatchRunsNoFurtherMember() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());
        int handled = 0;
        connect(&server, &mcp::McpServer::requestLog, this, [&](const QString &entry) {
            if (!entry.contains(QStringLiteral("] -> ")))
                return;
            if (++handled == 1)
                server.stop();
        });
        post(server, sessionId, "[{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"},"
                     "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"ping\"},"
                     "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"ping\"}]");
        QCOMPARE(handled, 1);
    }

    // Invalid JSON is still a parse error, with the parser's reason
    void invalidJsonIsParseError() {
        mcp::McpServer server;
        QVERIFY(server.start(0));
        const QByteArray sessionId = mcp_test::initialize(server);
        QVERIFY(!sessionId.isEmpty());
        const Reply r = post(server, sessionId, R"({"jsonrpc":)");
        QCOMPARE(errorOf(r.body).value("code").toInt(), -32700);
        QVERIFY(!errorOf(r.body).value("message").toString().contains("no error occurred"));
    }
};

QTEST_MAIN(TestMcpJsonRpcBatch)
#include "test_mcp_jsonrpc_batch.moc"
