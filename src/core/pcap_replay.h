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

#pragma once

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QVector>
#include <cstdint>

namespace core::pcap {

// One host→client EOR frame (which may contain several GDS records), or the
// application data left after the last EOR in the capture. Telnet commands
// have been stripped and IAC data has been unescaped.
struct ReplayRecord {
    qint64 timestampUsec = 0; // capture timestamp of the packet that completed the record
    QByteArray data;          // raw GDS record bytes
};

// Bytes missing from the captured host->client stream (lost packets). The
// record that spans the gap is dropped and replay resumes at the next one.
struct ReplayGap {
    qint64 timestampUsec = 0; // capture timestamp of the first packet after the gap
    qint64 missingBytes = 0;
};

// A replayable TN5250 session extracted from a capture file.
struct ReplaySession {
    QVector<ReplayRecord> records;
    QVector<ReplayGap> gaps;
    QString serverEndpoint; // "address:port" of the AS/400 side
    QString clientEndpoint; // "address:port" of the terminal side
    QString deviceType;     // TERMINAL-TYPE IS, when captured
    int codePage = 0;        // NEW-ENVIRON CODEPAGE, or 0 when unknown
    bool incompleteCapture = false; // packet truncation or incomplete container tail
};

// Loads a TN5250 session from a packet capture.
//
// Supported containers: classic pcap (both endiannesses, microsecond and
// nanosecond timestamp variants) and pcapng (Section Header / Interface
// Description / Enhanced Packet / Simple Packet blocks).
// Supported link layers: Ethernet (including 802.1Q/802.1ad VLAN tags),
// Linux cooked SLL and SLL2, raw IP, and BSD loopback (NULL/LOOP).
// IPv4 and IPv6 are supported; fragmented IP packets are ignored.
//
// The loader reassembles every TCP flow in the capture, selects the flow
// that carries telnet/TN5250 traffic (and within it the host→client
// direction), strips the telnet layer, and splits the application stream
// into GDS records at IAC EOR boundaries.
class PcapReplayLoader {
  public:
    // Reads `path` and extracts the session. Returns false and sets *error
    // (if non-null) when the file cannot be read, is not a recognized
    // capture format, or contains no TN5250 session data.
    static bool loadFile(const QString &path, ReplaySession *out, QString *error);

    // Same as loadFile but operates on an in-memory capture image.
    static bool loadData(const QByteArray &data, ReplaySession *out, QString *error);

    // Enumerates replayable streams in the same preference order as loadFile.
    static bool loadAllFile(const QString &path, QVector<ReplaySession> *out, QString *error);
    static bool loadAllData(const QByteArray &data, QVector<ReplaySession> *out, QString *error);
};

} // namespace core::pcap

Q_DECLARE_METATYPE(core::pcap::ReplaySession)
