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

#include "agent/auth/oauth_flow.h"
#include <QPointer>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrlQuery>
#include <QtTest/QtTest>

using agent::OAuthFlow;

// The local OAuth redirect listener must check the callback before telling
// the browser anything, ignore requests that are not the callback, and
// read a request that arrives in several TCP segments.
class TestOAuthCallback : public QObject {
    Q_OBJECT

  private slots:
    void init() {
        agent::OAuthConfig config;
        config.authorizationEndpoint = QStringLiteral("https://auth.example/authorize");
        config.clientId = QStringLiteral("client");
        // Token endpoint: a local server answering with a token
        QVERIFY(m_tokenServer.listen(QHostAddress::LocalHost, 0));
        m_tokenRequest.clear();
        m_holdTokenResponse = false;
        m_tokenRedirect.clear();
        m_tokenConnection.clear();
        connect(&m_tokenServer, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *s = m_tokenServer.nextPendingConnection()) {
                m_tokenConnection = s;
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
                connect(s, &QTcpSocket::readyRead, s, [this, s]() {
                    m_tokenRequest += s->readAll();
                    const auto boundary = m_tokenRequest.indexOf("\r\n\r\n");
                    if (boundary < 0)
                        return;
                    const auto header = m_tokenRequest.left(boundary).toLower();
                    const auto lengthStart = header.indexOf("content-length: ");
                    if (lengthStart < 0)
                        return;
                    const auto lengthEnd = header.indexOf("\r\n", lengthStart);
                    const auto length = header.mid(lengthStart + 16,
                        lengthEnd < 0 ? -1 : lengthEnd - lengthStart - 16).toInt();
                    if (m_tokenRequest.size() < boundary + 4 + length || m_holdTokenResponse)
                        return;
                    if (!m_tokenRedirect.isEmpty()) {
                        s->write("HTTP/1.1 307 Temporary Redirect\r\nContent-Length: 0\r\n"
                                 "Connection: close\r\nLocation: " + m_tokenRedirect + "\r\n\r\n");
                        s->disconnectFromHost();
                        return;
                    }
                    const QByteArray body =
                        "{\"access_token\":\"TOKEN\",\"refresh_token\":\"R\",\"expires_in\":60}";
                    s->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                             + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                    s->disconnectFromHost();
                });
            }
        });
        config.tokenEndpoint = QStringLiteral("http://127.0.0.1:%1/token").arg(m_tokenServer.serverPort());
        m_flow = new OAuthFlow(config);
        m_flow->setUrlOpener([this](const QUrl &url) {
            const QUrlQuery q(url);
            m_state = q.queryItemValue("state");
            m_port = QUrl(q.queryItemValue("redirect_uri", QUrl::FullyDecoded)).port();
            return true;
        });
        m_failed = new QSignalSpy(m_flow, &OAuthFlow::flowFailed);
        m_completed = new QSignalSpy(m_flow, &OAuthFlow::flowCompleted);
        m_flow->start();
        QVERIFY(m_port > 0);
        QVERIFY(!m_state.isEmpty());
    }

    void cleanup() {
        delete m_failed;
        delete m_completed;
        delete m_flow;
        m_tokenServer.close();
        m_tokenServer.disconnect(this);
    }

    void configuredAuthorizationQueryIsPreserved() {
        agent::OAuthConfig config;
        config.authorizationEndpoint = QStringLiteral(
            "https://auth.example/authorize?resource=https%3A%2F%2Fexample.test%2Fa%3Fb%3Dc"
            "&client_id=outdated&state=outdated&scope=from-endpoint");
        config.clientId = QStringLiteral("current-client");
        OAuthFlow flow(config);
        QUrl opened;
        flow.setUrlOpener([&opened](const QUrl &url) {
            opened = url;
            return true;
        });
        flow.start();

        const QUrlQuery query(opened);
        QCOMPARE(query.queryItemValue("resource", QUrl::FullyDecoded), QString("https://example.test/a?b=c"));
        QCOMPARE(query.allQueryItemValues("client_id"), QStringList{"current-client"});
        QCOMPARE(query.queryItemValue("scope"), QString("from-endpoint"));
        const auto states = query.allQueryItemValues("state");
        QCOMPARE(states.size(), 1);
        QVERIFY(!states.constFirst().isEmpty());
        QVERIFY(states.constFirst() != "outdated");
        QCOMPARE(query.queryItemValue("code_challenge_method"), QString("S256"));
    }

    void otherPathsAreIgnored() {
        QVERIFY(get({"GET /favicon.ico HTTP/1.1\r\n\r\n"}).startsWith("HTTP/1.1 404"));
        QCOMPARE(m_failed->size(), 0);
        // The real callback still works afterwards
        QVERIFY(get({callback("code=abc")}).contains("Authorization received"));
        QTRY_COMPARE_WITH_TIMEOUT(m_completed->size(), 1, 5000);
    }

    void wrongStateIsRefusedBeforeAnySuccessPage() {
        const QByteArray reply = get({"GET /callback?code=abc&state=forged HTTP/1.1\r\n\r\n"});
        QVERIFY(reply.startsWith("HTTP/1.1 400"));
        QVERIFY(!reply.contains("successful") && !reply.contains("received"));
        QCOMPARE(m_failed->size(), 0); // keeps waiting for the real callback
        QVERIFY(get({callback("code=abc")}).contains("Authorization received"));
        QTRY_COMPARE_WITH_TIMEOUT(m_completed->size(), 1, 5000);
        QCOMPARE(m_completed->first().at(0).toString(), QStringLiteral("TOKEN"));
    }

    void errorIsReportedToTheBrowser() {
        const QByteArray reply =
            get({callback("error=access_denied&error_description=User%20cancelled")});
        QVERIFY(reply.contains("Authentication failed"));
        QVERIFY(reply.contains("User cancelled"));
        QVERIFY(!reply.contains("successful"));
        QCOMPARE(m_failed->size(), 1);
    }

    void requestSplitAcrossReadsIsParsed() {
        const QByteArray line = callback("code=abc");
        const QByteArray reply = get({line.left(10), line.mid(10, 25), line.mid(35)});
        QCOMPARE(m_failed->size(), 0); // not parsed from the first segment alone
        QTRY_COMPARE_WITH_TIMEOUT(m_completed->size(), 1, 5000);
        QVERIFY2(reply.contains("Authorization received"), reply.constData());
    }

    void browserWaitHasAnOverallDeadline() {
        OAuthFlow other(agent::OAuthConfig{});
        int port = -1;
        other.setUrlOpener([&port](const QUrl &url) {
            port = QUrl(QUrlQuery(url).queryItemValue("redirect_uri", QUrl::FullyDecoded)).port();
            return true;
        });
        QSignalSpy failed(&other, &OAuthFlow::flowFailed);
        other.start(30);
        QVERIFY(port > 0);
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 2000);
        QVERIFY(failed.first().first().toString().contains("timed out"));
        QTcpServer replacement;
        QVERIFY2(replacement.listen(QHostAddress::LocalHost, port), qPrintable(replacement.errorString()));
        other.abort();
        QCOMPARE(failed.size(), 1);
    }

    void cancellingAbortsTheInFlightTokenExchange() {
        m_holdTokenResponse = true;
        QVERIFY(get({callback("code=abc")}).contains("Authorization received"));
        QTRY_VERIFY_WITH_TIMEOUT(m_tokenRequest.contains("code_verifier="), 2000);
        QVERIFY(m_tokenConnection);
        m_flow->abort();
        QCOMPARE(m_failed->size(), 1);
        QVERIFY(m_failed->first().first().toString().contains("cancelled"));
        QTRY_VERIFY_WITH_TIMEOUT(!m_tokenConnection ||
            m_tokenConnection->state() == QAbstractSocket::UnconnectedState, 2000);
        QCOMPARE(m_completed->size(), 0);
    }

    void tokenExchangeKeepsCredentialsOnTheConfiguredOrigin() {
        QTcpServer otherOrigin;
        QVERIFY(otherOrigin.listen(QHostAddress::LocalHost, 0));
        m_tokenRedirect = "http://127.0.0.1:" + QByteArray::number(otherOrigin.serverPort()) + "/token";
        QVERIFY(get({callback("code=a%2Bb%25c")}).contains("Authorization received"));
        QTRY_COMPARE_WITH_TIMEOUT(m_failed->size(), 1, 2000);
        QVERIFY(m_tokenRequest.contains("&code=a%2Bb%25c&"));
        QVERIFY(!otherOrigin.hasPendingConnections());
        QCOMPARE(m_completed->size(), 0);
    }

  private:
    QByteArray callback(const QByteArray &params) const {
        return "GET /callback?" + params + "&state="
               + QUrl::toPercentEncoding(m_state) + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    }

    // Sends the request in the given pieces and returns the full reply.
    QByteArray get(const QList<QByteArray> &pieces) {
        QTcpSocket socket;
        socket.connectToHost(QHostAddress::LocalHost, m_port);
        if (!socket.waitForConnected(5000))
            return QByteArray();
        for (const QByteArray &piece : pieces) {
            socket.write(piece);
            socket.flush();
            QTest::qWait(30);
        }
        QByteArray reply;
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 5000 && socket.state() == QAbstractSocket::ConnectedState) {
            QTest::qWait(10);
            reply += socket.readAll();
        }
        reply += socket.readAll();
        return reply;
    }

    QTcpServer m_tokenServer;
    OAuthFlow *m_flow = nullptr;
    QSignalSpy *m_failed = nullptr;
    QSignalSpy *m_completed = nullptr;
    QString m_state;
    int m_port = 0;
    QByteArray m_tokenRequest;
    QByteArray m_tokenRedirect;
    QPointer<QTcpSocket> m_tokenConnection;
    bool m_holdTokenResponse = false;
};

QTEST_MAIN(TestOAuthCallback)
#include "test_oauth_callback.moc"
