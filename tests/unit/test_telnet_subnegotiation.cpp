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

#include "network/tn5250_qt/client/client.h"
#include "network/tn5250_qt/client/kerberos.h"
#include "network/tn5250_qt/telnet/commands.h"
#include "network/tn5250_qt/telnet/options.h"
#include <QSignalSpy>
#include <QTcpServer>
#include <QtTest/QtTest>

using namespace tn5250::client;
using telnet::TelnetCommand;
using telnet::TelnetOption;

// Friend-declared in TN5250Client so it can poke the private telnet parser
// and the subnegotiation buffer without exposing them in the public API.
class TestTelnetSubnegotiation : public QObject {
    Q_OBJECT

  private slots:
    void testEscapedIacInsideSubnegotiationStaysInSbBuffer();
    void testEscapedIacOutsideSubnegotiationFlowsAsAppData();
    void testInterleavedNopDoesNotReachAppData();
    void testIbmrseedSeedWithEscapedControlBytes();
    void testIbmrseedPlainSeedStillParsed();
    void testUnescapedIacBeforeDataByteIsData();
    void testUnescapedIacInsideRecordIsData();
    void testRecordsDeliveredAtEor();
    void testGdsLengthRepairedAtEor();
    void testNopBetweenRecordsIsCommand();
    void testKerberosTicketIsEscapedAndRedacted();
    void testKerberosRequiresVerifiedTls();

  private:
    static QByteArray makeFrame(std::initializer_list<uint8_t> bytes) {
        QByteArray b;
        for (uint8_t x : bytes) b.append(static_cast<char>(x));
        return b;
    }
};

void TestTelnetSubnegotiation::testKerberosTicketIsEscapedAndRedacted() {
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, server.serverPort());
    QTRY_VERIFY(server.hasPendingConnections());
    auto *peer = server.nextPendingConnection();
    QVERIFY(peer);
    QTRY_COMPARE(socket.state(), QAbstractSocket::ConnectedState);

    TN5250Client client;
    client.m_socket = &socket;
    SignOnOptions signOn;
    signOn.kerberos = true;
    client.setSignOnOptions(signOn);
    client.setCredentials("LOCALUSER", "unused");
    client.setDeviceName("KERBEROS");
    client.setState(TN5250Client::ConnectionState::Negotiating);
    client.armConnectTimeout();
    const QSignalSpy connected(&client, &TN5250Client::connected);
    client.processTelnetData(QByteArray::fromHex("fffd27fffd18fffa1801fff0"));
    QCOMPARE(connected.size(), 0);
    QVERIFY(client.m_connectTimeoutTimer->isActive());

    // Send a stand-in for the locally acquired ticket to check the wire at
    // this boundary independently of the workstation's Kerberos cache.
    client.m_serverSeed = QByteArray::fromHex("7d3e488f18080404");
    const QByteArray token = QByteArray("TOKEN") + QByteArray::fromHex("00010203ff");
    const QByteArray escaped = QByteArray("TOKEN") + QByteArray::fromHex("0200020102020203ffff");
    client.sendNewEnviron(true, false, token);
    client.checkHandshakeComplete();
    QCOMPARE(connected.size(), 1);
    QVERIFY(!client.m_connectTimeoutTimer->isActive());
    const auto marker = QByteArray::fromHex("03") + "IBMTICKET" + QByteArray::fromHex("01");
    const auto ticketField = marker + escaped + QByteArray::fromHex("fff0");
    QTRY_VERIFY(peer->peek(peer->bytesAvailable()).endsWith(ticketField));
    const QByteArray wire = peer->readAll();
    QVERIFY(!wire.contains("IBMSUBSPW"));
    QVERIFY(!wire.contains("LOCALUSER"));
    QVERIFY(!client.m_negotiationCapture.isEmpty());
    const auto &captured = client.m_negotiationCapture.last().data;
    QCOMPARE(captured.size(), wire.size() - wire.lastIndexOf(QByteArray::fromHex("fffa2700")));
    QVERIFY(captured.endsWith(marker + QByteArray(escaped.size(), 'X') + QByteArray::fromHex("fff0")));
    QVERIFY(!captured.contains("TOKEN"));
}

void TestTelnetSubnegotiation::testKerberosRequiresVerifiedTls() {
    if (!kerberosAvailable())
        QSKIP("This build has no Kerberos provider");
    SignOnOptions signOn;
    signOn.kerberos = true;

    TN5250Client plain;
    plain.setSignOnOptions(signOn);
    const QSignalSpy plainError(&plain, &TN5250Client::errorOccurred);
    plain.connectToHost("ibmi.example.test", 23, false);
    QCOMPARE(plainError.size(), 1);
    QVERIFY(plainError.first().first().toString().contains("certificate verification"));
    QVERIFY(!plain.m_socket);

    TN5250Client unverified;
    unverified.setSignOnOptions(signOn);
    unverified.setAllowInvalidCertificates(true);
    const QSignalSpy unverifiedError(&unverified, &TN5250Client::errorOccurred);
    unverified.connectToHost("ibmi.example.test", 992, true);
    QCOMPARE(unverifiedError.size(), 1);
    QVERIFY(!unverified.m_socket);
}

