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

#include "core/pcap_replay.h"

#include <QtTest/QtTest>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <limits>

using core::pcap::PcapReplayLoader;
using core::pcap::ReplaySession;

namespace {

// ---------------------------------------------------------------------------
// Synthetic packet builders
// ---------------------------------------------------------------------------

void appendBE16(QByteArray &b, quint16 v) {
    b.append(char(v >> 8));
    b.append(char(v & 0xFF));
}

void appendBE32(QByteArray &b, quint32 v) {
    b.append(char(v >> 24));
    b.append(char((v >> 16) & 0xFF));
    b.append(char((v >> 8) & 0xFF));
    b.append(char(v & 0xFF));
}

void appendLE32(QByteArray &b, quint32 v) {
    b.append(char(v & 0xFF));
    b.append(char((v >> 8) & 0xFF));
    b.append(char((v >> 16) & 0xFF));
    b.append(char(v >> 24));
}

struct TcpParams {
    quint32 srcIp = 0;
    quint32 dstIp = 0;
    quint16 srcPort = 0;
    quint16 dstPort = 0;
    quint32 seq = 0;
    quint32 ack = 0;
    quint8 flags = 0x10; // ACK
    QByteArray payload;
    int etherPadding = 0; // trailer bytes after the IP datagram
    bool vlanTag = false;
    bool tsoZeroLength = false; // IPv4 total length 0, as TSO captures have
    bool ipv6 = false;          // IPv6 instead of IPv4 (addresses fe80::<ip>)
};

constexpr quint8 TCP_SYN = 0x02;
constexpr quint8 TCP_ACK = 0x10;

// Ethernet + IPv4 + TCP frame
QByteArray buildFrame(const TcpParams &p) {
    QByteArray tcp;
    appendBE16(tcp, p.srcPort);
    appendBE16(tcp, p.dstPort);
    appendBE32(tcp, p.seq);
    appendBE32(tcp, p.ack);
    tcp.append(char(5 << 4)); // data offset: 5 words, no options
    tcp.append(char(p.flags));
    appendBE16(tcp, 8192); // window
    appendBE16(tcp, 0);    // checksum (unchecked)
    appendBE16(tcp, 0);    // urgent pointer
    tcp.append(p.payload);

    if (p.ipv6) {
        auto address = [](quint32 v4) {
            QByteArray a(12, char(0));
            a[0] = char(0xFE);
            a[1] = char(0x80);
            appendBE32(a, v4);
            return a;
        };
        QByteArray ip6;
        appendBE32(ip6, 0x60000000); // version 6
        appendBE16(ip6, p.tsoZeroLength ? quint16(0) : quint16(tcp.size()));
        ip6.append(char(6));         // next header: TCP
        ip6.append(char(64));        // hop limit
        ip6.append(address(p.srcIp));
        ip6.append(address(p.dstIp));
        ip6.append(tcp);
        QByteArray frame;
        frame.append(QByteArray(6, char(0x02)));
        frame.append(QByteArray(6, char(0x04)));
        appendBE16(frame, 0x86DD);
        frame.append(ip6);
        return frame;
    }

    QByteArray ip;
    ip.append(char(0x45)); // v4, ihl=5
    ip.append(char(0x00)); // DSCP
    appendBE16(ip, p.tsoZeroLength ? quint16(0) : quint16(20 + tcp.size()));
    appendBE16(ip, 0x1234); // identification
    appendBE16(ip, 0x4000); // DF, no fragment offset
    ip.append(char(64));    // TTL
    ip.append(char(6));     // TCP
    appendBE16(ip, 0);      // checksum (unchecked)
    appendBE32(ip, p.srcIp);
    appendBE32(ip, p.dstIp);
    ip.append(tcp);

    QByteArray frame;
    frame.append(QByteArray(6, char(0x02))); // dst MAC
    frame.append(QByteArray(6, char(0x04))); // src MAC
    if (p.vlanTag) {
        appendBE16(frame, 0x8100);
        appendBE16(frame, 42); // VLAN id
    }
    appendBE16(frame, 0x0800);
    frame.append(ip);
    frame.append(QByteArray(p.etherPadding, char(0xEE)));
    return frame;
}

struct CapturePacket {
    qint64 tsUsec = 0;
    QByteArray frame;
    quint32 interfaceId = 0;
};

// Classic pcap container, little-endian, microsecond resolution, Ethernet
QByteArray buildClassicPcap(const QVector<CapturePacket> &packets,
                            bool nanosecond = false) {
    QByteArray out;
    appendLE32(out, nanosecond ? 0xA1B23C4D : 0xA1B2C3D4);
    out.append(char(2)); out.append(char(0)); // version major
    out.append(char(4)); out.append(char(0)); // version minor
    appendLE32(out, 0);     // thiszone
    appendLE32(out, 0);     // sigfigs
    appendLE32(out, 65535); // snaplen
    appendLE32(out, 1);     // LINKTYPE_ETHERNET
    for (const CapturePacket &p : packets) {
        appendLE32(out, quint32(p.tsUsec / 1000000));
        quint32 frac = quint32(p.tsUsec % 1000000);
        appendLE32(out, nanosecond ? frac * 1000 : frac);
        appendLE32(out, quint32(p.frame.size()));
        appendLE32(out, quint32(p.frame.size()));
        out.append(p.frame);
    }
    return out;
}

// Classic pcap container, big-endian byte order
QByteArray buildBigEndianPcap(const QVector<CapturePacket> &packets) {
    QByteArray out;
    appendBE32(out, 0xA1B2C3D4);
    out.append(char(0)); out.append(char(2));
    out.append(char(0)); out.append(char(4));
    appendBE32(out, 0);
    appendBE32(out, 0);
    appendBE32(out, 65535);
    appendBE32(out, 1);
    for (const CapturePacket &p : packets) {
        appendBE32(out, quint32(p.tsUsec / 1000000));
        appendBE32(out, quint32(p.tsUsec % 1000000));
        appendBE32(out, quint32(p.frame.size()));
        appendBE32(out, quint32(p.frame.size()));
        out.append(p.frame);
    }
    return out;
}

// pcapng container: SHB + one Ethernet IDB + one EPB per packet
// tsresol >= 0 adds an if_tsresol option; tsUsec then holds raw ticks
QByteArray buildPcapNg(const QVector<CapturePacket> &packets, int tsresol = -1,
                       const QVector<qint64> &offsets = {0}) {
    QByteArray out;

    QByteArray shb;
    appendLE32(shb, 0x1A2B3C4D); // byte-order magic
    shb.append(char(1)); shb.append(char(0)); // major
    shb.append(char(0)); shb.append(char(0)); // minor
    shb.append(QByteArray(8, char(0xFF)));    // section length: unspecified
    appendLE32(out, 0x0A0D0D0A);
    appendLE32(out, quint32(shb.size() + 12));
    out.append(shb);
    appendLE32(out, quint32(shb.size() + 12));

    for (const qint64 offset : offsets) {
        QByteArray idb;
        idb.append(char(1)); idb.append(char(0)); // LINKTYPE_ETHERNET
        idb.append(char(0)); idb.append(char(0)); // reserved
        appendLE32(idb, 65535);                   // snaplen
        if (tsresol >= 0) {
            idb.append(char(9)); idb.append(char(0)); // if_tsresol
            idb.append(char(1)); idb.append(char(0)); // length 1
            idb.append(char(tsresol));
            idb.append(QByteArray(3, char(0)));       // padding
        }
        if (offset != 0) {
            idb.append(QByteArray::fromHex("0e000800")); // if_tsoffset, length 8
            appendLE32(idb, quint32(quint64(offset) & 0xFFFFFFFF));
            appendLE32(idb, quint32(quint64(offset) >> 32));
        }
        if (tsresol >= 0 || offset != 0)
            appendLE32(idb, 0); // opt_endofopt
        appendLE32(out, 1);
        appendLE32(out, quint32(idb.size() + 12));
        out.append(idb);
        appendLE32(out, quint32(idb.size() + 12));
    }

    for (const CapturePacket &p : packets) {
        QByteArray epb;
        appendLE32(epb, p.interfaceId);
        quint64 ts = quint64(p.tsUsec);
        appendLE32(epb, quint32(ts >> 32));
        appendLE32(epb, quint32(ts & 0xFFFFFFFF));
        appendLE32(epb, quint32(p.frame.size()));
        appendLE32(epb, quint32(p.frame.size()));
        epb.append(p.frame);
        while (epb.size() % 4) epb.append(char(0));
        appendLE32(out, 6);
        appendLE32(out, quint32(epb.size() + 12));
        out.append(epb);
        appendLE32(out, quint32(epb.size() + 12));
    }
    return out;
}

// ---------------------------------------------------------------------------
// TN5250 stream fragments
// ---------------------------------------------------------------------------

const char IAC = char(0xFF);
const char DO = char(0xFD);
const char WILL = char(0xFB);
const char SB = char(0xFA);
const char SE = char(0xF0);
const char EOR_CMD = char(0xEF);
const char OPT_TERMINAL_TYPE = char(0x18);
const char OPT_EOR = char(0x19);

// A minimal GDS record: length prefix, type 0x12A0, header, payload
QByteArray gdsRecord(const QByteArray &payload, quint8 opcode = 0x03) {
    QByteArray rec;
    appendBE16(rec, quint16(10 + payload.size()));
    rec.append(char(0x12));
    rec.append(char(0xA0));
    appendBE16(rec, 0);     // reserved
    rec.append(char(0x04)); // variable header length
    rec.append(char(0x00)); // flags
    rec.append(char(0x00));
    rec.append(static_cast<char>(opcode));
    rec.append(payload);
    return rec;
}

QByteArray telnetNegotiation() {
    QByteArray b;
    b.append(IAC); b.append(DO); b.append(OPT_TERMINAL_TYPE);
    b.append(IAC); b.append(SB); b.append(OPT_TERMINAL_TYPE);
    b.append(char(0x01)); // SEND
    b.append(IAC); b.append(SE);
    b.append(IAC); b.append(DO); b.append(OPT_EOR);
    b.append(IAC); b.append(WILL); b.append(OPT_EOR);
    return b;
}

QByteArray withEor(const QByteArray &record) {
    QByteArray b = record;
    b.append(IAC);
    b.append(EOR_CMD);
    return b;
}

// IAC-escape record content the way a live host would
QByteArray iacEscaped(const QByteArray &data) {
    QByteArray b;
    for (char c : data) {
        b.append(c);
        if (c == IAC) b.append(IAC);
    }
    return b;
}

constexpr quint32 SERVER_IP = 0x0A000001; // 10.0.0.1
constexpr quint32 CLIENT_IP = 0x0A000002; // 10.0.0.2
constexpr quint16 SERVER_PORT = 23;
constexpr quint16 CLIENT_PORT = 51000;

// A full TN5250 conversation: handshake, negotiation, then the given
// host→client stream split into segments. Returns packets ready for a
// container builder.
struct ConversationBuilder {
    QVector<CapturePacket> packets;
    quint32 serverSeq = 1000;
    quint32 clientSeq = 5000;
    qint64 ts = 1700000000000000LL; // µs
    quint16 serverPort = SERVER_PORT;

