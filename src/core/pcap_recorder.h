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

#include <QHostAddress>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <memory>

namespace core::pcap {

struct Endpoint {
    QHostAddress address;
    quint16 port;
};

// Encapsulates a plaintext stream in synthetic TCP/IP packets with the real
// endpoints. Must be used on the socket thread.
class Recorder {
  public:
    bool start(const QString &path, const Endpoint &client, const Endpoint &server,
               qint64 timestampUsec);
    bool write(bool inbound, QByteArrayView data, qint64 timestampUsec);
    bool stop();
    bool active() const { return bool(m_file); }
    QJsonObject status() const;
    QString error() const { return m_error; }

  private:
    bool packet(bool inbound, quint8 flags, QByteArrayView data, qint64 timestampUsec);
    bool append(const QByteArray &data);
    bool fail(const QString &error);

    std::unique_ptr<QLockFile> m_lock;
    std::unique_ptr<QSaveFile> m_file;
    QByteArray m_addresses[2];
    quint16 m_ports[2] = {};
    quint32 m_sequence[2] = {};
    QString m_path;
    QString m_error;
    qint64 m_bytes = 0;
    qint64 m_records = 0;
};

} // namespace core::pcap
