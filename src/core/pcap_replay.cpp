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

#include "pcap_replay.h"
#include "network/tn5250_qt/telnet/options.h"
#include "network/tn5250_qt/telnet/stream_reader.h"
#include "tn5250/protocol_constants.h"
#include "tn5250/telnet/record_nop.h"
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QThread>
#include <algorithm>
#include <limits>
#include <QtEndian>
#include <optional>
#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace core::pcap {

namespace {

using telnet::TelnetCommand;

bool captureLoadCancelled(QString *error) {
    if (!QThread::currentThread()->isInterruptionRequested())
        return false;
    if (error)
        *error = QStringLiteral("Capture loading cancelled");
    return true;
}

// ---------------------------------------------------------------------------
// Endian-aware integer reads
// ---------------------------------------------------------------------------

quint16 readU16(const uchar *p, bool bigEndian) {
    return bigEndian ? static_cast<quint16>((p[0] << 8) | p[1])
                     : static_cast<quint16>((p[1] << 8) | p[0]);
}

quint32 readU32(const uchar *p, bool bigEndian) {
    return bigEndian
        ? (quint32(p[0]) << 24) | (quint32(p[1]) << 16) | (quint32(p[2]) << 8) | quint32(p[3])
        : (quint32(p[3]) << 24) | (quint32(p[2]) << 16) | (quint32(p[1]) << 8) | quint32(p[0]);
}

// Network byte order (big-endian) reads used by all protocol headers
quint16 readBE16(const uchar *p) { return readU16(p, true); }
quint32 readBE32(const uchar *p) { return readU32(p, true); }

// ---------------------------------------------------------------------------
// Capture container parsing
// ---------------------------------------------------------------------------

// Link-layer types (https://www.tcpdump.org/linktypes.html)
constexpr quint32 LINKTYPE_NULL = 0;
constexpr quint32 LINKTYPE_ETHERNET = 1;
constexpr quint32 LINKTYPE_RAW = 101;
constexpr quint32 LINKTYPE_LOOP = 108;
constexpr quint32 LINKTYPE_LINUX_SLL = 113;
constexpr quint32 LINKTYPE_LINUX_SLL2 = 276;

struct RawPacket {
    qint64 tsUsec = 0;
    quint32 linkType = LINKTYPE_ETHERNET;
    QByteArray frame;
};

// Classic pcap magic numbers as read little-endian from the file
constexpr quint32 PCAP_MAGIC_USEC = 0xA1B2C3D4;      // little-endian file, µs
constexpr quint32 PCAP_MAGIC_USEC_SWAP = 0xD4C3B2A1; // big-endian file, µs
constexpr quint32 PCAP_MAGIC_NSEC = 0xA1B23C4D;      // little-endian file, ns
constexpr quint32 PCAP_MAGIC_NSEC_SWAP = 0x4D3CB2A1; // big-endian file, ns

bool isClassicPcap(const QByteArray &data) {
    if (data.size() < 4) return false;
    quint32 magic = readU32(reinterpret_cast<const uchar *>(data.constData()), false);
    return magic == PCAP_MAGIC_USEC || magic == PCAP_MAGIC_USEC_SWAP
        || magic == PCAP_MAGIC_NSEC || magic == PCAP_MAGIC_NSEC_SWAP;
}

bool parseClassicPcap(const QByteArray &data, QVector<RawPacket> *out, bool &incomplete, QString *error) {
    const uchar *d = reinterpret_cast<const uchar *>(data.constData());
    const qsizetype size = data.size();
    if (size < 24) {
        if (error) *error = QStringLiteral("pcap file truncated (no global header)");
        return false;
    }
    quint32 magic = readU32(d, false);
    bool bigEndian = (magic == PCAP_MAGIC_USEC_SWAP || magic == PCAP_MAGIC_NSEC_SWAP);
    bool nanosecond = (magic == PCAP_MAGIC_NSEC || magic == PCAP_MAGIC_NSEC_SWAP);
    const quint32 linkTypeWord = readU32(d + 20, bigEndian);
    const quint32 linkType = linkTypeWord & 0xFFFF;
    const bool fcsLengthPresent = (linkTypeWord & 0x04000000) != 0;
    const quint32 fcsBytes = fcsLengthPresent ? (linkTypeWord >> 28) * 2 : 0;

    qsizetype pos = 24;
    // Tolerate a capture cut off mid-record (live capture killed): keep the
    // packets parsed so far instead of failing the whole load.
    while (pos + 16 <= size) {
        if (captureLoadCancelled(error)) return false;
        quint32 tsSec = readU32(d + pos, bigEndian);
        quint32 tsFrac = readU32(d + pos + 4, bigEndian);
        quint32 inclLen = readU32(d + pos + 8, bigEndian);
        quint32 origLen = readU32(d + pos + 12, bigEndian);
        pos += 16;
        if (inclLen > static_cast<quint64>(size - pos)) {
            incomplete = true;
            break;
        }
        incomplete |= inclLen < origLen;
        RawPacket pkt;
        pkt.tsUsec = qint64(tsSec) * 1000000
                   + (nanosecond ? qint64(tsFrac) / 1000 : qint64(tsFrac));
        pkt.linkType = linkType;
        // SnapLen can truncate a frame before or within its FCS.
        const quint32 frameLen = fcsBytes > 0 && origLen >= fcsBytes
            ? qMin(inclLen, origLen - fcsBytes) : inclLen;
        pkt.frame = data.mid(pos, frameLen);
        out->append(pkt);
        pos += inclLen;
    }
    incomplete |= pos < size;
    return true;
}

// pcapng block types
constexpr quint32 PCAPNG_SHB = 0x0A0D0D0A;
constexpr quint32 PCAPNG_IDB = 0x00000001;
constexpr quint32 PCAPNG_SPB = 0x00000003;
constexpr quint32 PCAPNG_EPB = 0x00000006;
constexpr quint32 PCAPNG_BYTE_ORDER_MAGIC = 0x1A2B3C4D;

bool isPcapNg(const QByteArray &data) {
    if (data.size() < 12) return false;
    const uchar *d = reinterpret_cast<const uchar *>(data.constData());
    // SHB block type is an endianness palindrome
    return readU32(d, true) == PCAPNG_SHB
        && (readU32(d + 8, true) == PCAPNG_BYTE_ORDER_MAGIC
            || readU32(d + 8, false) == PCAPNG_BYTE_ORDER_MAGIC);
}

// Convert only after applying the signed offset. A raw timestamp or an
// offset by itself can exceed the range while their sum still fits.
qint64 ticksToUsec(quint64 ticks, quint64 ticksPerSecond, qint64 offsetSeconds) {
    constexpr quint64 usecPerSecond = 1000000;
    constexpr qint64 minimum = std::numeric_limits<qint64>::min();
    constexpr qint64 maximum = std::numeric_limits<qint64>::max();
    if (ticksPerSecond == usecPerSecond && offsetSeconds == 0)
        return ticks > quint64(maximum) ? maximum : qint64(ticks);

    const quint64 whole = ticks / ticksPerSecond;
    const quint64 remainder = ticks % ticksPerSecond;
    const quint64 fraction = remainder <= std::numeric_limits<quint64>::max() / usecPerSecond
        ? remainder * usecPerSecond / ticksPerSecond
        : qMin(usecPerSecond - 1, quint64(static_cast<long double>(remainder) * usecPerSecond / ticksPerSecond));

    // Apply the signed whole-second offset in integer space. Even when
    // either operand is huge, they can nearly cancel to a small timestamp.
    if (offsetSeconds < 0) {
        const quint64 offsetMagnitude = quint64(0) - quint64(offsetSeconds);
        if (whole < offsetMagnitude) {
            const quint64 secondsBeforeEpoch = offsetMagnitude - whole;
            const quint64 maxMagnitude = quint64(maximum) + 1;
            if (secondsBeforeEpoch > maxMagnitude / usecPerSecond + 1)
                return minimum;
            const quint64 magnitude = secondsBeforeEpoch * usecPerSecond - fraction;
            return magnitude >= maxMagnitude ? minimum : -static_cast<qint64>(magnitude);
        }
        const quint64 seconds = whole - offsetMagnitude;
        if (seconds > quint64(maximum) / usecPerSecond)
            return maximum;
        return static_cast<qint64>(qMin(quint64(maximum), seconds * usecPerSecond + fraction));
    }

    const quint64 maxSeconds = quint64(maximum) / usecPerSecond;
    const quint64 offset = quint64(offsetSeconds);
    if (offset > maxSeconds || whole > maxSeconds - offset)
        return maximum;
    return static_cast<qint64>(qMin(quint64(maximum), (whole + offset) * usecPerSecond + fraction));
}

struct PcapNgInterface {
    quint32 linkType = LINKTYPE_ETHERNET;
    quint64 ticksPerSecond = 1000000; // from if_tsresol, default 10^-6
    qint64 offsetSeconds = 0;        // from if_tsoffset
};

bool parsePcapNg(const QByteArray &data, QVector<RawPacket> *out, bool &incomplete, QString *error) {
    const uchar *d = reinterpret_cast<const uchar *>(data.constData());
    const qsizetype size = data.size();
    bool bigEndian = false;
    QVector<PcapNgInterface> interfaces;
    qint64 lastTsUsec = 0;
    qsizetype pos = 0;

    while (pos + 12 <= size) {
        if (captureLoadCancelled(error)) return false;
        quint32 blockType = readU32(d + pos, bigEndian);
        if (blockType == PCAPNG_SHB) {
            // New section: re-resolve endianness from the byte-order magic
            if (readU32(d + pos + 8, true) == PCAPNG_BYTE_ORDER_MAGIC) {
                bigEndian = true;
            } else if (readU32(d + pos + 8, false) == PCAPNG_BYTE_ORDER_MAGIC) {
                bigEndian = false;
            } else {
                if (pos > 0) {
                    incomplete = true;
                    break;
                }
                if (error) *error = QStringLiteral("pcapng: bad byte-order magic");
                return false;
            }
            blockType = readU32(d + pos, bigEndian);
            interfaces.clear();
        }
        quint32 totalLen = readU32(d + pos + 4, bigEndian);
        // Block lengths are 4-aligned and include the 12-byte envelope
        if (totalLen < 12 || (totalLen & 3) != 0
            || totalLen > static_cast<quint64>(size - pos)
            || readU32(d + pos + totalLen - 4, bigEndian) != totalLen) {
            break; // truncated or corrupt tail: keep what we have
        }
        const uchar *body = d + pos + 8;
        const quint32 bodyLen = totalLen - 12;

        if (blockType == PCAPNG_IDB && bodyLen >= 8) {
            PcapNgInterface iface;
            iface.linkType = readU16(body, bigEndian);
            // Read the interface clock resolution and offset.
            quint32 opt = 8;
            while (opt + 4 <= bodyLen) {
                quint16 code = readU16(body + opt, bigEndian);
                quint16 len = readU16(body + opt + 2, bigEndian);
                if (code == 0) break; // opt_endofopt
                if (opt + 4 + len > bodyLen) break;
                if (code == 9 && len == 1) {
                    quint8 res = body[opt + 4];
                    quint64 ticks = 1;
                    if (res & 0x80) {
                        for (int i = 0; i < (res & 0x7F) && i < 63; ++i) ticks <<= 1;
                    } else {
                        for (int i = 0; i < res && i < 19; ++i) ticks *= 10;
                    }
                    iface.ticksPerSecond = ticks;
                } else if (code == 14 && len == 8) {
                    const auto *offset = body + opt + 4;
                    iface.offsetSeconds = bigEndian ? qFromBigEndian<qint64>(offset)
                                                    : qFromLittleEndian<qint64>(offset);
                }
                opt += 4 + ((len + 3u) & ~3u);
            }
            interfaces.append(iface);
        } else if (blockType == PCAPNG_EPB && bodyLen >= 20) {
            quint32 ifId = readU32(body, bigEndian);
            quint64 ts = (quint64(readU32(body + 4, bigEndian)) << 32)
                       | readU32(body + 8, bigEndian);
            quint32 capLen = readU32(body + 12, bigEndian);
            quint32 origLen = readU32(body + 16, bigEndian);
            incomplete |= capLen < origLen || capLen > bodyLen - 20;
            if (capLen <= bodyLen - 20) {
                PcapNgInterface iface = (ifId < quint32(interfaces.size()))
                    ? interfaces[ifId] : PcapNgInterface{};
                RawPacket pkt;
                pkt.tsUsec = ticksToUsec(ts, iface.ticksPerSecond, iface.offsetSeconds);
                pkt.linkType = iface.linkType;
                pkt.frame = QByteArray(reinterpret_cast<const char *>(body + 20), capLen);
                out->append(pkt);
                lastTsUsec = pkt.tsUsec;
            }
        } else if (blockType == PCAPNG_SPB && bodyLen >= 4) {
            quint32 origLen = readU32(body, bigEndian);
            quint32 capLen = qMin<quint32>(origLen, bodyLen - 4);
            incomplete |= capLen < origLen;
            PcapNgInterface iface = !interfaces.isEmpty() ? interfaces[0] : PcapNgInterface{};
            RawPacket pkt;
            pkt.tsUsec = lastTsUsec; // SPB carries no timestamp
            pkt.linkType = iface.linkType;
            pkt.frame = QByteArray(reinterpret_cast<const char *>(body + 4), capLen);
            out->append(pkt);
        } else if (blockType == PCAPNG_EPB || blockType == PCAPNG_SPB) {
            incomplete = true;
        }
        pos += totalLen;
    }
    incomplete |= pos < size;
    return true;
}

// ---------------------------------------------------------------------------
// Link / network / transport decapsulation
// ---------------------------------------------------------------------------

struct ParsedTcp {
    QByteArray srcAddr, dstAddr; // 4 (IPv4) or 16 (IPv6) bytes
    quint16 srcPort = 0, dstPort = 0;
    quint32 seq = 0;
    bool syn = false, ack = false, fin = false;
    QByteArray payload;
};

// Returns the offset of the IP header within the frame and sets *ipVersion,
// or -1 if the frame does not carry IP.
qsizetype decapLink(const RawPacket &pkt, int *ipVersion) {
    const uchar *d = reinterpret_cast<const uchar *>(pkt.frame.constData());
    const qsizetype size = pkt.frame.size();

    auto versionFromEtherType = [](quint16 et) -> int {
        if (et == 0x0800) return 4;
        if (et == 0x86DD) return 6;
        return 0;
    };

    switch (pkt.linkType) {
    case LINKTYPE_ETHERNET: {
        qsizetype off = 14;
        if (size < off) return -1;
        quint16 etherType = readBE16(d + 12);
        // Skip 802.1Q / 802.1ad VLAN tags
        while ((etherType == 0x8100 || etherType == 0x88A8 || etherType == 0x9100)
               && size >= off + 4) {
            etherType = readBE16(d + off + 2);
            off += 4;
        }
        int v = versionFromEtherType(etherType);
        if (!v) return -1;
        *ipVersion = v;
        return off;
    }
    case LINKTYPE_LINUX_SLL: {
        if (size < 16) return -1;
        int v = versionFromEtherType(readBE16(d + 14));
        if (!v) return -1;
        *ipVersion = v;
        return 16;
    }
    case LINKTYPE_LINUX_SLL2: {
        if (size < 20) return -1;
        int v = versionFromEtherType(readBE16(d));
        if (!v) return -1;
        *ipVersion = v;
        return 20;
    }
    case LINKTYPE_NULL:
    case LINKTYPE_LOOP: {
        if (size < 4) return -1;
        // The 4-byte address family is written in the capture host's byte
        // order for NULL and big-endian for LOOP; accept either.
        quint32 famLE = readU32(d, false);
        quint32 famBE = readU32(d, true);
        auto familyToVersion = [](quint32 fam) -> int {
            if (fam == 2) return 4;                            // AF_INET
            if (fam == 24 || fam == 28 || fam == 30) return 6; // AF_INET6 variants
            return 0;
        };
        int v = familyToVersion(famLE);
        if (!v) v = familyToVersion(famBE);
        if (!v) return -1;
        *ipVersion = v;
        return 4;
    }
    case LINKTYPE_RAW: {
        if (size < 1) return -1;
        int v = d[0] >> 4;
        if (v != 4 && v != 6) return -1;
        *ipVersion = v;
        return 0;
    }
    default:
        return -1;
    }
}

bool parseTcpPacket(const RawPacket &pkt, ParsedTcp *out) {
    int ipVersion = 0;
    qsizetype ipOff = decapLink(pkt, &ipVersion);
    if (ipOff < 0) return false;

    const uchar *d = reinterpret_cast<const uchar *>(pkt.frame.constData());
    const qsizetype size = pkt.frame.size();
    qsizetype tcpOff = 0;
    qsizetype ipPayloadEnd = 0;

    if (ipVersion == 4) {
        if (size < ipOff + 20) return false;
        const uchar *ip = d + ipOff;
        if ((ip[0] >> 4) != 4) return false;
        const qsizetype ihl = (ip[0] & 0x0F) * 4;
        if (ihl < 20 || size < ipOff + ihl) return false;
        // Skip fragmented packets: MF set or fragment offset non-zero
        quint16 fragField = readBE16(ip + 6);
        if ((fragField & 0x2000) || (fragField & 0x1FFF)) return false;
        if (ip[9] != 6) return false; // not TCP
        qsizetype totalLen = readBE16(ip + 2);
        // Bound by the IP total length to trim Ethernet trailer padding. A
        // total length of 0 is what segmentation offload (TSO) leaves in a
        // capture taken on the sending host: the frame holds the datagram
        if (totalLen == 0)
            ipPayloadEnd = size;
        else
            ipPayloadEnd = qMin<qsizetype>(size, ipOff + totalLen);
        tcpOff = ipOff + ihl;
        out->srcAddr = QByteArray(reinterpret_cast<const char *>(ip + 12), 4);
        out->dstAddr = QByteArray(reinterpret_cast<const char *>(ip + 16), 4);
    } else {
        if (size < ipOff + 40) return false;
        const uchar *ip = d + ipOff;
        if ((ip[0] >> 4) != 6) return false;
        qsizetype payloadLen = readBE16(ip + 4);
        quint8 nextHeader = ip[6];
        out->srcAddr = QByteArray(reinterpret_cast<const char *>(ip + 8), 16);
        out->dstAddr = QByteArray(reinterpret_cast<const char *>(ip + 24), 16);
        qsizetype hdrOff = ipOff + 40;
        // A payload length of 0 is a TSO/LSO capture or a jumbogram: either
        // way the frame holds the datagram (as for IPv4 total length 0)
        if (payloadLen == 0)
            ipPayloadEnd = size;
        else
            ipPayloadEnd = qMin<qsizetype>(size, hdrOff + payloadLen);
        // Walk extension headers until TCP
        while (nextHeader != 6) {
            if (nextHeader == 0 || nextHeader == 43 || nextHeader == 60) {
                if (ipPayloadEnd < hdrOff + 8) return false;
                quint8 next = d[hdrOff];
                qsizetype extLen = (d[hdrOff + 1] + 1) * 8;
                nextHeader = next;
                hdrOff += extLen;
            } else if (nextHeader == 44) { // fragment header
                if (ipPayloadEnd < hdrOff + 8) return false;
                quint16 fragField = readBE16(d + hdrOff + 2);
                if (fragField & 0xFFF9) return false; // offset != 0 or MF set
                nextHeader = d[hdrOff];
                hdrOff += 8;
            } else {
                return false; // unsupported header chain
            }
        }
        tcpOff = hdrOff;
    }

    if (ipPayloadEnd < tcpOff + 20) return false;
    const uchar *tcp = d + tcpOff;
    const qsizetype dataOff = (tcp[12] >> 4) * 4;
    if (dataOff < 20 || ipPayloadEnd < tcpOff + dataOff) return false;
    out->srcPort = readBE16(tcp);
    out->dstPort = readBE16(tcp + 2);
    out->seq = readBE32(tcp + 4);
    quint8 flags = tcp[13];
    out->syn = flags & 0x02;
    out->ack = flags & 0x10;
    out->fin = flags & 0x01;
    out->payload = pkt.frame.mid(tcpOff + dataOff, ipPayloadEnd - tcpOff - dataOff);
    return true;
}

// ---------------------------------------------------------------------------
// TCP flow tracking and reassembly
// ---------------------------------------------------------------------------

struct Endpoint {
    QByteArray addr;
    quint16 port = 0;

