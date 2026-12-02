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
#include "agent/script_generator.h"
#include "mcp/McpHttpParser.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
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
    QList<mcp::HttpRequest> requests;
};

class TestLocalAiProvider : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() {
        QVERIFY(m_settings.isValid());
        QCoreApplication::setOrganizationName("5250ng Tests");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settings.filePath("user"));
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, m_settings.filePath("system"));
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