// Regression test for the IAC-IAC routing bug in
// TN5250Client::processTelnetData: escaped 0xFF bytes belong to the seed
// inside the subnegotiation and must leave the application stream intact.
void TestTelnetSubnegotiation::testEscapedIacInsideSubnegotiationStaysInSbBuffer() {
    TN5250Client client;
    client.m_handshakeComplete = true; // dataReceived() guarded on this flag

    QSignalSpy spy(&client, &TN5250Client::dataReceived);

    const uint8_t IAC = static_cast<uint8_t>(TelnetCommand::IAC);
    const uint8_t SB = static_cast<uint8_t>(TelnetCommand::SB);
    const uint8_t SE = static_cast<uint8_t>(TelnetCommand::SE);
    const uint8_t newEnviron = static_cast<uint8_t>(TelnetOption::NEW_ENVIRON);
    const QByteArray seed = QByteArray::fromHex("88FF99AACCDDFFEE");
    QByteArray encodedSeed = seed;
    encodedSeed.replace(QByteArray(1, char(IAC)), QByteArray(2, char(IAC)));

    client.processTelnetData(makeFrame({IAC, SB}));
    client.processTelnetData(makeFrame({newEnviron, 0x01, 0x03}) + "IBMRSEED" + encodedSeed.left(2));
    client.processTelnetData(encodedSeed.mid(2) + makeFrame({IAC}));
    client.processTelnetData(makeFrame({SE, 'A', 'B', 'C'}));

    QCOMPARE(client.m_serverSeed, seed);
    QByteArray received;
    for (const auto &args : spy) {
        received.append(args.at(0).toByteArray());
    }
    QCOMPARE(received, QByteArray("ABC"));
}

// Sanity check: outside an SB, IAC IAC is still application data 0xFF.
void TestTelnetSubnegotiation::testEscapedIacOutsideSubnegotiationFlowsAsAppData() {
    TN5250Client client;
    client.m_handshakeComplete = true;

    QSignalSpy spy(&client, &TN5250Client::dataReceived);

    const uint8_t IAC = static_cast<uint8_t>(TelnetCommand::IAC);
    QByteArray frame = makeFrame({'X', IAC, IAC, 'Y'});

    client.processTelnetData(frame);

    QByteArray received;
    for (const auto &args : spy) {
        received.append(args.at(0).toByteArray());
    }
    QCOMPARE(received, QByteArray::fromHex("58FF59")); // X 0xFF Y
}

void TestTelnetSubnegotiation::testInterleavedNopDoesNotReachAppData() {
    TN5250Client client;
    client.m_handshakeComplete = true;
    client.m_eorNegotiated = true;
    QSignalSpy spy(&client, &TN5250Client::dataReceived);

    client.processTelnetData(QByteArray::fromHex("000C12A0000004000003C1FF"));
    QCOMPARE(spy.size(), 0);
    client.processTelnetData(QByteArray::fromHex("F1C2FFEF000C12A0000004000003FFF1FFEF"));
    QCOMPARE(spy.size(), 2);
    QCOMPARE(spy.takeFirst().first().toByteArray(), QByteArray::fromHex("000C12A0000004000003C1C2"));
    QCOMPARE(spy.takeFirst().first().toByteArray(), QByteArray::fromHex("000C12A0000004000003FFF1"));
}

// Regression tests for issue #139: the NEW_ENVIRON SEND parser must
// un-escape RFC 1572 ESC (0x02) sequences when reading the IBMRSEED
// USERVAR name, otherwise seed bytes equal to VAR/VALUE/USERVAR markers
// truncate the seed and silently disable RFC 4777 password encryption.
void TestTelnetSubnegotiation::testIbmrseedSeedWithEscapedControlBytes() {
    TN5250Client client;

    // NEW_ENVIRON SEND payload: SEND USERVAR "IBMRSEED" <8-byte seed>
    // USERVAR "IBMSUBSPW". The seed contains 0x00, 0x01, 0x02 and 0x03,
    // each ESC-escaped per RFC 1572.
    QByteArray sb;
    sb.append(char(0x01)); // SEND
    sb.append(char(0x03)); // USERVAR
    sb.append("IBMRSEED");
    const uint8_t seed[8] = {0xAA, 0x00, 0x01, 0x02, 0x03, 0xBB, 0xCC, 0xDD};
    for (uint8_t b : seed) {
        if (b == 0x00 || b == 0x01 || b == 0x02 || b == 0x03) {
            sb.append(char(0x02)); // RFC 1572 ESC
        }
        sb.append(char(b));
    }
    sb.append(char(0x03)); // USERVAR
    sb.append("IBMSUBSPW");

    client.handleSubnegotiation(TelnetOption::NEW_ENVIRON, sb);

    QCOMPARE(client.m_serverSeed.size(), 8);
    QCOMPARE(client.m_serverSeed,
             QByteArray(reinterpret_cast<const char *>(seed), 8));
}

