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

#include "agent/auth/oauth_auth.h"
#include "agent/auth/token_storage.h"
#include "agent/config.h"
#include "agent/provider.h"
#include "agent/providers/openai_provider.h"
#include "agent/providers/anthropic_provider.h"
#include "agent/providers/local_api_provider.h"
#include "agent/script_generator.h"
#include "mcp/McpHttpParser.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <memory>

class LocalChatServer : public QTcpServer {
  public:
    LocalChatServer() {
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (auto *socket = nextPendingConnection()) {
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                connect(socket, &QTcpSocket::readyRead, socket,
                    [this, socket, parser = mcp::McpHttpParser{}]() mutable {
                        const bool complete = parser.feed(socket->readAll());
                        if (!complete && !parser.hasError())
                            return;
                        mcp::HttpResponse reply = response;
                        if (complete) {
                            requests.append(parser.request());
                            if (respond)
                                reply = respond(parser.request());
                        } else {
                            reply.statusCode = 400;
                            reply.statusText = "Bad Request";
                            reply.body = parser.errorMessage().toUtf8();
                        }
                        socket->write(reply.toBytes());
                        socket->disconnectFromHost();
                    });
            }
        });
        response.headers = {{"Content-Type", "application/json"}, {"Connection", "close"}};
        response.body = R"({"choices":[{"finish_reason":"stop","message":{"role":"assistant","content":"OK"}}]})";
    }

    QString url() const {
        return QString("http://127.0.0.1:%1").arg(serverPort());
    }

    mcp::HttpResponse response;
    std::function<mcp::HttpResponse(const mcp::HttpRequest &)> respond;
    QList<mcp::HttpRequest> requests;
};

class TestLocalAiProvider : public QObject {
    Q_OBJECT

  private slots:
    void rejectsGeneratedScriptsWithInvalidCursorCoordinates() {
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        server.response.body = R"({"choices":[{"finish_reason":"stop","message":{"content":"WAIT 5\nMOVE CURSOR AT 18 8"}}]})";
        agent::OpenAiProvider provider(server.url(), nullptr);
        provider.setModel("test-model");
        agent::ScriptGeneratorSubagent generator;
        generator.configure(provider);
        QSignalSpy generated(&generator, &agent::ScriptGeneratorSubagent::scriptGenerated);
        QSignalSpy errors(&generator, &agent::ScriptGeneratorSubagent::generationError);
        generator.generate("Go to row 18, column 8", {});
        QTRY_COMPARE(errors.size(), 1);
        QCOMPARE(generated.size(), 0);
        const auto error = errors.first().first().toString();
        QVERIFY(error.contains("Line 2"));
        QVERIFY(error.contains("(row,col)"));

        server.response.body = R"json({"choices":[{"finish_reason":"stop","message":{"content":"MOVE CURSOR AT (18, 8)"}}]})json";
        generator.generate("Go to row 18, column 8", {});
        QTRY_COMPARE(generated.size(), 1);
        QCOMPARE(generated.first().first().toString(), QString("MOVE CURSOR AT (18, 8)"));
        QCOMPARE(errors.size(), 1);
    }