    bool operator==(const Endpoint &o) const { return port == o.port && addr == o.addr; }
    bool operator<(const Endpoint &o) const {
        if (addr != o.addr) return addr < o.addr;
        return port < o.port;
    }
    QString toString() const {
        QHostAddress ha;
        if (addr.size() == 4) {
            ha.setAddress(readBE32(reinterpret_cast<const uchar *>(addr.constData())));
        } else if (addr.size() == 16) {
            ha.setAddress(reinterpret_cast<const quint8 *>(addr.constData()));
        }
        QString s = ha.toString();
        return addr.size() == 16 ? QStringLiteral("[%1]:%2").arg(s).arg(port)
                                 : QStringLiteral("%1:%2").arg(s).arg(port);
    }
};

struct TcpSegment {
    qint64 tsUsec = 0;
    quint32 seq = 0;
    QByteArray payload;
};

struct FlowDirection {
    bool sawSyn = false;
    bool sawSynAck = false;
    bool isnKnown = false;
    quint32 isn = 0; // sequence number of the SYN
    qint64 payloadBytes = 0;
    QVector<TcpSegment> segments;
};

struct Flow {
    Endpoint a, b;       // a < b (canonical order)
    FlowDirection ab, ba; // a→b and b→a
    qint64 firstTsUsec = 0;
};

// A contiguous run of reassembled stream bytes with the timestamp of the
// packet that carried them.
struct StreamChunk {
    qint64 tsUsec = 0;
    QByteArray data;
    qint64 missingBefore = 0; // bytes lost between the previous chunk and this one
};

QVector<StreamChunk> reassembleDirection(const FlowDirection &dir, qsizetype prefixLimit = 0) {
    QVector<StreamChunk> chunks;
    if (dir.segments.isEmpty()) return chunks;

    // Establish the stream base: first byte after the SYN when we saw the
    // handshake, otherwise the smallest sequence number relative to the
    // earliest segment (signed 32-bit distance handles wraparound).
    quint32 base;
    if (dir.isnKnown) {
        base = dir.isn + 1;
    } else {
        base = dir.segments.first().seq;
        for (const TcpSegment &s : dir.segments) {
            if (qint32(s.seq - base) < 0) base = s.seq;
        }
    }

    QVector<const TcpSegment *> ordered;
    ordered.reserve(dir.segments.size());
    for (const TcpSegment &s : dir.segments) ordered.append(&s);
    std::stable_sort(ordered.begin(), ordered.end(),
        [base](const TcpSegment *l, const TcpSegment *r) {
            return qint32(l->seq - base) < qint32(r->seq - base);
        });

    qint64 nextExpected = 0;
    qsizetype prefixRemaining = prefixLimit;
    for (const TcpSegment *s : ordered) {
        if (captureLoadCancelled(nullptr)) return {};
        qint64 relStart = qint64(qint32(s->seq - base));
        qint64 missing = 0;
        if (relStart > nextExpected) {
            // A probe never combines bytes from opposite sides of a gap.
            if (prefixLimit && !chunks.isEmpty())
                break;
            // Hole in the capture: bytes were lost. Mark it and go on from
            // here; extractRecords() drops the record that spans it
            missing = relStart - nextExpected;
            nextExpected = relStart;
        }
        qint64 skip = nextExpected - relStart; // retransmitted/overlapping prefix
        if (skip >= s->payload.size()) continue;
        StreamChunk chunk;
        chunk.tsUsec = s->tsUsec;
        chunk.missingBefore = missing;
        chunk.data = s->payload.mid(skip, prefixLimit ? prefixRemaining : -1);
        nextExpected += chunk.data.size();
        if (prefixLimit)
            prefixRemaining -= chunk.data.size();
        chunks.append(chunk);
        if (prefixLimit && prefixRemaining == 0)
            break;
    }
    return chunks;
}

// ---------------------------------------------------------------------------
// Passive telnet stream extraction
// ---------------------------------------------------------------------------

// Prefer EOR framing for captures that start mid-session and may have missed
// negotiation. When neither negotiation nor a delimiter is found, the
// capture may instead be an ordinary Telnet stream.
QVector<ReplayRecord> extractRecords(const QVector<StreamChunk> &chunks,
                                     bool assumeEor, QVector<ReplayGap> &gaps) {
    telnet::StreamReader reader;
    using Kind = telnet::StreamReader::Kind;
    enum class Framing { Unframed, AssumedEor, Eor };
    constexpr auto iac = static_cast<uint8_t>(TelnetCommand::IAC);
    constexpr auto eor = static_cast<uint8_t>(TelnetCommand::EOR);
    constexpr auto eorOption = static_cast<uint8_t>(telnet::TelnetOption::END_OF_RECORD);
    QVector<ReplayRecord> records;
    QByteArray current;
    std::vector<std::size_t> nops;
    qint64 currentTs = 0;
    Framing framing = assumeEor ? Framing::AssumedEor : Framing::Unframed;
    bool resync = false;

    for (const StreamChunk &chunk : chunks) {
        if (captureLoadCancelled(nullptr)) return {};
        if (chunk.missingBefore > 0) {
            gaps.append({chunk.tsUsec, chunk.missingBefore});
            // Discard the partial record and any Telnet sequence cut by the
            // gap. Skip through the next real EOR before accepting data again.
            reader.reset();
            current.clear();
            nops.clear();
            resync = true;
        }

        reader.append(chunk.data);
        while (const auto token = reader.next(resync || (framing != Framing::Unframed && !current.isEmpty()))) {
            if (token->kind == Kind::Command && token->byte == eor) {
                if (!current.isEmpty()) {
                    tn5250::protocol::discardInterleavedNops(current, nops);
                    records.append({chunk.tsUsec, telnet::repairGdsRecordLength(current)});
                    current.clear();
                    nops.clear();
                }
                framing = Framing::Eor;
                resync = false;
            } else if (token->kind == Kind::Negotiation && token->option == eorOption &&
                       (token->byte == static_cast<uint8_t>(TelnetCommand::DO) ||
                        token->byte == static_cast<uint8_t>(TelnetCommand::WILL))) {
                framing = Framing::Eor;
            } else if (!resync && token->kind == Kind::AmbiguousNop) {
                nops.push_back(current.size());
                current.append(static_cast<char>(iac));
                current.append(static_cast<char>(token->byte));
                currentTs = chunk.tsUsec;
            } else if (!resync && (token->kind == Kind::Data || token->kind == Kind::UnescapedIac)) {
                const auto byte = token->kind == Kind::Data ? token->byte : iac;
                current.append(static_cast<char>(byte));
                currentTs = chunk.tsUsec;
            }
        }
    }

    if (framing == Framing::AssumedEor) {
        current.clear();
        gaps.clear();
        return extractRecords(chunks, false, gaps);
    }

    // Without a final EOR the actual GDS length is unknown. Preserve the
    // tail as captured and let the existing decoder use its length prefix.
    if (!current.isEmpty())
        records.append({currentTs, current});
    return records;
}

// A direction looks like TN5250 when its stream opens with telnet
// negotiation (IAC) or, for captures started mid-session, directly with a
// GDS record (record type 0x12A0 at offset 2 of the length-prefixed record).
bool looksLikeTn5250(const FlowDirection &dir) {
    QByteArray prefix;
    for (const StreamChunk &chunk : reassembleDirection(dir, 4))
        prefix.append(chunk.data);
    return prefix.startsWith(static_cast<char>(TelnetCommand::IAC)) ||
           (prefix.size() == 4 && static_cast<uchar>(prefix[2]) == 0x12 &&
            static_cast<uchar>(prefix[3]) == 0xA0);
}

bool isTelnetServerPort(quint16 port) {
    return port == 23 || port == 992;
}

enum class GdsSender { Unknown, Server, Terminal };

bool isDisplayCommand(quint8 code) {
    using namespace tn5250::protocol;
    switch (code) {
    case CC_CLEAR_UNIT:
    case CC_CLEAR_UNIT_ALTERNATE:
    case CC_WRITE_TO_DISPLAY:
    case CC_WRITE_ERROR_CODE:
    case CC_WRITE_ERROR_CODE_TO_WINDOW:
    case CC_ROLL:
    case CC_CLEAR_FORMAT_TABLE:
    case CC_READ_INPUT_FIELDS:
    case CC_READ_MDT_FIELDS:
    case CC_READ_IMMEDIATE:
    case CC_READ_SCREEN:
    case CC_READ_SCREEN_EXT_ATTR:
    case CC_READ_SCREEN_TO_PRINT:
    case CC_READ_SCREEN_TO_PRINT_EXT_ATTR:
    case CC_WRITE_STRUCTURED_FIELD:
        return true;
    default:
        return false;
    }
}

bool looksLikeAidResponse(const uchar *payload, qsizetype size) {
    using namespace tn5250::protocol;
    if (size < 3 || payload[0] == 0 || payload[1] == 0)
        return false;

    // Cursor row/column and AID, optionally followed by an SBA field address.
    const quint8 aid = payload[2];
    const bool knownAid = (aid >= 0x31 && aid <= 0x3C) || (aid >= 0xB1 && aid <= 0xBD) ||
                          aid == 0xF1 || (aid >= 0xF3 && aid <= 0xF6) || aid == 0xF8 || aid == 0x3F;
    return knownAid && (size == 3 || (size >= 6 && payload[3] == ORDER_SBA && payload[4] && payload[5]));
}

GdsSender gdsSender(const uchar *record, qsizetype length) {
    using namespace tn5250::protocol;
    constexpr qsizetype fixedHeaderSize = GDS_HEADER_SIZE - GDS_VAR_HDR_LEN;
    const qsizetype varHeaderSize = record[fixedHeaderSize];
    if (varHeaderSize < GDS_VAR_HDR_LEN || fixedHeaderSize + varHeaderSize > length ||
        record[fixedHeaderSize + 2] != 0)
        return GdsSender::Unknown;

    const quint8 opcode = record[fixedHeaderSize + 3];
    const quint8 flags = record[fixedHeaderSize + 1];
    if (opcode == 0 && (flags == GDS_FLAG_ATN || flags == GDS_FLAG_SRQ))
        return GdsSender::Terminal;
    if (flags != 0)
        return GdsSender::Unknown;

    switch (opcode) {
    case GDS_OPCODE_INVITE:
    case GDS_OPCODE_OUTPUT_ONLY:
    case GDS_OPCODE_RESTORE:
    case GDS_OPCODE_READ_SCREEN:
    case GDS_OPCODE_MSG_LIGHT_ON:
    case GDS_OPCODE_MSG_LIGHT_OFF:
        return GdsSender::Server;
    default:
        break;
    }
    if (opcode != GDS_OPCODE_PUT_GET)
        return GdsSender::Unknown;

    // PUT_GET is shared. In particular, cursor row 4 matches ESC and some
    // column numbers match a command byte. Treat overlapping layouts as
    // unknown instead of assuming every ESC prefix is a host command.
    const uchar *payload = record + fixedHeaderSize + varHeaderSize;
    const qsizetype size = length - fixedHeaderSize - varHeaderSize;
    const bool hostCommand = size >= 2 && payload[0] == ESC && isDisplayCommand(payload[1]);
    const bool terminalInput = looksLikeAidResponse(payload, size);
    if (hostCommand == terminalInput)
        return GdsSender::Unknown;
    return hostCommand ? GdsSender::Server : GdsSender::Terminal;
}

GdsSender inferDirectionFromRecords(const FlowDirection &direction) {
    using namespace tn5250::protocol;
    // Sample at most one maximally escaped record's worth of wire bytes.
    constexpr qsizetype probeLimit = 2 * GDS_MAX_RECORD_LEN + 2;
    QVector<ReplayGap> gaps;
    const auto frames = extractRecords(reassembleDirection(direction, probeLimit), true, gaps);
    GdsSender detected = GdsSender::Unknown;
    for (const ReplayRecord &frame : frames) {
        qsizetype offset = 0;
        while (frame.data.size() - offset >= GDS_HEADER_SIZE) {
            const auto *record = reinterpret_cast<const uchar *>(frame.data.constData() + offset);
            const qsizetype length = readBE16(record);
            if (length < GDS_HEADER_SIZE || length > frame.data.size() - offset ||
                record[2] != GDS_RECORD_TYPE_HI || record[3] != GDS_RECORD_TYPE_LO)
                break;

            const GdsSender sender = gdsSender(record, length);
            if (sender != GdsSender::Unknown) {
                if (detected != GdsSender::Unknown && detected != sender)
                    return GdsSender::Unknown;
                detected = sender;
            }
            offset += length;
        }
    }
    return detected;
}

bool serverIsEndpointA(const Flow &flow) {
    if (flow.ab.sawSynAck || flow.ba.sawSynAck)
        return flow.ab.sawSynAck;
    if (flow.ab.sawSyn || flow.ba.sawSyn)
        return flow.ba.sawSyn;
    if (isTelnetServerPort(flow.a.port) != isTelnetServerPort(flow.b.port))
        return isTelnetServerPort(flow.a.port);

    const GdsSender ab = inferDirectionFromRecords(flow.ab);
    const GdsSender ba = inferDirectionFromRecords(flow.ba);
    if (ab != ba)
        return ab == GdsSender::Server || ba == GdsSender::Terminal;

    // When the available records do not distinguish either role, retain the
    // previous byte-volume fallback.
    return flow.ab.payloadBytes >= flow.ba.payloadBytes;
}

int environmentCodePage(const QByteArray &payload) {
    // NEW-ENVIRON IS and INFO use VAR/USERVAR name VALUE value, with marker
    // bytes escaped. Capture the code page only, without retaining credentials.
    if (payload.isEmpty() || (payload[0] != 0 && payload[0] != 2))
        return 0;

    QByteArray name;
    QByteArray value;
    bool readingValue = false;
    auto readCodePage = [&] {
        bool ok = false;
        const int id = value.toInt(&ok);
        return name == "CODEPAGE" && ok && id > 0 ? id : 0;
    };

    for (qsizetype i = 1; i < payload.size(); ++i) {
        char byte = payload[i];
        if (byte == 0 || byte == 3) { // VAR / USERVAR
            if (const int id = readCodePage())
                return id;
            name.clear();
            value.clear();
            readingValue = false;
        } else if (byte == 1) { // VALUE
            readingValue = true;
        } else {
            if (byte == 2) { // ESC
                if (++i == payload.size())
                    break;
                byte = payload[i];
            }
            (readingValue ? value : name).append(byte);
        }
    }
    return readCodePage();
}

void readTerminalNegotiation(const FlowDirection &terminal, ReplaySession &session) {
    using Kind = telnet::StreamReader::Kind;
    using telnet::TelnetOption;
    telnet::StreamReader reader;
    // Keep metadata probing local to the initial negotiation. Mid-session
    // captures may start with application data and have no metadata.
    constexpr qsizetype negotiationLimit = 64 * 1024;
    for (const StreamChunk &chunk : reassembleDirection(terminal, negotiationLimit)) {
        reader.append(chunk.data);
        while (const auto token = reader.next(false)) {
            if (token->kind == Kind::Data || token->kind == Kind::UnescapedIac)
                return;
            if (token->kind != Kind::Subnegotiation || token->payload.isEmpty())
                continue;
            const auto option = static_cast<TelnetOption>(token->option);
            if (option == TelnetOption::TERMINAL_TYPE && token->payload[0] == 0) { // IS
                const QByteArray model = token->payload.mid(1, 64);
                if (std::all_of(model.cbegin(), model.cend(), [](char c) { return c >= ' ' && c <= '~'; }))
                    session.deviceType = QString::fromLatin1(model);
            } else if (option == TelnetOption::NEW_ENVIRON) {
                if (const int id = environmentCodePage(token->payload))
                    session.codePage = id;
            }
        }
    }
}

bool loadCapture(const QByteArray &data, QVector<ReplaySession> &sessions, bool all, QString *error) {
    QVector<RawPacket> packets;
    bool incomplete = false;
    if (isClassicPcap(data)) {
        if (!parseClassicPcap(data, &packets, incomplete, error)) return false;
    } else if (isPcapNg(data)) {
        if (!parsePcapNg(data, &packets, incomplete, error)) return false;
    } else {
        if (error) *error = QStringLiteral("Not a pcap or pcapng capture file");
        return false;
    }

    // Group TCP segments into bidirectional flows
    QVector<Flow> flows;
    QHash<QByteArray, int> flowIndex;
    for (const RawPacket &pkt : packets) {
        if (captureLoadCancelled(error)) return false;
        ParsedTcp tcp;
        if (!parseTcpPacket(pkt, &tcp)) continue;

        Endpoint src{tcp.srcAddr, tcp.srcPort};
        Endpoint dst{tcp.dstAddr, tcp.dstPort};
        bool srcIsA = src < dst;
        const Endpoint &a = srcIsA ? src : dst;
        const Endpoint &b = srcIsA ? dst : src;

        QByteArray key = a.addr;
        key.append(reinterpret_cast<const char *>(&a.port), 2);
        key.append(b.addr);
        key.append(reinterpret_cast<const char *>(&b.port), 2);

        int idx = flowIndex.value(key, -1);
        // A later open can reuse the same address/port tuple. Keep those TCP
        // sessions separate, while accepting retransmitted SYNs in one flow.
        if (idx >= 0 && tcp.syn && !tcp.ack) {
            const FlowDirection &sender = srcIsA ? flows[idx].ab : flows[idx].ba;
            if (sender.isnKnown ? sender.isn != tcp.seq
                                : !flows[idx].ab.segments.isEmpty() || !flows[idx].ba.segments.isEmpty())
                idx = -1;
        }
        if (idx < 0) {
            idx = flows.size();
            flowIndex.insert(key, idx);
            Flow flow;
            flow.a = a;
            flow.b = b;
            flow.firstTsUsec = pkt.tsUsec;
            flows.append(flow);
        }
        FlowDirection &dir = srcIsA ? flows[idx].ab : flows[idx].ba;

        if (tcp.syn) {
            dir.sawSyn = true;
            dir.sawSynAck = tcp.ack;
            dir.isnKnown = true;
            dir.isn = tcp.seq;
        }
        if (!tcp.payload.isEmpty()) {
            TcpSegment seg;
            seg.tsUsec = pkt.tsUsec;
            seg.seq = tcp.seq + (tcp.syn ? 1u : 0u); // SYN consumes one sequence number before the payload.
            seg.payload = tcp.payload;
            dir.payloadBytes += tcp.payload.size();
            dir.segments.append(seg);
        }
    }

    if (flows.isEmpty()) {
        if (error) *error = QStringLiteral("No TCP traffic found in capture");
        return false;
    }

    QVector<const Flow *> candidates;
    for (const Flow &flow : flows) {
        if (captureLoadCancelled(error)) return false;
        if (looksLikeTn5250(flow.ab) || looksLikeTn5250(flow.ba))
            candidates.append(&flow);
    }
    if (candidates.isEmpty()) {
        if (error) *error = QStringLiteral("No telnet/TN5250 flow found in capture");
        return false;
    }
    // Rank replayable streams by TCP payload volume, with capture order
    // breaking ties.
    std::stable_sort(candidates.begin(), candidates.end(), [](const Flow *a, const Flow *b) {
        return a->ab.payloadBytes + a->ba.payloadBytes > b->ab.payloadBytes + b->ba.payloadBytes;
    });

    for (const Flow *candidate : candidates) {
        if (captureLoadCancelled(error)) return false;
        const bool serverIsA = serverIsEndpointA(*candidate);
        const FlowDirection &hostToClient = serverIsA ? candidate->ab : candidate->ba;
        ReplaySession session;
        session.incompleteCapture = incomplete;
        session.records = extractRecords(reassembleDirection(hostToClient), !hostToClient.isnKnown, session.gaps);
        if (captureLoadCancelled(error)) return false;
        const auto hasGdsFrame = [](const ReplayRecord &record) {
            using namespace tn5250::protocol;
            return record.data.size() >= GDS_HEADER_SIZE &&
                   static_cast<uchar>(record.data[2]) == GDS_RECORD_TYPE_HI &&
                   static_cast<uchar>(record.data[3]) == GDS_RECORD_TYPE_LO;
        };
        if (!std::any_of(session.records.cbegin(), session.records.cend(), hasGdsFrame))
            continue;

        session.serverEndpoint = (serverIsA ? candidate->a : candidate->b).toString();
        session.clientEndpoint = (serverIsA ? candidate->b : candidate->a).toString();
        readTerminalNegotiation(serverIsA ? candidate->ba : candidate->ab, session);
        sessions.append(std::move(session));
        if (!all)
            break;
    }
    if (sessions.isEmpty()) {
        if (error) *error = QStringLiteral("No TN5250 session data found in capture");
        return false;
    }
    return true;
}

std::optional<QByteArray> readCaptureFile(const QString &path, QString *error) {
    if (captureLoadCancelled(error))
        return std::nullopt;
    if (!QFileInfo(path).isFile()) {
        if (error) *error = QStringLiteral("Capture must be a regular file: %1").arg(path);
        return std::nullopt;
    }
    QFile file(path);
#ifdef Q_OS_UNIX
    // Validate the opened object too. A changed path must not make open()
    // block waiting for the writer of a FIFO.
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat status {};
    const bool opened = fd >= 0 && ::fstat(fd, &status) == 0 && S_ISREG(status.st_mode) &&
                        file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle);
    if (!opened && fd >= 0)
        ::close(fd);
#else
    const bool opened = file.open(QIODevice::ReadOnly);
#endif
    if (!opened) {
        if (error) *error = QStringLiteral("Cannot open file: %1").arg(path);
        return std::nullopt;
    }
    constexpr qint64 maxCaptureBytes = 256 * 1024 * 1024;
    constexpr qint64 chunkSize = 1024 * 1024;
    auto tooLarge = [&] {
        if (error) *error = QStringLiteral("Capture exceeds the 256 MiB size limit");
        return std::nullopt;
    };
    if (file.size() > maxCaptureBytes)
        return tooLarge();