// A seed without escapable bytes must parse exactly as before.
void TestTelnetSubnegotiation::testIbmrseedPlainSeedStillParsed() {
    TN5250Client client;

    QByteArray sb;
    sb.append(char(0x01)); // SEND
    sb.append(char(0x03)); // USERVAR
    sb.append("IBMRSEED");
    const uint8_t seed[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    sb.append(reinterpret_cast<const char *>(seed), 8);
    sb.append(char(0x03)); // USERVAR
    sb.append("IBMSUBSPW");

    client.handleSubnegotiation(TelnetOption::NEW_ENVIRON, sb);

    QCOMPARE(client.m_serverSeed,
             QByteArray(reinterpret_cast<const char *>(seed), 8));
}

// Host Integration Server 2000 (KB Q327297) sends X'FF' from the host's
// GDS data without doubling it. IAC followed by a byte below EOR cannot be a
// telnet command, so both bytes must reach the application.
void TestTelnetSubnegotiation::testUnescapedIacBeforeDataByteIsData() {
    TN5250Client client;
    client.m_handshakeComplete = true;

    QSignalSpy spy(&client, &TN5250Client::dataReceived);
    client.processTelnetData(QByteArray::fromHex("58FF4059"));

    QByteArray received;
    for (const auto &args : spy) {
        received.append(args.at(0).toByteArray());
    }
    QCOMPARE(received, QByteArray::fromHex("58FF4059"));
}

// Inside an EOR-framed record an unescaped 0xFF followed by a byte in the
// telnet command range (here 0xF1, EBCDIC '1' and also NOP) is still data.
void TestTelnetSubnegotiation::testUnescapedIacInsideRecordIsData() {
    TN5250Client client;
    client.m_handshakeComplete = true;
    client.m_eorNegotiated = true;

    QSignalSpy spy(&client, &TN5250Client::dataReceived);
    // 12-byte GDS record: header + payload FF F1, sent unescaped, then EOR.
    client.processTelnetData(QByteArray::fromHex("000C12A0000004000003FFF1FFEF"));

    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toByteArray(), QByteArray::fromHex("000C12A0000004000003FFF1"));
}

// Records are handed over whole at IAC EOR, even across reads.
void TestTelnetSubnegotiation::testRecordsDeliveredAtEor() {
    TN5250Client client;
    client.m_handshakeComplete = true;
    client.m_eorNegotiated = true;

    QSignalSpy spy(&client, &TN5250Client::dataReceived);
    client.processTelnetData(QByteArray::fromHex("000B12A0"));
    QCOMPARE(spy.count(), 0);
    client.processTelnetData(QByteArray::fromHex("00000400000340FFEF000A12A000000400000AFFEF"));

    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.at(0).at(0).toByteArray(), QByteArray::fromHex("000B12A000000400000340"));
    QCOMPARE(spy.at(1).at(0).toByteArray(), QByteArray::fromHex("000A12A000000400000A"));
}

// A GDS length that disagrees with the EOR boundary must not stall the
// decoder: the length is rewritten to the record's actual size.
void TestTelnetSubnegotiation::testGdsLengthRepairedAtEor() {
    TN5250Client client;
    client.m_handshakeComplete = true;
    client.m_eorNegotiated = true;

    QSignalSpy spy(&client, &TN5250Client::dataReceived);
    // Header claims 14 bytes, only 12 arrive before EOR.
    client.processTelnetData(QByteArray::fromHex("000E12A00000040000034142FFEF"));

    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toByteArray(), QByteArray::fromHex("000C12A0000004000003" "4142"));

    // Well-formed back-to-back records in one EOR are left alone.
    const QByteArray chained = QByteArray::fromHex("000A12A000000400000A" "000A12A000000400000A");
    QCOMPARE(telnet::repairGdsRecordLength(chained), chained);
}

// Between records, telnet commands such as the NOP keep-alive still work.
void TestTelnetSubnegotiation::testNopBetweenRecordsIsCommand() {
    TN5250Client client;
    client.m_handshakeComplete = true;
    client.m_eorNegotiated = true;

    QSignalSpy spy(&client, &TN5250Client::dataReceived);
    client.processTelnetData(QByteArray::fromHex("FFF1000A12A000000400000AFFEF"));

    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toByteArray(), QByteArray::fromHex("000A12A000000400000A"));
}

QTEST_MAIN(TestTelnetSubnegotiation)
#include "test_telnet_subnegotiation.moc"
