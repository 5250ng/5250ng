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

#include "logger/logger.h"
#include "network/tn5250_qt/client/client.h"
#include "network/tn5250_qt/client/ibmrseed.h"
#include "session/worker.h"
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest/QtTest>

using tn5250::client::TN5250Client;

// Regression tests for issue #272 (items 1 and 2), against a local telnet
// server: the client re-acknowledged options already in effect, and
// answered an unsolicited NEW-ENVIRON IS as if the server had asked.
class TestTelnetOptionState : public QObject {
    Q_OBJECT

    static constexpr char IAC = '\xFF', WILL = '\xFB', WONT = '\xFC', DO = '\xFD', DONT = '\xFE',
                          SB = '\xFA', SE = '\xF0';
    static constexpr char BINARY = '\x00', EOR = '\x19', NEW_ENVIRON = '\x27', START_TLS = '\x2E';

    QTcpServer m_server;
    QTcpSocket *m_peer = nullptr;
    std::unique_ptr<TN5250Client> m_client;

    // Everything the client sends within `ms`
    QByteArray readFor(int ms) {
        QByteArray got;
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) {
            QTest::qWait(20);
            got += m_peer->readAll();
        }
        return got;
    }

    // Waits up to 5 s for `n` bytes, so a slow runner cannot push a late
    // reply into the next check's window
    QByteArray readBytes(int n) {
        QByteArray got;
        QElapsedTimer t;
        t.start();
        while (got.size() < n && t.elapsed() < 5000) {
            QTest::qWait(20);
            got += m_peer->readAll();
        }
        return got;
    }

    // Waits up to 5 s for a reply containing `needle`
    QByteArray readUntil(const QByteArray &needle) {
        QByteArray got;
        QElapsedTimer t;
        t.start();
        while (!got.contains(needle) && t.elapsed() < 5000) {
            QTest::qWait(20);
            got += m_peer->readAll();
        }
        got += readFor(100);
        return got;
    }

    static QByteArray cmd(char c, char opt) { return QByteArray() + IAC + c + opt; }

    static QByteArray environValue(const QByteArray &frame, const char *name) {
        const auto key = QByteArray() + '\x03' + name + '\x01';
        const qsizetype start = frame.indexOf(key);
        if (start < 0)
            return {};
        QByteArray value;
        for (qsizetype i = start + key.size(); i < frame.size(); ++i) {
            const char ch = frame[i];
            if (ch == '\0' || ch == '\x03' || (ch == IAC && (i + 1 >= frame.size() || frame[i + 1] != IAC)))
                break;
            if (ch == '\x02' || ch == IAC) {
                if (++i >= frame.size())
                    break;
                value.append(frame[i]);
            } else {
                value.append(ch);
            }
        }
        return value;
    }

  private slots:
    void init() {
        QVERIFY(m_server.listen(QHostAddress::LocalHost, 0));
        m_client = std::make_unique<TN5250Client>();
        m_client->setDeviceName("QPADEV9999");
        m_client->connectToHost("127.0.0.1", m_server.serverPort());
        QTRY_VERIFY_WITH_TIMEOUT(m_server.hasPendingConnections(), 3000);
        m_peer = m_server.nextPendingConnection();
        // The client opens with its own requests
        QByteArray opening = readBytes(12);
        opening += readFor(200);
        QVERIFY2(opening.contains(cmd(DO, BINARY)) && opening.contains(cmd(WILL, BINARY)) &&
                     opening.contains(cmd(DO, EOR)) && opening.contains(cmd(WILL, EOR)),
                 opening.toHex().constData());
    }
    void cleanup() {
        m_client.reset();
        delete m_peer;
        m_peer = nullptr;
        m_server.close();
    }

    // The server's WILL/DO is acknowledged once, as the IBM i server
    // expects even after the client's own opening requests, and a repeat
    // once the option is on is not acknowledged again (RFC 854)
    void repeatsAreNotAcknowledged() {
        m_peer->write(cmd(WILL, BINARY) + cmd(DO, BINARY) + cmd(WILL, EOR) + cmd(DO, EOR));
        QCOMPARE(readBytes(12).toHex(),
                 (cmd(DO, BINARY) + cmd(WILL, BINARY) + cmd(DO, EOR) + cmd(WILL, EOR)).toHex());
        m_peer->write(cmd(WILL, BINARY) + cmd(DO, EOR) + cmd(WILL, EOR) + cmd(DO, BINARY));
        QCOMPARE(readFor(300).toHex(), QByteArray());
    }

    // A server-initiated request is still agreed to, once
    void serverRequestIsAgreedOnce() {
        m_peer->write(cmd(DO, NEW_ENVIRON));
        QCOMPARE(readBytes(3).toHex(), cmd(WILL, NEW_ENVIRON).toHex());
        m_peer->write(cmd(DO, NEW_ENVIRON));
        QCOMPARE(readFor(300).toHex(), QByteArray());
    }

    // A SEND is answered even before DO NEW-ENVIRON (as tn5250j does)
    void sendWithoutDoIsAnswered() {
        m_peer->write(QByteArray() + IAC + SB + NEW_ENVIRON + '\x01' + IAC + SE);
        const QByteArray reply = readUntil("QPADEV9999");
        QVERIFY2(reply.contains("DEVNAME") && reply.contains("QPADEV9999"), reply.toHex().constData());
    }

    // The server switching its side off is acknowledged once
    void serverWontIsAcknowledged() {
        m_peer->write(cmd(WILL, BINARY));
        QCOMPARE(readBytes(3).toHex(), cmd(DO, BINARY).toHex());
        m_peer->write(cmd(WONT, BINARY));
        QCOMPARE(readBytes(3).toHex(), cmd(DONT, BINARY).toHex());
        m_peer->write(cmd(WONT, BINARY));
        QCOMPARE(readFor(300).toHex(), QByteArray());
    }

    // An option switched off is acknowledged, and can be agreed again
    void disableIsAcknowledged() {
        m_peer->write(cmd(DO, NEW_ENVIRON));
        QCOMPARE(readBytes(3).toHex(), cmd(WILL, NEW_ENVIRON).toHex());
        m_peer->write(cmd(DONT, NEW_ENVIRON));
        QCOMPARE(readBytes(3).toHex(), cmd(WONT, NEW_ENVIRON).toHex());
        m_peer->write(cmd(DONT, NEW_ENVIRON));
        QCOMPARE(readFor(300).toHex(), QByteArray());
    }

    // An IS the server sends on its own is not answered, and does not use
    // up the device name before the real SEND
    void unsolicitedIsGetsNoReply() {
        m_peer->write(QByteArray() + IAC + SB + NEW_ENVIRON + '\x00' + IAC + SE);
        QCOMPARE(readFor(300).toHex(), QByteArray());
        m_peer->write(cmd(DO, NEW_ENVIRON));
        QCOMPARE(readBytes(3).toHex(), cmd(WILL, NEW_ENVIRON).toHex());
        m_peer->write(QByteArray() + IAC + SB + NEW_ENVIRON + '\x00' + IAC + SE);
        QCOMPARE(readFor(300).toHex(), QByteArray());
        m_peer->write(QByteArray() + IAC + SB + NEW_ENVIRON + '\x01' + IAC + SE);
        const QByteArray reply = readUntil("QPADEV9999");
        QVERIFY2(reply.contains("DEVNAME") && reply.contains("QPADEV9999"), reply.toHex().constData());
    }

    void startupResponseReportsConfirmedDeviceAndSystem() {
        QSignalSpy requested(m_client.get(), &TN5250Client::deviceNameRequested);
        QSignalSpy confirmed(m_client.get(), &TN5250Client::deviceConfirmed);
        QSignalSpy data(m_client.get(), &TN5250Client::dataReceived);
        const QByteArray end = QByteArray() + IAC + SE;
        m_peer->write(QByteArray() + IAC + SB + NEW_ENVIRON + '\x01' + end);
        const auto environment = readUntil(end);
        QVERIFY(environment.contains(QByteArray("IBMSENDCONFREC\x01YES")));
        QCOMPARE(requested.size(), 1);
        QCOMPARE(requested.first().first().toString(), QStringLiteral("QPADEV9999"));
        m_peer->write(QByteArray() + IAC + SB + NEW_ENVIRON + '\x01' + end);
        QVERIFY(readUntil(end).contains(QByteArray("IBMSENDCONFREC\x01YES")));
        QCOMPARE(requested.size(), 2);
        QCOMPARE(requested.last().first().toString(), QStringLiteral("QPADEV9999"));

        m_peer->write(QByteArray() + IAC + SB + NEW_ENVIRON + '\x01'
                      + '\x03' + "DEVNAME" + end);
        const auto retry = readUntil(end);
        QCOMPARE(environValue(retry, "DEVNAME"), QByteArray("QPADEV9991"));
        QVERIFY(!retry.contains("IBMSENDCONFREC"));
        QCOMPARE(requested.size(), 3);
        QCOMPARE(requested.last().first().toString(), QStringLiteral("QPADEV9991"));

        m_peer->write(QByteArray::fromHex("fffb19fffb00fffa1801fff0"));
        QTRY_COMPARE(m_client->state(), TN5250Client::ConnectionState::Connected);

        // A refused startup response must not be reported as a device.
        const QByteArray refused = QByteArray::fromHex(
            "004912a09000056006008200003d0000f8f9f0f2e3c1d9c7c5e34040"
            "d7c3d7d9c9d5e3c5d940") + QByteArray(35, '\0');
        const QByteArray accepted = QByteArray::fromHex(
            "004912a090000560060020c0003d0000c9f9f0f2e3c1d9c7c5e34040"
            "d8d7c1c4c5e5f0f0f0f1") + QByteArray(35, '\0');
        QCOMPARE(refused.size(), 73);
        QCOMPARE(accepted.size(), 73);
        const auto eor = QByteArray::fromHex("ffef");
        m_peer->write(refused + eor + accepted.left(20));
        QTest::qWait(50);
        QCOMPARE(confirmed.size(), 0);
        m_peer->write(accepted.mid(20) + eor);
        QTRY_COMPARE(confirmed.size(), 1);
        QCOMPARE(confirmed.first().at(0).toString(), QStringLiteral("QPADEV0001"));
        QCOMPARE(confirmed.first().at(1).toString(), QStringLiteral("TARGET"));
        QVERIFY(data.isEmpty());
    }

    void autoSignOnSendsUserAsWellKnownVariable() {
        m_client->setCredentials(QStringLiteral("testuser"), QStringLiteral("mockpass"));
        m_peer->write(cmd(DO, NEW_ENVIRON));
        QCOMPARE(readBytes(3), cmd(WILL, NEW_ENVIRON));
        const QByteArray serverSeed = QByteArray::fromHex("4142434445464748");
        const QByteArray request = QByteArray() + IAC + SB + NEW_ENVIRON + '\x01'
            + '\x03' + "IBMRSEED" + serverSeed + '\x03' + "IBMSUBSPW" + '\x00' + '\x03' + IAC + SE;
        m_peer->write(request);
        const QByteArray reply = readUntil(QByteArray() + IAC + SE);
        const QByteArray user = QByteArray() + '\x00' + "USER" + '\x01' + "TESTUSER";
        const qsizetype profile = reply.indexOf(user);
        const qsizetype substitute = reply.indexOf(QByteArray() + '\x03' + "IBMSUBSPW" + '\x01');
        QVERIFY(profile >= 0);
        QVERIFY(substitute > profile);
        QVERIFY(!reply.contains("mockpass"));
    }

    void autoSignOnChecksUserRequestAndLength() {
        m_client->setCredentials(QStringLiteral("testuser"), QStringLiteral("mockpass"));
        m_peer->write(cmd(DO, NEW_ENVIRON));
        QCOMPARE(readBytes(3), cmd(WILL, NEW_ENVIRON));
        const QByteArray header = QByteArray() + IAC + SB + NEW_ENVIRON + '\x01';
        const QByteArray end = QByteArray() + IAC + SE;
        const QByteArray user = QByteArray() + '\x00' + "USER" + '\x01';
        m_peer->write(header + '\x03' + "DEVNAME" + end);
        QByteArray reply = readUntil(end);
        QVERIFY(reply.contains("DEVNAME"));
        QVERIFY(!reply.contains(user));

        m_client->setCredentials(QStringLiteral("elevenchars"), QStringLiteral("mockpass"));
        m_peer->write(header + '\x00' + "USER" + end);
        reply = readUntil(end);
        QVERIFY(!reply.contains(user));
        QVERIFY(!reply.contains("IBMSUBSPW"));

        m_client->setCredentials(QStringLiteral("testuser"), {});
        m_peer->write(header + '\x00' + "USER" + end);
        reply = readUntil(end);
        QVERIFY(reply.contains(user + "TESTUSER"));
    }

    void autoSignOnSubstitutesAndStartupVariables_data() {
        QTest::addColumn<int>("method");
        QTest::addColumn<int>("length");
        QTest::newRow("QPWDLVL 2/3") << 2 << 20;
        QTest::newRow("QPWDLVL 4") << 4 << 64;
    }

    void autoSignOnSubstitutesAndStartupVariables() {
        using namespace tn5250::client;
        QFETCH(int, method);
        QFETCH(int, length);
        const auto substitute = static_cast<PasswordSubstitute>(method);
        const QString user = QStringLiteral("testuser");
        const QString password = QStringLiteral("SyntheticÅ8");
        m_client->setCredentials(user, password);
        m_client->setSignOnOptions({substitute, "synthlib", "SynthMenu", "synthpgm", "ukb"});

        const auto header = QByteArray() + IAC + SB + NEW_ENVIRON + '\x01';
        const auto end = QByteArray() + IAC + SE;
        const auto serverSeed = QByteArray::fromHex("00010203ff454647");
        m_peer->write(header + '\x03' + "IBMRSEED" + IBMRSeed::escapeNewEnviron(serverSeed) +
                      '\x03' + "IBMSUBSPW" + '\0' + '\x03' + end);
        const auto reply = readUntil(end);
        const auto clientSeed = environValue(reply, "IBMRSEED");
        const auto actual = environValue(reply, "IBMSUBSPW");
        QCOMPARE(clientSeed.size(), 8);
        QCOMPARE(actual.size(), length);
        QCOMPARE(actual, IBMRSeed::substitutePassword(substitute, user, password, serverSeed, clientSeed,
                                                      core::CodePage(core::CodePage::ID::CP037)));
        QCOMPARE(environValue(reply, "IBMCURLIB"), QByteArray("SYNTHLIB"));
        QCOMPARE(environValue(reply, "IBMIMENU"), QByteArray("SYNTHMENU"));
        QCOMPARE(environValue(reply, "IBMPROGRAM"), QByteArray("SYNTHPGM"));
        QCOMPARE(environValue(reply, "KBDTYPE"), QByteArray("UKB"));
        QVERIFY(!reply.contains(password.toUtf8()));
    }

    void autoSignOnRetriesOnlyTheDeviceName() {
        m_client->setDeviceName("ABCDEFGHI1");
        const auto header = QByteArray() + IAC + SB + NEW_ENVIRON + '\x01';
        const auto end = QByteArray() + IAC + SE;
        m_peer->write(header + end);
        QCOMPARE(environValue(readUntil(end), "DEVNAME"), QByteArray("ABCDEFGHI1"));

        const auto retry = header + '\x03' + "DEVNAME" + end;
        const auto replyHeader = QByteArray() + IAC + SB + NEW_ENVIRON + '\0';
        const auto deviceVariable = QByteArray() + '\x03' + "DEVNAME" + '\x01';
        m_peer->write(retry);
        QCOMPARE(readUntil(end), replyHeader + deviceVariable + "ABCDEFGHI2" + end);
        m_peer->write(retry);
        QCOMPARE(readUntil(end), replyHeader + deviceVariable + "ABCDEFGHI3" + end);
        m_peer->write(header + end);
        const auto full = readUntil(end);
        QCOMPARE(environValue(full, "DEVNAME"), QByteArray("ABCDEFGHI3"));
        QVERIFY(full.contains("KBDTYPE"));
    }

    void inboundDiagnosticsOmitPayload() {
        auto *log = logger::Logger::instance();
        const auto previousLevel = log->logLevel();
        const auto restoreLevel = qScopeGuard([&] { log->setLogLevel(previousLevel); });
        log->setLogLevel(logger::LogLevel::Debug);
        QSignalSpy packets(m_client.get(), &TN5250Client::dataReceived);

        const QByteArray handshakeSample("handshake-sample");
        m_peer->write(handshakeSample);
        QTRY_COMPARE(packets.size(), 1);
        QCOMPARE(packets.at(0).at(0).toByteArray(), handshakeSample);

        m_peer->write(cmd(WILL, EOR));
        QCOMPARE(readBytes(3), cmd(DO, EOR));
        const QByteArray recordSample("record-sample");
        QByteArray record = QByteArray::fromHex("000012a0000004000003") + recordSample;
        record[1] = static_cast<char>(record.size());
        m_peer->write(record + IAC + '\xEF'); // IAC End of Record
        QTRY_COMPARE(packets.size(), 2);
        QCOMPARE(packets.at(1).at(0).toByteArray(), record);

        const QByteArray environmentSample("environment-sample");
        m_peer->write(QByteArray() + IAC + SB + NEW_ENVIRON + '\x00' + environmentSample + IAC + SE);
        QTRY_VERIFY(log->recentLogs().join('\n').contains("NEW_ENVIRON IS from server"));

        const QString diagnostics = log->recentLogs().join('\n');
        QVERIFY(diagnostics.contains(QString("Received %1 bytes during handshake").arg(handshakeSample.size())));
        QVERIFY(diagnostics.contains(QString("Received %1 bytes of application data").arg(record.size())));
        QVERIFY(!diagnostics.contains(QString::fromLatin1(handshakeSample.toHex())));
        QVERIFY(!diagnostics.contains(QString::fromLatin1(recordSample.toHex())));
        QVERIFY(!diagnostics.contains(QString::fromLatin1(environmentSample.toHex())));
    }

    void workerDiagnosticsOmitDecodedOrderData() {
        auto *log = logger::Logger::instance();
        const auto previousLevel = log->logLevel();
        const auto restoreLevel = qScopeGuard([&] { log->setLogLevel(previousLevel); });
        log->setLogLevel(logger::LogLevel::Debug);

        tn5250::session::Worker worker;
        session::SessionConfig config;
        config.setHostname("127.0.0.1");
        config.setPort(m_server.serverPort());
        worker.setConfig(config);
        QSignalSpy packets(&worker, &tn5250::session::Worker::appData);
        worker.start();
        QTRY_VERIFY(m_server.hasPendingConnections());
        const std::unique_ptr<QTcpSocket> peer(m_server.nextPendingConnection());

        // A Put/Get record with one Write to Display and Repeat to Address.
        const QByteArray record = QByteArray::fromHex("001212a000000400000304110000020108") + 'M';
        peer->write(record);
        QTRY_COMPARE(packets.size(), 1);
        QCOMPARE(packets.first().first().toByteArray(), record);

        const QString diagnostics = log->recentLogs().join('\n');
        QVERIFY(!diagnostics.contains("repeatedCharacter : [M]"));
        QVERIFY(diagnostics.contains("[TN5250->Message]: bytes=18 opcode=Put/Get commands=1"));
    }

    // Issue #446: START_TLS (option 46) is refused both ways. The server's
    // WILL used to get no reply at all, leaving it waiting
    void startTlsIsRefused() {
        m_peer->write(cmd(WILL, START_TLS));
        QCOMPARE(readBytes(3).toHex(), cmd(DONT, START_TLS).toHex());
        m_peer->write(cmd(DO, START_TLS));
        QCOMPARE(readBytes(3).toHex(), cmd(WONT, START_TLS).toHex());
        // Still plain telnet: the next option is answered in clear
        m_peer->write(cmd(DO, NEW_ENVIRON));
        QCOMPARE(readBytes(3).toHex(), cmd(WILL, NEW_ENVIRON).toHex());
    }
};

QTEST_MAIN(TestTelnetOptionState)
#include "test_telnet_option_state.moc"