    QByteArray data;
    while (!file.atEnd()) {
        if (captureLoadCancelled(error))
            return std::nullopt;
        const QByteArray chunk = file.read(qMin(chunkSize, maxCaptureBytes - data.size() + 1));
        if (file.error() != QFileDevice::NoError) {
            if (error) *error = QStringLiteral("Cannot read capture: %1").arg(file.errorString());
            return std::nullopt;
        }
        if (chunk.isEmpty())
            break;
        if (chunk.size() > maxCaptureBytes - data.size())
            return tooLarge();
        data.append(chunk);
    }
    return data;
}

} // namespace

bool PcapReplayLoader::loadFile(const QString &path, ReplaySession *out, QString *error) {
    const auto data = readCaptureFile(path, error);
    return data && loadData(*data, out, error);
}

bool PcapReplayLoader::loadData(const QByteArray &data, ReplaySession *out, QString *error) {
    QVector<ReplaySession> sessions;
    if (!loadCapture(data, sessions, false, error))
        return false;
    *out = std::move(sessions.first());
    return true;
}

bool PcapReplayLoader::loadAllFile(const QString &path, QVector<ReplaySession> *out, QString *error) {
    const auto data = readCaptureFile(path, error);
    return data && loadAllData(*data, out, error);
}

bool PcapReplayLoader::loadAllData(const QByteArray &data, QVector<ReplaySession> *out, QString *error) {
    QVector<ReplaySession> sessions;
    if (!loadCapture(data, sessions, true, error))
        return false;
    *out = std::move(sessions);
    return true;
}

} // namespace core::pcap