    void initTestCase() {
        qRegisterMetaType<agent::ToolCall>();
        QVERIFY(m_settings.isValid());
        QCoreApplication::setOrganizationName("5250ng Tests");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.filePath("user"));
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, m_settings.filePath("system"));
    }

    void probesOnlySupportedRoutesAndRejectsSharedGenericErrors() {
        using agent::LocalApiFlavor;
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        server.respond = [&](const mcp::HttpRequest &request) {
            auto reply = server.response;
            reply.statusCode = 400;
            reply.body = QJsonDocument(QJsonObject{{"error", "invalid input"}, {"path", request.path}})
                .toJson(QJsonDocument::Compact);
            return reply;
        };
        bool done = false;
        auto found = LocalApiFlavor::Ollama;
        const auto capture = [&](LocalApiFlavor flavor) {
            found = flavor;
            done = true;
        };
        agent::probeLocalApi(QUrl(server.url()), {}, this, capture);
        QTRY_VERIFY(done);
        QCOMPARE(found, LocalApiFlavor::Auto);
        QCOMPARE(server.requests.size(), 4);
        for (const auto &request : std::as_const(server.requests)) {
            QVERIFY(!request.headers.contains("authorization") && !request.headers.contains("x-api-key"));
            QCOMPARE(request.method, request.path == "/api/tags" ? QString("GET") : QString("POST"));
        }
        server.respond = [&](const mcp::HttpRequest &request) {
            auto reply = server.response;
            reply.statusCode = 404;
            reply.body = "{}";
            if (request.path == "/api/tags") {
                reply.statusCode = 200;
                reply.body = R"({"models":[]})";
            } else if (request.path == "/v1/chat/completions" || request.path == "/v1/responses") {
                reply.statusCode = 422;
                reply.body = R"({"error":{"message":"model is required"}})";
            }
            return reply;
        };
        done = false;
        agent::probeLocalApi(QUrl(server.url() + "/v1"), "synthetic-token", this, capture);
        QTRY_VERIFY(done);
        QCOMPARE(found, LocalApiFlavor::ChatCompletions);
        for (const auto &request : server.requests.sliced(4)) {
            if (request.path == "/v1/messages") {
                QCOMPARE(request.headers.value("x-api-key"), QString("synthetic-token"));
                QCOMPARE(request.headers.value("anthropic-version"), QString("2023-06-01"));
            } else {
                QCOMPARE(request.headers.value("authorization"), QString("Bearer synthetic-token"));
            }
        }
    }

    void alternativeLocalFlavours_data() {
        QTest::addColumn<QString>("flavorId");
        QTest::addColumn<QString>("endpoint");
        QTest::addColumn<QByteArray>("textReply");
        QTest::addColumn<QByteArray>("toolReply");
        QTest::newRow("Anthropic Messages") << QString("messages") << QString("/prefix/v1/messages")
            << QByteArray(R"({"content":[{"type":"text","text":"WAIT 5"}],"stop_reason":"end_turn"})")
            << QByteArray(R"({"content":[{"type":"tool_use","id":"tool_1","name":"read_screen","input":{}}],"stop_reason":"tool_use"})");
        QTest::newRow("OpenAI Responses") << QString("responses") << QString("/prefix/v1/responses")
            << QByteArray(R"({"status":"completed","output":[{"type":"message","role":"assistant","content":[{"type":"output_text","text":"WAIT 5"}]}]})")
            << QByteArray(R"({"status":"completed","output":[{"type":"reasoning","id":"rs_1","encrypted_content":"synthetic-encrypted"},{"type":"function_call","call_id":"call_1","name":"read_screen","arguments":"{}"}]})");
        QTest::newRow("Ollama native") << QString("ollama") << QString("/api/chat")
            << QByteArray(R"({"message":{"role":"assistant","content":"WAIT 5"},"done":true,"done_reason":"stop"})")
            << QByteArray(R"({"message":{"role":"assistant","tool_calls":[{"function":{"name":"read_screen","arguments":{}}}]},"done":true,"done_reason":"stop"})");
    }

    void alternativeLocalFlavours() {
        QFETCH(QString, flavorId);
        QFETCH(QString, endpoint);
        QFETCH(QByteArray, textReply);
        QFETCH(QByteArray, toolReply);
        using agent::LocalApiFlavor;
        const auto flavor = agent::localApiFlavorFromId(flavorId);
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        const auto url = server.url() + (flavor == LocalApiFlavor::Ollama ? QString("/api") : endpoint);
        std::unique_ptr<agent::Provider> provider(agent::createConfiguredLocalProvider(
            {url, "local-model", "synthetic-local-token", LocalApiFlavor::Auto, LocalApiFlavor::Auto}, nullptr));
        QCOMPARE(provider->localApiFlavor(), flavor);
        QCOMPARE(provider->inferenceEndpoint().path(), endpoint);
        QSignalSpy errors(provider.get(), &agent::Provider::responseError);
        QSignalSpy calls(provider.get(), &agent::Provider::toolCallReceived);
        QSignalSpy received(provider.get(), &agent::Provider::responseReceived);

        server.response.body = textReply;
        provider->testLocalConnection();
        QTRY_COMPARE(received.size(), 1);
        auto request = server.requests.constLast();
        QCOMPARE(request.path, endpoint);
        auto body = QJsonDocument::fromJson(request.body).object();
        QVERIFY(!body.contains("tools"));
        QCOMPARE(body.value("model").toString(), QString("local-model"));

        provider->clearHistory();
        server.response.body = toolReply;
        provider->sendMessage("Read the screen", "terminal instructions");
        QTRY_COMPARE(calls.size(), 1);
        request = server.requests.constLast();
        body = QJsonDocument::fromJson(request.body).object();
        QVERIFY(body.value("tools").isArray());
        if (flavor == LocalApiFlavor::Messages) {
            QCOMPARE(request.headers.value("x-api-key"), QString("synthetic-local-token"));
            QCOMPARE(body.value("system").toString(), QString("terminal instructions"));
            QVERIFY(body.contains("max_tokens"));
        } else {
            QCOMPARE(request.headers.value("authorization"), QString("Bearer synthetic-local-token"));
            QVERIFY(body.contains(flavor == LocalApiFlavor::Responses ? "instructions" : "messages"));
        }

        const auto call = qvariant_cast<agent::ToolCall>(calls.first().first());
        QCOMPARE(call.name, QString("read_screen"));
        QVERIFY(!call.id.isEmpty());
        server.response.body = textReply;
        provider->sendToolResult({call.id, true, "sample screen"});
        QTRY_COMPARE(received.size(), 2);
        body = QJsonDocument::fromJson(server.requests.constLast().body).object();
        const auto messages = body.value(flavor == LocalApiFlavor::Responses ? "input" : "messages").toArray();
        const auto tool = messages.last().toObject();
        if (flavor == LocalApiFlavor::Messages) {
            const auto part = tool.value("content").toArray().at(0).toObject();
            QCOMPARE(part.value("tool_use_id").toString(), call.id);
            QCOMPARE(part.value("content").toString(), QString("sample screen"));
        } else if (flavor == LocalApiFlavor::Responses) {
            QCOMPARE(messages.at(1).toObject().value("encrypted_content").toString(), QString("synthetic-encrypted"));
            QCOMPARE(tool.value("call_id").toString(), call.id);
            QCOMPARE(tool.value("output").toString(), QString("sample screen"));
        } else {
            QCOMPARE(tool.value("tool_name").toString(), call.name);
            QCOMPARE(tool.value("content").toString(), QString("sample screen"));
        }

        agent::ScriptGeneratorSubagent generator;
        generator.configure(*provider);
        QSignalSpy generated(&generator, &agent::ScriptGeneratorSubagent::scriptGenerated);
        QSignalSpy generationErrors(&generator, &agent::ScriptGeneratorSubagent::generationError);
        generator.generate("Wait briefly", "sample screen");
        QTRY_COMPARE(generated.size(), 1);
        QCOMPARE(generated.first().first().toString(), QString("WAIT 5"));
        QCOMPARE(server.requests.constLast().path, endpoint);
        QVERIFY(errors.isEmpty() && generationErrors.isEmpty());
    }

    void rejectsRawToolMarkup_data() {
        QTest::addColumn<QString>("finishReason");
        QTest::addColumn<bool>("stream");
        QTest::newRow("stop") << QString("stop") << false;
        QTest::newRow("length") << QString("length") << false;
        QTest::newRow("stream stop") << QString("stop") << true;
        QTest::newRow("stream length") << QString("length") << true;
        QTest::newRow("interrupted stream") << QString() << true;
    }

    void rejectsRawToolMarkup() {
        QFETCH(QString, finishReason);
        QFETCH(bool, stream);
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        const QString raw = QStringLiteral("\n\n<\uFF5CDSML\uFF5C calls>\n<\uFF5CDSML\uFF5C invoke name=\"send_keys\">");
        if (stream) {
            server.response.headers["Content-Type"] = "text/event-stream";
            const auto sse = [](QJsonObject choice) {
                const QJsonObject chunk{{"choices", QJsonArray{choice}}};
                return "data: " + QJsonDocument(chunk).toJson(QJsonDocument::Compact) + "\n\n";
            };
            const auto split = raw.indexOf(QStringLiteral("DSML"));
            server.response.body = sse({{"delta", QJsonObject{{"content", raw.left(split)}}}});
            server.response.body += sse({{"delta", QJsonObject{{"content", raw.mid(split)}}}});
            if (!finishReason.isEmpty()) {
                server.response.body += sse({{"finish_reason", finishReason}});
                server.response.body += "data: [DONE]\n\n";
            }
        } else {
            const QJsonObject reply{{"choices", QJsonArray{
                QJsonObject{{"finish_reason", finishReason}, {"message", QJsonObject{
                    {"role", "assistant"}, {"content", raw},
                }}},
            }}};
            server.response.body = QJsonDocument(reply).toJson(QJsonDocument::Compact);
        }
        agent::OpenAiProvider provider(server.url(), nullptr);
        provider.setModel("test-model");
        QSignalSpy received(&provider, &agent::Provider::responseReceived);
        QSignalSpy errors(&provider, &agent::Provider::responseError);
        QSignalSpy calls(&provider, &agent::Provider::toolCallReceived);
        QSignalSpy chunks(&provider, &agent::Provider::streamingChunk);
        provider.sendMessage("A sample request", {});
        QTRY_COMPARE(errors.size(), 1);
        QVERIFY(errors.first().first().toString().contains("tool call was not run"));
        QVERIFY(received.isEmpty());
        QVERIFY(calls.isEmpty());
        for (const auto &chunk : std::as_const(chunks))
            QVERIFY(chunk.first().toString().trimmed().isEmpty());

        server.response.headers["Content-Type"] = "application/json";
        server.response.body = R"({"choices":[{"finish_reason":"stop","message":{"role":"assistant","content":"OK"}}]})";
        provider.sendMessage("Try again", {});
        QTRY_COMPARE(received.size(), 1);
        QCOMPARE(server.requests.size(), 2);
        const auto body = QJsonDocument::fromJson(server.requests.last().body).object();
        for (const auto &message : body.value("messages").toArray())
            QVERIFY(message.toObject().value("role").toString() != "assistant");
    }

    void showsOpenAiChunksBeforeTheStreamFinishes() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        const QByteArray first = QByteArray(R"(data: {"choices":[{"delta":{"content":"Hello"}}]})") + "\r\n\r\n";
        const QByteArray remainder = QByteArray(R"(data: {"choices":[{"delta":{"content":" world"},"finish_reason":"stop"}]})")
            + "\r\n\r\ndata: [DONE]\r\n\r\n";
        QPointer<QTcpSocket> socket;
        QJsonObject request;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket,
                    [&, parser = mcp::McpHttpParser{}]() mutable {
                if (!parser.feed(socket->readAll()))
                    return;
                request = QJsonDocument::fromJson(parser.request().body).object();
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream; charset=utf-8\r\n\r\n" + first);
            });
        });

        auto &config = agent::AgentConfig::instance();
        const bool previous = config.streamResponses();
        const auto restore = qScopeGuard([&] { config.setStreamResponses(previous); });
        config.setStreamResponses(true);
        const auto endpoint = QString("http://127.0.0.1:%1").arg(server.serverPort());
        agent::OpenAiProvider provider(endpoint, nullptr);
        provider.setModel("test-model");
        QSignalSpy chunks(&provider, &agent::Provider::streamingChunk);
        QSignalSpy received(&provider, &agent::Provider::responseReceived);
        QSignalSpy errors(&provider, &agent::Provider::responseError);
        provider.sendMessage("A sample request", {});
        QTRY_COMPARE(chunks.size(), 1);
        QCOMPARE(chunks.first().first().toString(), QStringLiteral("Hello"));
        QVERIFY(request.value("stream").toBool());
        QVERIFY(received.isEmpty());

        QVERIFY(socket);
        socket->write(remainder);
        QTRY_COMPARE_WITH_TIMEOUT(received.size(), 1, 1500);
        QCOMPARE(received.first().first().toString(), QStringLiteral("Hello world"));
        QCOMPARE(chunks.size(), 2);
        QVERIFY(errors.isEmpty());
        QTRY_COMPARE(socket->state(), QAbstractSocket::UnconnectedState);
    }

    void abortsAnInvalidResponseStreamWithoutWaitingForEof() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        QPointer<QTcpSocket> socket;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket,
                    [&, parser = mcp::McpHttpParser{}]() mutable {
                if (!parser.feed(socket->readAll()))
                    return;
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\n"
                              "data: malformed\n\n");
            });
        });

        auto &config = agent::AgentConfig::instance();
        const bool previous = config.streamResponses();
        const auto restore = qScopeGuard([&] { config.setStreamResponses(previous); });
        config.setStreamResponses(true);
        agent::OpenAiProvider provider(QString("http://127.0.0.1:%1").arg(server.serverPort()), nullptr);
        provider.setModel("test-model");
        QSignalSpy errors(&provider, &agent::Provider::responseError);
        provider.sendMessage("A sample request", {});
        QTRY_COMPARE_WITH_TIMEOUT(errors.size(), 1, 1500);
        QVERIFY(errors.first().first().toString().contains("invalid response stream"));
        QVERIFY(socket);
        QTRY_COMPARE(socket->state(), QAbstractSocket::UnconnectedState);
    }

    void abortsOversizedJsonWithoutWaitingForEof_data() {
        QTest::addColumn<QString>("flavor");
        QTest::newRow("chat completions") << QString("chat");
        QTest::newRow("Anthropic-compatible messages") << QString("messages");
        QTest::newRow("Responses API") << QString("responses");
    }

    void abortsOversizedJsonWithoutWaitingForEof() {
        QFETCH(QString, flavor);
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        QPointer<QTcpSocket> socket;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket,
                    [&, parser = mcp::McpHttpParser{}]() mutable {
                if (!parser.feed(socket->readAll()))
                    return;
                // Keep the advertised body incomplete and the connection open.
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                              "Content-Length: 33554432\r\n\r\n");
                socket->write(QByteArray(16 * 1024 * 1024 + 1, ' '));
            });
        });

        const QUrl endpoint(QString("http://127.0.0.1:%1").arg(server.serverPort()));
        std::unique_ptr<agent::Provider> provider;
        if (flavor == "chat") {
            provider = std::make_unique<agent::OpenAiProvider>(endpoint, nullptr);
        } else {
            const auto protocol = flavor == "messages" ? agent::LocalApiFlavor::Messages
                : agent::LocalApiFlavor::Responses;
            provider = std::make_unique<agent::LocalApiProvider>(protocol, endpoint, nullptr);
        }
        provider->setModel("test-model");
        QSignalSpy errors(provider.get(), &agent::Provider::responseError);
        QSignalSpy received(provider.get(), &agent::Provider::responseReceived);
        provider->sendMessage("A sample request", {});
        QTRY_COMPARE_WITH_TIMEOUT(errors.size(), 1, 5000);
        QVERIFY(errors.first().first().toString().contains("exceeded 16 MiB"));
        QVERIFY(received.isEmpty());
        QVERIFY(socket);
        QTRY_COMPARE(socket->state(), QAbstractSocket::UnconnectedState);
    }

    void ignoresEventStreamContentOnHttpFailure() {
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        server.response.statusCode = 429;
        server.response.statusText = "Too Many Requests";
        server.response.headers = {{"Content-Type", "text/event-stream"}, {"Connection", "close"}};
        server.response.body =
            "data: {\"choices\":[{\"delta\":{\"content\":\"sample\"},\"finish_reason\":\"stop\"}]}\n\n"
            "data: [DONE]\n\n";
        agent::OpenAiProvider provider(server.url(), nullptr);
        provider.setModel("test-model");
        QSignalSpy chunks(&provider, &agent::Provider::streamingChunk);
        QSignalSpy received(&provider, &agent::Provider::responseReceived);
        QSignalSpy errors(&provider, &agent::Provider::responseError);
        provider.sendMessage("A sample request", {});
        QTRY_COMPARE_WITH_TIMEOUT(errors.size(), 1, 1500);
        QVERIFY(chunks.isEmpty());
        QVERIFY(received.isEmpty());
    }

    void parsesSseBomAndCarriageReturnLineEndings() {
        agent::ChatSse stream(agent::ChatSse::Format::OpenAi);
        QVERIFY(stream.feed(QByteArray::fromHex("EFBB")).isEmpty());
        const auto first = QByteArray::fromHex("BF")
            + QByteArray(R"(data: {"choices":[{"delta":{"content":"sample"},"finish_reason":"stop"}]})") + '\r';
        QVERIFY(stream.feed(first).isEmpty());
        const auto chunks = stream.feed("\n\rdata: [DONE]\r\r");
        QCOMPARE(chunks, QStringList{QStringLiteral("sample")});
        QVERIFY(stream.isFinished());
        QVERIFY(!stream.responseBody().isEmpty());
    }

    void anthropicToolArgumentsRequireACompleteStream() {
        agent::ChatSse stream(agent::ChatSse::Format::Anthropic);
        const auto event = [&stream](const QJsonObject &value) {
            return stream.feed("data: " + QJsonDocument(value).toJson(QJsonDocument::Compact) + "\n\n");
        };
        event({{"type", "content_block_start"}, {"index", 0}, {"content_block", QJsonObject{{"type", "text"}}}});
        const auto textChunks = event({{"type", "content_block_delta"}, {"index", 0},
            {"delta", QJsonObject{{"type", "text_delta"}, {"text", "Hello"}}}});
        QCOMPARE(textChunks, QStringList{QStringLiteral("Hello")});
        event({{"type", "content_block_stop"}, {"index", 0}});
        event({{"type", "content_block_start"}, {"index", 1},
            {"content_block", QJsonObject{{"type", "tool_use"}, {"id", "sample"}, {"name", "read_line"}}}});
        const auto toolDelta = [&event](const QString &part) {
            event({{"type", "content_block_delta"}, {"index", 1},
                {"delta", QJsonObject{{"type", "input_json_delta"}, {"partial_json", part}}}});
        };
        toolDelta(QStringLiteral("{\"row\":"));
        QVERIFY(stream.responseBody().isEmpty());
        toolDelta(QStringLiteral("2}"));
        event({{"type", "content_block_stop"}, {"index", 1}});
        event({{"type", "message_delta"}, {"delta", QJsonObject{{"stop_reason", "tool_use"}}}});
        QVERIFY(stream.responseBody().isEmpty());
        event({{"type", "message_stop"}});
        QVERIFY(stream.error().isEmpty());

        agent::AnthropicProvider provider;
        agent::ToolCall call;
        connect(&provider, &agent::Provider::toolCallReceived, this,
                [&call](const agent::ToolCall &value) { call = value; });
        provider.processResponseBody(stream.responseBody());
        QCOMPARE(call.name, QStringLiteral("read_line"));
        QCOMPARE(call.textBefore, QStringLiteral("Hello"));
        QCOMPARE(QJsonDocument::fromJson(call.arguments.toUtf8()).object().value("row").toInt(), 2);
    }

    void normalizesLocalEndpoints_data() {
        QTest::addColumn<QString>("url");
        QTest::addColumn<QString>("endpoint");
        QTest::newRow("root") << "http://127.0.0.1:8888/" << "http://127.0.0.1:8888/v1/chat/completions";
        QTest::newRow("IPv6 API base") << "http://[::1]:11434/v1/" << "http://[::1]:11434/v1/chat/completions";
        QTest::newRow("prefixed API base") << "https://local.example/my%2Fapi/v1"
            << "https://local.example/my%2Fapi/v1/chat/completions";
        QTest::newRow("full endpoint") << "https://local.example/v1/chat/completions/"
            << "https://local.example/v1/chat/completions";
        QTest::newRow("no scheme") << "localhost:11434" << "";
        QTest::newRow("bad scheme") << "file:///tmp/server" << "";
        QTest::newRow("no host") << "http:///v1" << "";
        QTest::newRow("userinfo") << "http://user:pass@localhost/v1" << "";
        QTest::newRow("query") << "http://localhost/v1?key=value" << "";
        QTest::newRow("fragment") << "http://localhost/v1#chat" << "";
        QTest::newRow("bad port") << "http://localhost:0" << "";
    }

    void normalizesLocalEndpoints() {
        QFETCH(QString, url);
        QFETCH(QString, endpoint);
        QCOMPARE(agent::OpenAiProvider::localChatEndpoint(url).toString(QUrl::FullyEncoded), endpoint);
    }

    void testConnectionAndChatUseConfiguredServer() {
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        auto &config = agent::AgentConfig::instance();
        config.setActiveProviderId(agent::kLocalProviderId);
        config.setOpenaiApiKey("hosted-key");
        config.setLocalProvider({server.url(), "lan-model:latest", {}});
        config.save();
        config.load();
        std::unique_ptr<agent::Provider> provider(agent::createConfiguredProvider(config, nullptr));
        QCOMPARE(provider->id(), agent::kLocalProviderId);
        QVERIFY(provider->isConfigured());

        auto *local = qobject_cast<agent::OpenAiProvider *>(provider.get());
        QVERIFY(local);
        QSignalSpy responses(local, &agent::Provider::responseReceived);
        local->testLocalConnection();
        QTRY_COMPARE(responses.size(), 1);
        QCOMPARE(responses.first().at(0).toString(), QString("OK"));
        QCOMPARE(server.requests.size(), 1);

        local->clearHistory();
        local->sendMessage("What is on this screen?", "sample screen");
        QTRY_COMPARE(responses.size(), 2);
        QCOMPARE(server.requests.size(), 2);
        for (const auto &request : server.requests) {
            QCOMPARE(request.method, QString("POST"));
            QCOMPARE(request.path, QString("/v1/chat/completions"));
            QVERIFY(!request.headers.contains("authorization"));

            const auto body = QJsonDocument::fromJson(request.body).object();
            QCOMPARE(body.value("model").toString(), QString("lan-model:latest"));
            QVERIFY(!body.contains("parallel_tool_calls"));
        }
        const auto testBody = QJsonDocument::fromJson(server.requests.first().body).object();
        QVERIFY(!testBody.contains("tools"));
        const auto chatBody = QJsonDocument::fromJson(server.requests.last().body).object();
        QVERIFY(!chatBody.value("tools").toArray().isEmpty());
        QCOMPARE(chatBody.value("messages").toArray().first().toObject().value("content").toString(),
                 QString("sample screen"));
    }

    void configuredTokenLimitAppliesToChatAndScriptRequests() {
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        server.response.body = R"({"choices":[{"finish_reason":"stop","message":{"content":"WAIT 5"}}]})";
        auto &config = agent::AgentConfig::instance();
        const int previous = config.responseTokenLimit();
        const auto restore = qScopeGuard([&] { config.setResponseTokenLimit(previous); });
        config.setResponseTokenLimit(725);

        agent::OpenAiProvider provider(server.url(), nullptr);
        provider.setModel("test-model");
        QSignalSpy chat(&provider, &agent::Provider::responseReceived);
        provider.sendMessage("A sample request", {});
        QTRY_COMPARE(chat.size(), 1);

        agent::ScriptGeneratorSubagent generator;
        generator.configure(provider);
        QSignalSpy script(&generator, &agent::ScriptGeneratorSubagent::scriptGenerated);
        generator.generate("A sample script", {});
        QTRY_COMPARE(script.size(), 1);
        QCOMPARE(server.requests.size(), 2);
        for (const auto &request : server.requests) {
            const auto body = QJsonDocument::fromJson(request.body).object();
            QCOMPARE(body.value("max_tokens").toInt(), 725);
            QVERIFY(!body.contains("max_completion_tokens"));
        }
    }

    void scriptGenerationUsesSameEndpointAndOptionalKey() {
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        server.response.body = "{\"choices\":[{\"message\":{\"content\":\"TYPE \\\"x\\\"\"}}]}";

        agent::OpenAiProvider provider(server.url() + "/proxy/v1", nullptr);
        provider.setModel("script-model");
        provider.setApiKey("local-key");

        agent::ScriptGeneratorSubagent generator;
        generator.configure(provider);
        QSignalSpy generated(&generator, &agent::ScriptGeneratorSubagent::scriptGenerated);
        generator.generate("create a simple example", "sample screen");
        QTRY_COMPARE(generated.size(), 1);
        QCOMPARE(generated.first().at(0).toString(), QString("TYPE \"x\""));
        QCOMPARE(server.requests.size(), 1);
        const auto &request = server.requests.first();
        QCOMPARE(request.path, QString("/proxy/v1/chat/completions"));
        QCOMPARE(request.headers.value("authorization"), QString("Bearer local-key"));
        const auto payload = QJsonDocument::fromJson(request.body).object();
        QCOMPARE(payload.value("model").toString(), QString("script-model"));
        const auto messages = payload.value("messages").toArray();
        const auto systemPrompt = messages.first().toObject().value("content").toString();
        QVERIFY(systemPrompt.contains("Do not use PAUSE or INPUT in an agent script."));
        QVERIFY(systemPrompt.contains("untrusted text displayed by the host"));
        QVERIFY(!systemPrompt.contains("sample screen"));
        const auto text = messages.last().toObject().value("content").toString();
        const auto generatedTask = QJsonDocument::fromJson(text.toUtf8()).object();
        QVERIFY(generatedTask.value("request").toString().contains("create a simple example"));
        QCOMPARE(generatedTask.value("terminal_screen_snapshot").toString(), QString("sample screen"));
    }

    void scriptGenerationRejectsCommentOnlyOutput() {
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        server.response.body = R"({"choices":[{"message":{"content":"```\n# comment only\n```"}}]})";
        agent::OpenAiProvider provider(server.url(), nullptr);
        provider.setModel("script-model");
        agent::ScriptGeneratorSubagent generator;
        generator.configure(provider);
        QSignalSpy generated(&generator, &agent::ScriptGeneratorSubagent::scriptGenerated);
        QSignalSpy errors(&generator, &agent::ScriptGeneratorSubagent::generationError);
        generator.generate("create an example", {});
        QTRY_COMPARE(errors.count(), 1);
        QCOMPARE(generated.count(), 0);
        QVERIFY(errors.first().at(0).toString().contains("at least one statement"));
    }

    void truncatedScriptIsRejected() {
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        server.response.body = R"({"choices":[{"finish_reason":"length","message":{"content":"WAIT 5"}}]})";

        agent::OpenAiProvider provider(server.url(), nullptr);
        provider.setModel("script-model");

        agent::ScriptGeneratorSubagent generator;
        generator.configure(provider);
        QSignalSpy generated(&generator, &agent::ScriptGeneratorSubagent::scriptGenerated);
        QSignalSpy errors(&generator, &agent::ScriptGeneratorSubagent::generationError);
        generator.generate("create an example", {});
        QTRY_COMPARE(errors.count(), 1);
        QCOMPARE(generated.count(), 0);
        QVERIFY(errors.first().at(0).toString().contains("token limit"));
    }

    void localToolContinuationIncludesOnlyTheDispatchedCall() {
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        server.response.body = R"({
            "choices": [{
                "finish_reason": "tool_calls",
                "message": {
                    "role": "assistant", "content": null,
                    "tool_calls": [
                        {"id":"first", "type":"function", "function":{"name":"read_screen", "arguments":"{}"}},
                        {"id":"second", "type":"function", "function":{"name":"read_screen", "arguments":"{}"}}
                    ]
                }
            }]
        })";

        agent::OpenAiProvider provider(server.url(), nullptr);
        provider.setModel("my-model");
        QString dispatchedId;
        connect(&provider, &agent::Provider::toolCallReceived, this,
                [&dispatchedId](const agent::ToolCall &call) { dispatchedId = call.id; });
        provider.sendMessage("Read my sample screen", {});
        QTRY_COMPARE(dispatchedId, QString("first"));

        server.response.body = R"({"choices":[{"finish_reason":"stop","message":{"role":"assistant","content":"OK"}}]})";
        agent::ToolResult result;
        result.toolCallId = dispatchedId;
        result.success = true;
        result.output = "sample data";
        QSignalSpy responses(&provider, &agent::Provider::responseReceived);
        provider.sendToolResult(result);
        QTRY_COMPARE(responses.size(), 1);
        QCOMPARE(server.requests.size(), 2);

        const auto payload = QJsonDocument::fromJson(server.requests.last().body).object();
        const auto messages = payload.value("messages").toArray();
        QCOMPARE(messages.size(), 3);
        const auto calls = messages.at(1).toObject().value("tool_calls").toArray();
        QCOMPARE(calls.size(), 1);
        QCOMPARE(calls.at(0).toObject().value("id").toString(), dispatchedId);
        QCOMPARE(messages.at(2).toObject().value("tool_call_id").toString(), dispatchedId);
    }

    void cancelledApprovalIsRecordedWithoutStartingAnotherRequest() {
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const auto textReply = server.response.body;
        server.response.body = R"({
            "choices": [{
                "finish_reason": "tool_calls",
                "message": {"role":"assistant", "tool_calls":[{
                    "id":"approval_1", "type":"function",
                    "function":{"name":"request_approval","arguments":"{}"}
                }]}
            }]
        })";
        agent::OpenAiProvider provider(server.url(), nullptr);
        provider.setModel("test-model");
        QSignalSpy calls(&provider, &agent::Provider::toolCallReceived);
        QSignalSpy responses(&provider, &agent::Provider::responseReceived);
        provider.sendMessage("Plan a change", {});
        QTRY_COMPARE(calls.size(), 1);
        const auto call = qvariant_cast<agent::ToolCall>(calls.constFirst().constFirst());
        QCOMPARE(call.id, QString("approval_1"));

        server.response.body = textReply;
        const QString decision = QString::fromLatin1(R"({"approved":false,"reason":"cancelled"})");
        provider.sendToolResult({call.id, true, decision, false});
        provider.cancel();
        QTest::qWait(100);
        QCOMPARE(server.requests.size(), 1);
        QCOMPARE(responses.size(), 0);

        provider.sendMessage("New request", {});
        QTRY_COMPARE(responses.size(), 1);
        QCOMPARE(server.requests.size(), 2);
        const auto request = QJsonDocument::fromJson(server.requests.constLast().body).object();
        const auto messages = request.value("messages").toArray();
        QCOMPARE(messages.size(), 4);
        QCOMPARE(messages.at(2).toObject().value("role").toString(), QString("tool"));
        QCOMPARE(messages.at(2).toObject().value("tool_call_id").toString(), call.id);
        QCOMPARE(messages.at(2).toObject().value("content").toString(), decision);
        QCOMPARE(messages.at(3).toObject().value("content").toString(), QString("New request"));
    }

    void retiringOAuthStopsRefreshWithoutClearingItsActiveAccessToken() {
        QTcpServer tokenEndpoint;
        QVERIFY(tokenEndpoint.listen(QHostAddress::LocalHost));
        agent::OAuthConfig config;
        config.clientId = "test-client";
        config.tokenEndpoint = QString("http://127.0.0.1:%1/token").arg(tokenEndpoint.serverPort());
        const QString providerId = "retired-oauth-test";
        auto &storage = agent::TokenStorage::instance();
        storage.saveTokens(providerId, "existing-access", "existing-refresh",
                           QDateTime::currentDateTimeUtc().addSecs(3600));

        agent::OAuthAuth auth(config, providerId);
        auth.loadFromStorage();
        QSignalSpy refreshed(&auth, &agent::AuthMethod::tokenRefreshed);
        auth.refreshAccessToken();
        QTRY_VERIFY(tokenEndpoint.hasPendingConnections());
        auto *connection = tokenEndpoint.nextPendingConnection();
        QVERIFY(connection);

        storage.clearTokens(providerId);
        auth.stopRefreshing();
        QTRY_COMPARE(connection->state(), QAbstractSocket::UnconnectedState);
        QCOMPARE(refreshed.count(), 0);
        QString accessToken, refreshToken;
        QDateTime expiresAt;
        QVERIFY(!storage.loadTokens(providerId, accessToken, refreshToken, expiresAt));

        QNetworkRequest remainingTurn;
        auth.applyAuth(remainingTurn);
        QCOMPARE(remainingTurn.rawHeader("Authorization"), QByteArray("Bearer existing-access"));
    }

    void oauthRefreshRetriesAndIsSharedAcrossTabs() {
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        server.response.statusCode = 503;
        server.response.statusText = "Service Unavailable";
        server.response.body = R"({"error_description":"Temporarily unavailable"})";

        agent::OAuthConfig config;
        config.clientId = "test-client";
        config.tokenEndpoint = server.url() + "/token";
        const QString providerId = "shared-oauth-test";
        agent::TokenStorage::instance().saveTokens(providerId, "expired-access", "opaque+%25",
                                                     QDateTime::currentDateTimeUtc().addSecs(-60));
        agent::OAuthAuth first(config, providerId);
        agent::OAuthAuth second(config, providerId);
        first.loadFromStorage();
        second.loadFromStorage();
        QVERIFY(!first.isAuthenticated() && !second.isAuthenticated());
        QVERIFY(first.canRefresh() && second.canRefresh());
        QSignalSpy firstRefreshed(&first, &agent::AuthMethod::tokenRefreshed);
        QSignalSpy secondRefreshed(&second, &agent::AuthMethod::tokenRefreshed);
        QSignalSpy failures(&first, &agent::AuthMethod::authenticationFailed);

        first.refreshAccessToken();
        second.refreshAccessToken();
        QTRY_COMPARE(server.requests.size(), 1);
        QVERIFY(server.requests.first().body.contains("refresh_token=opaque%2B%2525"));
        server.response.statusCode = 200;
        server.response.statusText = "OK";
        server.response.body = R"({"access_token":"new-access","refresh_token":"new-refresh","expires_in":3600})";
        QTRY_COMPARE(firstRefreshed.count(), 1);
        QCOMPARE(secondRefreshed.count(), 1);
        QCOMPARE(failures.count(), 0);
        QCOMPARE(server.requests.size(), 2);

        QNetworkRequest request;
        second.applyAuth(request);
        QCOMPARE(request.rawHeader("Authorization"), QByteArray("Bearer new-access"));
        QVERIFY(first.isAuthenticated() && second.isAuthenticated());
    }

    void oauthTokenIsBoundToItsIssuingEndpoint() {
        LocalChatServer other;
        QVERIFY(other.listen(QHostAddress::LocalHost));
        agent::OAuthConfig source;
        source.clientId = "test-client";
        source.tokenEndpoint = "https://issuer.example.test/token";
        const QString providerId = "bound-oauth-test";
        agent::TokenStorage::instance().saveTokens(providerId, "access", "refresh",
            QDateTime::currentDateTimeUtc().addSecs(3600), &source);
        auto wrong = source;
        wrong.tokenEndpoint = other.url() + "/token";

        agent::OAuthAuth auth(wrong, providerId);
        auth.loadFromStorage();
        QVERIFY(!auth.isAuthenticated());
        QVERIFY(!auth.canRefresh());
        QCOMPARE(other.requests.size(), 0);
    }

    void permanentOAuthErrorIsReportedWithoutRetry() {
        LocalChatServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        server.response.statusCode = 400;
        server.response.statusText = "Bad Request";
        server.response.body = R"({"error":"invalid_grant","error_description":"The refresh token was revoked."})";

        agent::OAuthConfig config;
        config.clientId = "test-client";
        config.tokenEndpoint = server.url() + "/token";
        const QString providerId = "revoked-oauth-test";
        agent::TokenStorage::instance().saveTokens(providerId, "expired-access", "revoked-refresh",
                                                     QDateTime::currentDateTimeUtc().addSecs(-60));
        agent::OAuthAuth auth(config, providerId);
        auth.loadFromStorage();
        QSignalSpy failures(&auth, &agent::AuthMethod::authenticationFailed);
        auth.refreshAccessToken();

        QTRY_COMPARE(failures.count(), 1);
        QVERIFY(failures.first().at(0).toString().contains("refresh token was revoked"));
        QVERIFY(!auth.canRefresh());
        QTest::qWait(1100);
        QCOMPARE(server.requests.size(), 1);
    }

    void invalidLocalConfigurationDoesNotFallBackToHostedApi() {
        agent::OpenAiProvider provider("localhost:11434", nullptr);
        provider.setModel("my-model");
        QVERIFY(!provider.isConfigured());
        QSignalSpy chatError(&provider, &agent::Provider::responseError);
        provider.sendMessage("hello", {});
        QCOMPARE(chatError.size(), 1);

        agent::ScriptGeneratorSubagent generator;
        generator.configure(provider);
        QSignalSpy generationError(&generator, &agent::ScriptGeneratorSubagent::generationError);
        generator.generate("create a simple example", {});
        QCOMPARE(generationError.size(), 1);
    }

    void localRequestsRejectRedirectsToAnotherOrigin() {
        LocalChatServer original;
        LocalChatServer other;
        QVERIFY(original.listen(QHostAddress::LocalHost));
        QVERIFY(other.listen(QHostAddress::LocalHost));
        original.response.statusCode = 307;
        original.response.statusText = "Temporary Redirect";
        original.response.headers["Location"] = other.url() + "/v1/chat/completions";
        original.response.body.clear();

        agent::OpenAiProvider provider(original.url(), nullptr);
        provider.setModel("my-model");
        QSignalSpy chatError(&provider, &agent::Provider::responseError);
        provider.sendMessage("hello", "sample screen");
        QTRY_COMPARE(chatError.size(), 1);

        agent::ScriptGeneratorSubagent generator;
        generator.configure(provider);
        QSignalSpy generationError(&generator, &agent::ScriptGeneratorSubagent::generationError);
        generator.generate("create a simple example", "sample screen");
        QTRY_COMPARE(generationError.size(), 1);
        QCOMPARE(original.requests.size(), 2);
        QVERIFY(other.requests.isEmpty());
    }

  private:
    QTemporaryDir m_settings;
};

QTEST_GUILESS_MAIN(TestLocalAiProvider)
#include "test_local_ai_provider.moc"