    void handshake(const QByteArray &synAckPayload = {}) {
        TcpParams syn;
        syn.srcIp = CLIENT_IP; syn.dstIp = SERVER_IP;
        syn.srcPort = CLIENT_PORT; syn.dstPort = serverPort;
        syn.seq = clientSeq; syn.flags = TCP_SYN;
        syn.ipv6 = ipv6;
        packets.append({ts, buildFrame(syn)});
        ts += 1000;

        TcpParams synAck;
        synAck.srcIp = SERVER_IP; synAck.dstIp = CLIENT_IP;
        synAck.srcPort = serverPort; synAck.dstPort = CLIENT_PORT;
        synAck.seq = serverSeq; synAck.ack = clientSeq + 1;
        synAck.flags = TCP_SYN | TCP_ACK;
        synAck.payload = synAckPayload;
        synAck.ipv6 = ipv6;
        packets.append({ts, buildFrame(synAck)});
        ts += 1000;
        serverSeq += 1 + synAckPayload.size();
        clientSeq++;
    }

    bool tso = false;  // server segments carry an IP length of 0
    bool ipv6 = false; // every segment is IPv6

    void serverSends(const QByteArray &data, qint64 advanceUsec = 1000,
                     int etherPadding = 0) {
        TcpParams p;
        p.tsoZeroLength = tso;
        p.ipv6 = ipv6;
        p.srcIp = SERVER_IP; p.dstIp = CLIENT_IP;
        p.srcPort = serverPort; p.dstPort = CLIENT_PORT;
        p.seq = serverSeq; p.payload = data;
        p.etherPadding = etherPadding;
        packets.append({ts, buildFrame(p)});
        serverSeq += data.size();
        ts += advanceUsec;
    }

