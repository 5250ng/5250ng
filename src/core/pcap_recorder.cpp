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

#include "pcap_recorder.h"

#include <QDir>
#include <QFileInfo>
#include <QtEndian>

namespace core::pcap {
namespace {

constexpr quint32 rawIpLinkType = 101;
constexpr qsizetype maxSegmentSize = 1400;

void put16(QByteArray &bytes, qsizetype offset, quint16 value) {
    qToBigEndian(value, bytes.data() + offset);
}

void put32(QByteArray &bytes, qsizetype offset, quint32 value) {
    qToBigEndian(value, bytes.data() + offset);
}

QByteArray addressBytes(const QHostAddress &address, bool ipv4, quint32 v4) {
    if (ipv4) {
        QByteArray bytes(4, '\0');
        put32(bytes, 0, v4);
        return bytes;
    }
    const Q_IPV6ADDR v6 = address.toIPv6Address();
    return QByteArray(reinterpret_cast<const char *>(v6.c), sizeof(v6.c));
}

quint16 checksum(QByteArrayView bytes) {
    quint32 sum = 0;
    qsizetype offset = 0;
    for (; offset + 1 < bytes.size(); offset += 2)
        sum += qFromBigEndian<quint16>(bytes.data() + offset);
    if (offset < bytes.size())
        sum += quint16(static_cast<quint8>(bytes[offset])) << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return static_cast<quint16>(~sum);
}

} // namespace

bool Recorder::start(const QString &path, const Endpoint &client, const Endpoint &server,
                     qint64 timestampUsec) {
    if (active())
        return false;
    const QFileInfo target(path);
    const QString existingPath = target.canonicalFilePath();
    const QString directory = QFileInfo(target.absolutePath()).canonicalFilePath();
    m_path = !existingPath.isEmpty() ? existingPath : QDir(directory).absoluteFilePath(target.fileName());
    m_error.clear();
    m_bytes = m_records = 0;
    m_sequence[0] = m_sequence[1] = 0;
    if (directory.isEmpty() || (target.exists() && !target.isFile()))
        return fail(QStringLiteral("The capture destination must be a file in an existing folder."));
    if (client.address.isNull() || server.address.isNull())
        return fail(QStringLiteral("The socket has no capture endpoints."));

    bool clientIpv4, serverIpv4;
    const quint32 clientV4 = client.address.toIPv4Address(&clientIpv4);
    const quint32 serverV4 = server.address.toIPv4Address(&serverIpv4);
    const bool ipv4 = clientIpv4 && serverIpv4;
    m_addresses[0] = addressBytes(client.address, ipv4, clientV4);
    m_addresses[1] = addressBytes(server.address, ipv4, serverV4);
    m_ports[0] = client.port;
    m_ports[1] = server.port;

    m_lock = std::make_unique<QLockFile>(m_path + QStringLiteral(".5250ng-recording.lock"));
    m_lock->setStaleLockTime(0);
    if (!m_lock->tryLock())
        return fail(QStringLiteral("Could not reserve the capture destination. Check folder permissions or choose another path."));
    m_file = std::make_unique<QSaveFile>(m_path);
    if (!m_file->open(QIODevice::WriteOnly)
        || !m_file->setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return fail(m_file->errorString());

    // Classic PCAP, big endian, microsecond timestamps, raw IP.
    QByteArray header(24, '\0');
    put32(header, 0, 0xA1B2C3D4);
    put16(header, 4, 2);
    put16(header, 6, 4);
    put32(header, 16, 65535);
    put32(header, 20, rawIpLinkType);
    // Mark server direction even on custom ports, with or without Telnet.
    return append(header) && packet(false, 0x02, {}, timestampUsec)
        && packet(true, 0x12, {}, timestampUsec)
        && packet(false, 0x10, {}, timestampUsec);
}

bool Recorder::write(bool inbound, QByteArrayView data, qint64 timestampUsec) {
    while (!data.empty()) {
        const qsizetype size = qMin(maxSegmentSize, data.size());
        if (!packet(inbound, 0x18, data.first(size), timestampUsec))
            return false;
        m_bytes += size;
        data = data.sliced(size);
    }
    return true;
}

bool Recorder::packet(bool inbound, quint8 flags, QByteArrayView data, qint64 timestampUsec) {
    const int src = inbound ? 1 : 0;
    const int dst = 1 - src;
    const bool ipv4 = m_addresses[src].size() == 4;
    const qsizetype ipSize = ipv4 ? 20 : 40;
    const auto tcpSize = static_cast<quint16>(20 + data.size());

    QByteArray tcp(20, '\0');
    put16(tcp, 0, m_ports[src]);
    put16(tcp, 2, m_ports[dst]);
    put32(tcp, 4, m_sequence[src]);
    if (flags & 0x10)
        put32(tcp, 8, m_sequence[dst]);
    tcp[12] = 0x50;
    tcp[13] = static_cast<char>(flags);
    put16(tcp, 14, 65535);
    tcp.append(data.data(), data.size());

    QByteArray pseudo = m_addresses[src] + m_addresses[dst];
    if (ipv4) {
        pseudo.append(QByteArray(4, '\0'));
        pseudo[9] = 6;
        put16(pseudo, 10, tcpSize);
    } else {
        pseudo.append(QByteArray(8, '\0'));
        put32(pseudo, 32, tcpSize);
        pseudo[39] = 6;
    }
    pseudo.append(tcp);
    put16(tcp, 16, checksum(pseudo));

    QByteArray ip(ipSize, '\0');
    if (ipv4) {
        ip[0] = 0x45;
        put16(ip, 2, static_cast<quint16>(ipSize + tcpSize));
        ip[8] = 64;
        ip[9] = 6;
        ip.replace(12, 4, m_addresses[src]);
        ip.replace(16, 4, m_addresses[dst]);
        put16(ip, 10, checksum(ip));
    } else {
        ip[0] = 0x60;
        put16(ip, 4, tcpSize);
        ip[6] = 6;
        ip[7] = 64;
        ip.replace(8, 16, m_addresses[src]);
        ip.replace(24, 16, m_addresses[dst]);
    }

    QByteArray record(16, '\0');
    put32(record, 0, static_cast<quint32>(timestampUsec / 1000000));
    put32(record, 4, static_cast<quint32>(timestampUsec % 1000000));
    put32(record, 8, static_cast<quint32>(ipSize + tcpSize));
    put32(record, 12, static_cast<quint32>(ipSize + tcpSize));
    record += ip;
    record += tcp;
    if (!append(record))
        return false;
    ++m_records;
    m_sequence[src] += static_cast<quint32>(data.size()) + ((flags & 0x02) != 0);
    return true;
}

bool Recorder::append(const QByteArray &data) {
    if (m_file->write(data) != data.size())
        return fail(m_file->errorString());
    return true;
}

bool Recorder::stop() {
    if (!m_file)
        return true;
    if (!m_file->commit())
        return fail(m_file->errorString());
    m_file.reset();
    m_lock.reset();
    return true;
}

bool Recorder::fail(const QString &error) {
    m_error = error;
    m_file.reset();
    m_lock.reset();
    return false;
}

QJsonObject Recorder::status() const {
    QJsonObject status{{"recording", active()}, {"path", m_path},
                       {"bytes", m_bytes}, {"records", m_records}};
    if (!m_error.isEmpty())
        status["last_error"] = m_error;
    return status;
}

} // namespace core::pcap