    void clientSends(const QByteArray &data) {
        TcpParams p;
        p.srcIp = CLIENT_IP; p.dstIp = SERVER_IP;
        p.srcPort = CLIENT_PORT; p.dstPort = serverPort;
        p.seq = clientSeq; p.payload = data;
        p.ipv6 = ipv6;
        packets.append({ts, buildFrame(p)});
        clientSeq += data.size();
        ts += 1000;
    }
};

} // namespace

// ---------------------------------------------------------------------------

class TestPcapReplay : public QObject {
    Q_OBJECT

  private slots:

    void testClassicPcapBasicSession() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        conv.clientSends(QByteArray(1, IAC) + QByteArray(1, WILL)
                         + QByteArray(1, OPT_TERMINAL_TYPE));
        QByteArray rec1 = gdsRecord(QByteArray("\x40\x11", 2) + QByteArray("SCREEN-ONE"));
        QByteArray rec2 = gdsRecord(QByteArray("\x40\x11", 2) + QByteArray("SCREEN-TWO"));
        conv.serverSends(withEor(rec1));
        conv.serverSends(withEor(rec2));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 2);
        QCOMPARE(session.records[0].data, rec1);
        QCOMPARE(session.records[1].data, rec2);
        QCOMPARE(session.serverEndpoint, QStringLiteral("10.0.0.1:23"));
        QCOMPARE(session.clientEndpoint, QStringLiteral("10.0.0.2:51000"));
        QVERIFY(session.records[1].timestampUsec > session.records[0].timestampUsec);
    }

    void classicPcapWithDeclaredEthernetFcs() {
        ConversationBuilder conv;
        conv.handshake();
        conv.tso = true; // A zero IP length relies on the link-layer frame size.
        conv.serverSends(telnetNegotiation());
        const auto first = gdsRecord(QByteArray::fromHex("044004110000C1"));
        const auto second = gdsRecord(QByteArray::fromHex("044004110000C2"));
        conv.serverSends(withEor(first));
        conv.serverSends(withEor(second));
        for (auto &packet : conv.packets)
            packet.frame += QByteArray::fromHex("DEADBEEF");
        auto data = buildClassicPcap(conv.packets);
        data.replace(20, 4, QByteArray::fromHex("01000024"));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(data, &session, &error), qPrintable(error));
        QCOMPARE(session.records.size(), 2);
        QCOMPARE(session.records[0].data, first);
        QCOMPARE(session.records[1].data, second);
    }

    void pcapNgAppliesSignedPerInterfaceTimestampOffsets() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        const auto first = gdsRecord(QByteArray::fromHex("044004110000C1"));
        const auto second = gdsRecord(QByteArray::fromHex("044004110000C2"));
        conv.serverSends(withEor(first), 0);
        conv.serverSends(withEor(second));
        conv.packets.last().interfaceId = 1;

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildPcapNg(conv.packets, -1, {-4, 6}), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 2);
        QCOMPARE(session.records[0].data, first);
        QCOMPARE(session.records[1].data, second);
        QCOMPARE(session.records[1].timestampUsec - session.records[0].timestampUsec, qint64(10000000));
    }

    void pcapNgCancelsLargeUnsignedTicksAgainstNegativeOffset() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        const auto record = gdsRecord(QByteArray::fromHex("044004110000C1"));
        conv.serverSends(withEor(record));
        const qint64 offset = std::numeric_limits<qint64>::min();
        // buildPcapNg serializes the 64 bits as an unsigned tick count.
        conv.packets.last().tsUsec = offset + 4;

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildPcapNg(conv.packets, 0, {offset}), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].timestampUsec, qint64(4000000));
    }

    void testPcapNgSession() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("NG-PAYLOAD"));
        conv.serverSends(withEor(rec));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildPcapNg(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    // Issue #475: TSO captures carry IPv4 total length 0; the data is in the
    // frame and must be kept
    void testTsoZeroIpLengthKept() {
        ConversationBuilder conv;
        conv.handshake();
        conv.tso = true;
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("TSO-PAYLOAD"));
        conv.serverSends(withEor(rec));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    // The same for IPv6: a payload length of 0 (TSO/LSO, jumbogram) means
    // the frame holds the datagram; a normal IPv6 capture still replays
    void testIpv6ZeroPayloadLengthKept_data() {
        QTest::addColumn<bool>("tso");
        QTest::newRow("normal") << false;
        QTest::newRow("length 0") << true;
    }

    void testIpv6ZeroPayloadLengthKept() {
        QFETCH(bool, tso);
        ConversationBuilder conv;
        conv.ipv6 = true;
        conv.handshake();
        conv.tso = tso;
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("IPV6-PAYLOAD"));
        conv.serverSends(withEor(rec));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    // Issue #475: at one tick per second (if_tsresol 0) a large 64-bit tick
    // count is beyond qint64 microseconds; it is clamped, not overflowed
    void testPcapNgTimestampOutOfRangeClamped() {
        ConversationBuilder conv;
        conv.ts = 0x7000000000000000LL; // ticks, read at 1 per second
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("CLAMPED"));
        conv.serverSends(withEor(rec));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildPcapNg(conv.packets, 0), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].timestampUsec, std::numeric_limits<qint64>::max());

        // A resolution that fits is converted as before: 10^-3 s ticks
        ConversationBuilder milli;
        milli.ts = 1700000000000LL;
        milli.handshake();
        milli.serverSends(telnetNegotiation());
        milli.serverSends(withEor(rec));
        QVERIFY(PcapReplayLoader::loadData(buildPcapNg(milli.packets, 3), &session, &error));
        QCOMPARE(session.records[0].timestampUsec, (1700000000000LL + 3000) * 1000);
    }

    // Issue #476: a lost packet used to end the replay at the gap. Now the
    // record spanning it is dropped, the gap is reported, and replay goes on
    // from the next record
    void testGapSkipsOnlyTheBrokenRecord() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        const QByteArray rec1 = gdsRecord(QByteArray("BEFORE-GAP"));
        const QByteArray rec2 = withEor(gdsRecord(QByteArray("SPANS-THE-LOST-PACKET")));
        const QByteArray rec3 = gdsRecord(QByteArray("AFTER-GAP"));
        conv.serverSends(withEor(rec1));
        conv.serverSends(rec2.left(8));
        conv.serverSeq += 10; // the next 10 bytes were never captured
        conv.serverSends(rec2.mid(18));
        conv.serverSends(withEor(rec3));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 2);
        QCOMPARE(session.records[0].data, rec1);
        QCOMPARE(session.records[1].data, rec3);
        QCOMPARE(session.gaps.size(), 1);
        QCOMPARE(session.gaps[0].missingBytes, qint64(10));
    }

    // A gap that cuts a telnet sequence: the IAC before it must not pair with
    // a byte from after it. Wire CC FF | FF DD FF | EF, with the middle three
    // bytes lost, left "CC" to be emitted as a record (IAC + the later EF
    // read as IAC EOR)
    void testGapInsideIacSequence() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        const QByteArray complete = gdsRecord(QByteArray("BEFORE-GAP"));
        conv.serverSends(withEor(complete));
        conv.serverSends(QByteArray::fromHex("ccff"));
        conv.serverSeq += 3; // FF DD FF never captured
        conv.serverSends(QByteArray::fromHex("ef"));
        conv.serverSends(QByteArray::fromHex("eeffef"));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, complete);
        QCOMPARE(session.gaps.size(), 1);
    }

    // Two gaps a few bytes apart: each is reported, and the record after
    // the second one's resync point still replays
    void testTwoCloseGaps() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        const QByteArray rec1 = gdsRecord(QByteArray("FIRST"));
        const QByteArray lost = withEor(gdsRecord(QByteArray("LOST-TWICE-OVER")));
        const QByteArray rec3 = gdsRecord(QByteArray("THIRD"));
        conv.serverSends(withEor(rec1));
        conv.serverSends(lost.left(6));
        conv.serverSeq += 2;
        conv.serverSends(lost.mid(8, 3));
        conv.serverSeq += 2;
        conv.serverSends(lost.mid(13));
        conv.serverSends(withEor(rec3));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 2);
        QCOMPARE(session.records[0].data, rec1);
        QCOMPARE(session.records[1].data, rec3);
        QCOMPARE(session.gaps.size(), 2);
    }

    // Without loss nothing is reported
    void testNoGapReportedForCompleteCapture() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        conv.serverSends(withEor(gdsRecord(QByteArray("COMPLETE"))));
        ReplaySession session;
        QString error;
        QVERIFY(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error));
        QVERIFY(session.gaps.isEmpty());
    }

    void testNanosecondPcap() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("NSEC"));
        conv.serverSends(withEor(rec));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets, true),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
        QCOMPARE(session.records[0].timestampUsec % 1000000,
                 conv.packets.last().tsUsec % 1000000);
    }

    void testBigEndianPcap() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("BIGEND"));
        conv.serverSends(withEor(rec));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildBigEndianPcap(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    void testIacIacUnescapedInRecord() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("\x01") + QByteArray(2, IAC)
                                   + QByteArray("\x02"));
        // The record contains 0xFF bytes: the host doubles them on the wire
        conv.serverSends(iacEscaped(rec) + QByteArray(1, IAC)
                         + QByteArray(1, EOR_CMD));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    void testUnescapedIacInRecordMatchesLiveClient_data() {
        QTest::addColumn<bool>("captureNegotiation");
        QTest::newRow("with negotiation") << true;
        QTest::newRow("mid-session") << false;
    }

    void testUnescapedIacInRecordMatchesLiveClient() {
        QFETCH(bool, captureNegotiation);
        ConversationBuilder conv;
        if (captureNegotiation) {
            conv.handshake();
            conv.serverSends(telnetNegotiation());
        }
        const QByteArray record = gdsRecord(QByteArray::fromHex("FF40FFF1FFFB40"));
        // HIS 2000 sends these data bytes as-is. The NOP outside the
        // record is still a command, and EOR spans two captured packets.
        conv.serverSends(QByteArray::fromHex("FFF1") + record + IAC);
        const qint64 completedAt = conv.ts;
        conv.serverSends(QByteArray(1, EOR_CMD));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, record);
        QCOMPARE(session.records[0].timestampUsec, completedAt);
    }

    void testInterleavedNopKeepsEscapedData() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        const auto record = gdsRecord(QByteArray::fromHex("C1FFF1C2"));
        const auto next = gdsRecord(QByteArray::fromHex("C3"));
        const auto escaped = iacEscaped(record);
        conv.serverSends(escaped.left(escaped.size() - 4) + QByteArray::fromHex("FF"));
        conv.serverSends(QByteArray::fromHex("F1") + escaped.right(4)
                         + QByteArray::fromHex("FFF1") + withEor(next));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error), qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, record + next);
    }

    void testGdsLengthRepairedOnlyAtEor() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        const QByteArray complete = gdsRecord(QByteArray("COMPLETE"));
        QByteArray wrongLength = complete;
        wrongLength[1] = static_cast<char>(complete.size() + 2);
        const QByteArray next = gdsRecord(QByteArray("NEXT"));
        conv.serverSends(withEor(wrongLength) + withEor(next) + wrongLength);

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 3);
        QCOMPARE(session.records[0].data, complete);
        QCOMPARE(session.records[1].data, next);
        QCOMPARE(session.records[2].data, wrongLength); // no EOR to establish the actual length
    }

    void testSessionWithoutEorStripsTelnetCommands_data() {
        QTest::addColumn<bool>("captureSyn");
        QTest::newRow("with SYN") << true;
        QTest::newRow("mid-session") << false;
    }

    void testSessionWithoutEorStripsTelnetCommands() {
        QFETCH(bool, captureSyn);
        ConversationBuilder conv;
        if (captureSyn)
            conv.handshake();
        const QByteArray first = gdsRecord(QByteArray::fromHex("40FFEF"));
        const QByteArray next = gdsRecord(QByteArray("NEXT"));
        conv.serverSends(iacEscaped(first) + QByteArray::fromHex("FFF1") + next); // IAC NOP

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, first + next);
    }

    void testSubnegotiationWithIacIacStripped() {
        ConversationBuilder conv;
        conv.handshake();
        // Subnegotiation payload contains an escaped 0xFF which must NOT
        // leak into the application stream
        QByteArray neg;
        neg.append(IAC); neg.append(SB); neg.append(OPT_TERMINAL_TYPE);
        neg.append(char(0x01));
        neg.append(IAC); neg.append(IAC); // literal 0xFF inside SB payload
        neg.append(char(0x02));
        neg.append(IAC); neg.append(SE);
        conv.serverSends(neg);
        QByteArray rec = gdsRecord(QByteArray("AFTER-SB"));
        conv.serverSends(withEor(rec));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    void testRecordSplitAcrossSegments() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("SPLIT-ACROSS-SEGMENTS"));
        QByteArray wire = withEor(rec);
        conv.serverSends(wire.left(7));
        conv.serverSends(wire.mid(7));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    void testPayloadOnSynAckKeepsFirstByte() {
        ConversationBuilder conv;
        conv.serverSeq = std::numeric_limits<quint32>::max(); // Payload starts at zero.
        const QByteArray record = gdsRecord(QByteArray("SYN-PAYLOAD"));
        const QByteArray wire = withEor(record);
        conv.handshake(wire.left(7));
        conv.serverSends(wire.mid(7));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records.first().data, record);
        QVERIFY(session.gaps.isEmpty());
    }

    void testRetransmissionDeduplicated() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("RETRANSMITTED"));
        QByteArray wire = withEor(rec);
        conv.serverSends(wire);
        // Full retransmission of the same segment (stale seq)
        TcpParams dup;
        dup.srcIp = SERVER_IP; dup.dstIp = CLIENT_IP;
        dup.srcPort = SERVER_PORT; dup.dstPort = CLIENT_PORT;
        dup.seq = conv.serverSeq - wire.size();
        dup.payload = wire;
        conv.packets.append({conv.ts, buildFrame(dup)});

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    void testOutOfOrderSegmentsReassembled() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("OUT-OF-ORDER-DATA"));
        QByteArray wire = withEor(rec);
        QByteArray part1 = wire.left(9);
        QByteArray part2 = wire.mid(9);
        quint32 seqBase = conv.serverSeq;
        // Append part2 first (higher seq), then part1
        TcpParams p2;
        p2.srcIp = SERVER_IP; p2.dstIp = CLIENT_IP;
        p2.srcPort = SERVER_PORT; p2.dstPort = CLIENT_PORT;
        p2.seq = seqBase + part1.size(); p2.payload = part2;
        conv.packets.append({conv.ts, buildFrame(p2)});
        TcpParams p1 = p2;
        p1.seq = seqBase; p1.payload = part1;
        conv.packets.append({conv.ts + 500, buildFrame(p1)});

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    void testEthernetTrailerPaddingTrimmed() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("PAD"));
        // Short frame padded by the NIC to the Ethernet minimum: the pad
        // bytes sit after the IP datagram and must not enter the stream
        conv.serverSends(withEor(rec), 1000, 18);

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    void testVlanTaggedFrames() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("VLAN"));
        QByteArray wire = withEor(rec);
        TcpParams p;
        p.srcIp = SERVER_IP; p.dstIp = CLIENT_IP;
        p.srcPort = SERVER_PORT; p.dstPort = CLIENT_PORT;
        p.seq = conv.serverSeq; p.payload = wire; p.vlanTag = true;
        conv.packets.append({conv.ts, buildFrame(p)});

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    void testTelnetFlowPreferredOverLargerNoiseFlow() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("REAL-SESSION"));
        conv.serverSends(withEor(rec));

        // A bigger non-telnet flow (e.g. an HTTP transfer in the same capture)
        TcpParams noise;
        noise.srcIp = 0x0A000003; noise.dstIp = 0x0A000004;
        noise.srcPort = 80; noise.dstPort = 40000;
        noise.seq = 1;
        noise.payload = QByteArray(4096, 'x');
        conv.packets.prepend({conv.ts - 50000, buildFrame(noise)});

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
        QCOMPARE(session.serverEndpoint, QStringLiteral("10.0.0.1:23"));
    }

    void testAutomaticReplaySkipsLargerTelnetFlows_data() {
        QTest::addColumn<QByteArray>("extraData");
        QTest::newRow("negotiation-only") << QByteArray();
        QTest::newRow("non-gds-record") << withEor(QByteArray(32, 'x'));
    }

    void testAutomaticReplaySkipsLargerTelnetFlows() {
        QFETCH(QByteArray, extraData);
        ConversationBuilder conv;
        conv.handshake();
        const QByteArray record = gdsRecord(QByteArray("DISPLAY"));
        conv.serverSends(withEor(record));

        TcpParams telnet;
        telnet.srcIp = SERVER_IP;
        telnet.dstIp = CLIENT_IP;
        telnet.srcPort = SERVER_PORT;
        telnet.dstPort = CLIENT_PORT + 1;
        telnet.seq = 1;
        telnet.payload = telnetNegotiation() + QByteArray::fromHex("FFF1").repeated(64) + extraData;
        conv.packets.prepend({conv.ts - 50000, buildFrame(telnet)});

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records.first().data, record);
    }

    void testServerInferredFromPortWithoutHandshake() {
        // Capture started mid-session: no SYN packets at all
        ConversationBuilder conv;
        conv.serverSeq = 100000;
        conv.clientSeq = 200000;
        QByteArray rec = gdsRecord(QByteArray("MID-SESSION"));
        conv.serverSends(withEor(rec));
        conv.clientSends(QByteArray(1, IAC) + QByteArray(1, WILL)
                         + QByteArray(1, OPT_EOR));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.serverEndpoint, QStringLiteral("10.0.0.1:23"));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    void testServerInferredFromTn5250DataWithoutHandshake_data() {
        QTest::addColumn<QByteArray>("hostRecord");
        QTest::addColumn<QByteArray>("terminalCursor");
        QTest::newRow("Output Only") << gdsRecord(QByteArray::fromHex("0420"), 0x02)
                                      << QByteArray::fromHex("0101");
        QTest::newRow("Put/Get") << gdsRecord(QByteArray::fromHex("0411000840"))
                                  << QByteArray::fromHex("0411");
        QTest::newRow("terminal input evidence") << gdsRecord(QByteArray(), 0x00)
                                                  << QByteArray::fromHex("0101");
    }

    void testServerInferredFromTn5250DataWithoutHandshake() {
        QFETCH(QByteArray, hostRecord);
        QFETCH(QByteArray, terminalCursor);
        ConversationBuilder conv;
        conv.serverPort = 2023;
        // A terminal Enter reply with a modified field is larger than the
        // entire host record. Row 4, column 17 also resembles ESC + WTD.
        const QByteArray input = gdsRecord(terminalCursor + QByteArray::fromHex("F1110201")
                                           + QByteArray(40, char(0xC1)));
        const QByteArray wire = withEor(hostRecord);
        conv.serverSends(wire.left(3));
        conv.serverSends(wire.mid(3));
        conv.clientSends(withEor(input));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.serverEndpoint, QStringLiteral("10.0.0.1:2023"));
        QCOMPARE(session.clientEndpoint, QStringLiteral("10.0.0.2:51000"));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, hostRecord);
    }

    void testMidSessionWithSplitRecordHeader() {
        ConversationBuilder conv;
        const QByteArray record = gdsRecord(QByteArray("MID-SESSION"));
        const QByteArray framed = withEor(record);
        conv.serverSends(framed.left(2));
        conv.serverSends(framed.mid(2));

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, record);

        // A missing byte must not allow the same fragments to form a signature.
        conv.packets.clear();
        conv.serverSends(framed.left(2));
        ++conv.serverSeq;
        conv.serverSends(framed.mid(2));
        QVERIFY(!PcapReplayLoader::loadData(buildClassicPcap(conv.packets), &session, &error));
    }

    void testListsSeparateStreamsAndCapturedTerminalSettings() {
        ConversationBuilder first;
        first.handshake();
        const QByteArray primary = gdsRecord(QByteArray(512, 'x'));
        first.serverSends(withEor(primary));

        // A later connection on the same TCP endpoints has its own sequence
        // numbers, terminal settings, and display records.
        ConversationBuilder second;
        second.serverSeq = 100000;
        second.clientSeq = 200000;
        second.ts = first.ts;
        second.handshake();
        second.clientSends(QByteArray::fromHex("FFFA1800") + "IBM-3477-FC" + QByteArray::fromHex("FFF0"));
        second.clientSends(QByteArray::fromHex("FFFA270003") + "CODEPAGE" + char(1)
                           + "1147" + QByteArray::fromHex("FFF0"));
        const QByteArray secondary = gdsRecord(QByteArray("SECONDARY"));
        second.serverSends(withEor(secondary));

        TcpParams noise;
        noise.srcIp = 0x0A000003;
        noise.dstIp = 0x0A000004;
        noise.srcPort = 23;
        noise.dstPort = 51001;
        noise.seq = 1;
        noise.payload = QByteArray::fromHex("FFFB01") + "Non-5250 Telnet data";

        auto packets = first.packets + second.packets;
        packets.append({second.ts, buildFrame(noise)});
        const QByteArray capture = buildClassicPcap(packets);
        QString error;
        QVector<ReplaySession> sessions;
        QVERIFY2(PcapReplayLoader::loadAllData(capture, &sessions, &error), qPrintable(error));
        QCOMPARE(sessions.size(), 2);
        QCOMPARE(sessions[0].records.size(), 1);
        QCOMPARE(sessions[0].records.first().data, primary);
        QVERIFY(sessions[0].deviceType.isEmpty());
        QCOMPARE(sessions[0].codePage, 0);
        QCOMPARE(sessions[1].records.size(), 1);
        QCOMPARE(sessions[1].records.first().data, secondary);
        QCOMPARE(sessions[1].deviceType, QStringLiteral("IBM-3477-FC"));
        QCOMPARE(sessions[1].codePage, 1147);

        ReplaySession automatic;
        QVERIFY2(PcapReplayLoader::loadData(capture, &automatic, &error), qPrintable(error));
        QCOMPARE(automatic.records.first().data, primary);
    }

    void testFinalRecordWithoutEorKept() {
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("CUT-OFF"));
        conv.serverSends(rec); // capture ends before IAC EOR arrives

        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(buildClassicPcap(conv.packets),
                                            &session, &error),
                 qPrintable(error));
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records[0].data, rec);
    }

    void testNotACaptureFile() {
        ReplaySession session;
        QString error;
        QVERIFY(!PcapReplayLoader::loadData(QByteArray("definitely not a pcap"),
                                            &session, &error));
        QVERIFY(!error.isEmpty());
    }

    void testEmptyCapture() {
        ReplaySession session;
        QString error;
        QVERIFY(!PcapReplayLoader::loadData(buildClassicPcap({}), &session, &error));
        QVERIFY(!error.isEmpty());
    }

    void testCaptureWithoutTelnetTraffic() {
        QVector<CapturePacket> packets;
        TcpParams p;
        p.srcIp = 0x0A000003; p.dstIp = 0x0A000004;
        p.srcPort = 80; p.dstPort = 40000;
        p.seq = 1;
        p.payload = QByteArray("HTTP/1.1 200 OK\r\n\r\n");
        packets.append({1000, buildFrame(p)});

        ReplaySession session;
        QString error;
        QVERIFY(!PcapReplayLoader::loadData(buildClassicPcap(packets),
                                            &session, &error));
        QVERIFY(!error.isEmpty());
    }

    void testTruncatedCaptureTailTolerated_data() {
        QTest::addColumn<bool>("pcapng");
        QTest::newRow("pcap") << false;
        QTest::newRow("pcapng") << true;
    }

    void testTruncatedCaptureTailTolerated() {
        QFETCH(bool, pcapng);
        ConversationBuilder conv;
        conv.handshake();
        conv.serverSends(telnetNegotiation());
        QByteArray rec = gdsRecord(QByteArray("BEFORE-TRUNCATION"));
        conv.serverSends(withEor(rec));
        conv.serverSends(withEor(gdsRecord(QByteArray("PARTIAL"))));
        QByteArray capture = pcapng ? buildPcapNg(conv.packets) : buildClassicPcap(conv.packets);
        capture.chop(10);
        ReplaySession session;
        QString error;
        QVERIFY2(PcapReplayLoader::loadData(capture, &session, &error), qPrintable(error));
        QVERIFY(session.incompleteCapture);
        QVERIFY(session.gaps.isEmpty());
        QCOMPARE(session.records.size(), 1);
        QCOMPARE(session.records.first().data, rec);

        QVector<ReplaySession> sessions;
        QVERIFY2(PcapReplayLoader::loadAllData(capture, &sessions, &error), qPrintable(error));
        QCOMPARE(sessions.size(), 1);
        QVERIFY(sessions.first().incompleteCapture);
    }

    void testCaptureFileMustBeRegularAndBounded() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QTemporaryFile large(directory.filePath("large-XXXXXX.pcap"));
        QVERIFY(large.open());
        QVERIFY(large.resize(256 * 1024 * 1024 + 1));
        large.close();
        for (const QString &path : {directory.path(), large.fileName()}) {
            const QString expected = path == directory.path() ? "regular file" : "size limit";
            ReplaySession session;
            QVector<ReplaySession> sessions;
            QString error;
            QVERIFY(!PcapReplayLoader::loadFile(path, &session, &error));
            QVERIFY(error.contains(expected));
            QVERIFY(!PcapReplayLoader::loadAllFile(path, &sessions, &error));
            QVERIFY(error.contains(expected));
        }
    }
};

QTEST_MAIN(TestPcapReplay)
#include "test_pcap_replay.moc"
