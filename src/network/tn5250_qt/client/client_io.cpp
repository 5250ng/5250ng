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

#include "client.h"

#include <chrono>
#include "logger/logger.h"

#ifdef HAVE_QT6_SSL
#include <QCryptographicHash>
#include <QtNetwork/QSslCertificate>
#include <QtNetwork/QSslCipher>
#include <QtNetwork/QSslError>
#include <QtNetwork/QSslSocket>
#endif

#include <QTimer>

namespace tn5250::client {

#ifdef HAVE_QT6_SSL
static QString negotiatedTlsDetails(const QSslSocket *socket, bool ignoredErrors) {
    const auto cipher = socket->sessionCipher();
    QString protocol;
    switch (socket->sessionProtocol()) {
    case QSsl::TlsV1_2: protocol = QStringLiteral("TLS 1.2"); break;
    case QSsl::TlsV1_3: protocol = QStringLiteral("TLS 1.3"); break;
    default: protocol = cipher.protocolString(); break;
    }

    const auto certificate = socket->peerCertificate();
    const QString validation = ignoredErrors ? QStringLiteral("Certificate errors were ignored")
                                               : QStringLiteral("Certificate verified");
    QString details = QStringLiteral("Protocol %1\nCipher %2").arg(protocol, cipher.name());
    if (certificate.isNull())
        return details + QStringLiteral("\n\nNo peer certificate available");
    return details + QStringLiteral(
        "\n\n%1\nSubject %2\nIssuer %3\nValid from %4\nValid until %5\nSHA-256 %6")
        .arg(validation,
             certificate.subjectDisplayName(),
             certificate.issuerDisplayName(),
             certificate.effectiveDate().toUTC().toString(Qt::ISODate),
             certificate.expiryDate().toUTC().toString(Qt::ISODate),
             QString::fromLatin1(certificate.digest(QCryptographicHash::Sha256).toHex(':')));
}
#endif

void TN5250Client::onSocketConnected() {
    logger::Logger::instance()->debug("[TN5250->Client]: Socket connected");

#ifdef HAVE_QT6_SSL
    if (m_useTLS && m_sslSocket) {
        if (!m_sslSocket->isEncrypted()) {
            // TLS handshake in progress.
            return;
        }
        logger::Logger::instance()->debug("[TN5250->Client]: TLS connection established");
        m_tlsStarted = true;
        emit tlsDetailsReceived(negotiatedTlsDetails(m_sslSocket, m_ignoredTlsErrors));
    }
#endif

    // Give the Telnet negotiation its own deadline after TCP or TLS is ready.
    armConnectTimeout();
    setState(ConnectionState::Negotiating);
    if (m_state == ConnectionState::Negotiating)
        performHandshake();
}

void TN5250Client::onSocketDisconnected() {
    logger::Logger::instance()->debug("[TN5250->Client]: Socket disconnected");
    stopHeartbeat();
    setState(ConnectionState::Disconnected);
    emit disconnected();
}

void TN5250Client::onSocketReadyRead() {
    if (!m_socket) {
        return;
    }

    QByteArray data = m_socket->readAll();
    logger::Logger::instance()->debug(
        QString("[TN5250->Client]: Socket readyRead - received %1 raw bytes")
            .arg(data.size())
    );
    captureTraffic(true, data);
    processTelnetData(data);
}

namespace {

constexpr qsizetype maxPreludeBytes = 1024 * 1024;
constexpr qsizetype maxPreludeChunks = 4096;

qint64 captureTimestamp() {
    using namespace std::chrono;
    return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
}

} // namespace

qint64 TN5250Client::writeSocket(const QByteArray &data, bool negotiation, QByteArrayView captureData) {
    Q_ASSERT(captureData.isEmpty() || captureData.size() == data.size());
    const qint64 queued = m_socket->write(data);
    if (queued > 0) {
        const auto accepted = (captureData.isEmpty() ? QByteArrayView(data) : captureData).first(queued);
        if (negotiation)
            rememberNegotiation(false, accepted);
        captureTraffic(false, accepted);
    }
    return queued;
}

void TN5250Client::rememberNegotiation(bool inbound, QByteArrayView data) {
    if (isPrinterTerminal() || m_negotiationCaptureSize > maxPreludeBytes)
        return;
    if (data.size() > maxPreludeBytes - m_negotiationCaptureSize
        || m_negotiationCapture.size() == maxPreludeChunks) {
        m_negotiationCaptureSize = maxPreludeBytes + 1;
        m_negotiationCapture.clear();
        return;
    }
    m_negotiationCapture.append({inbound, data.toByteArray(),
                                 inbound ? m_lastReadTimestamp : captureTimestamp()});
    m_negotiationCaptureSize += data.size();
}

void TN5250Client::captureTraffic(bool inbound, QByteArrayView data) {
    const qint64 timestamp = captureTimestamp();
    if (inbound)
        m_lastReadTimestamp = timestamp;
    if (m_pcap.active() && !m_pcap.write(inbound, data, timestamp))
        reportPcapError();
}

QJsonObject TN5250Client::startPcapRecording(const QString &path) {
    auto error = [](const QString &message) { return QJsonObject{{"error", message}}; };
    if (!isConnected() || isPrinterTerminal())
        return error(QStringLiteral("PCAP recording requires a connected live display session."));
    if (m_pcap.active())
        return error(QStringLiteral("This session is already recording to PCAP."));
    if (path.trimmed().isEmpty())
        return error(QStringLiteral("Missing required parameter: path"));
    if (m_negotiationCaptureSize > maxPreludeBytes || m_recordBuffer.size() > maxPreludeBytes
        || m_telnetReader.pendingSubnegotiationBytes() > maxPreludeBytes)
        return error(QStringLiteral("The capture prelude exceeded its memory limit."));

    const qint64 firstTimestamp = !m_negotiationCapture.isEmpty()
        ? m_negotiationCapture.first().timestamp
        : (m_lastReadTimestamp ? m_lastReadTimestamp : captureTimestamp());
    if (!m_pcap.start(path, {m_socket->localAddress(), m_socket->localPort()},
                      {m_socket->peerAddress(), m_socket->peerPort()}, firstTimestamp))
        return error(m_pcap.error());

    for (const auto &chunk : std::as_const(m_negotiationCapture)) {
        if (!m_pcap.write(chunk.inbound, chunk.data, chunk.timestamp))
            return error(m_pcap.error());
    }
    // A read can end in the middle of a Telnet command or display record.
    // Seed only that unfinished prefix, leaving earlier screens out of the file.
    QByteArray pending = m_recordBuffer;
    pending.replace(QByteArray(1, char(0xFF)), QByteArray(2, char(0xFF)));
    pending += m_telnetReader.pendingWireBytes();
    if (!m_pcap.write(true, pending, m_lastReadTimestamp))
        return error(m_pcap.error());
    emit pcapStatusChanged(m_pcap.status());
    return m_pcap.status();
}

QJsonObject TN5250Client::stopPcapRecording() {
    if (!m_pcap.active())
        return m_pcap.status();
    if (!m_pcap.stop()) {
        reportPcapError();
        return QJsonObject{{"error", m_pcap.error()}, {"path", m_pcap.status().value("path")}};
    }
    emit pcapStatusChanged(m_pcap.status());
    return m_pcap.status();
}

void TN5250Client::reportPcapError() {
    const auto status = m_pcap.status();
    emit pcapStatusChanged(status);
    emit pcapWriteFailed(status.value("path").toString(), m_pcap.error());
}

void TN5250Client::onSocketError(QAbstractSocket::SocketError /*error*/) {
    QString errorString = m_socket ? m_socket->errorString() : "Unknown error";
    logger::Logger::instance()->error(
        QString("[TN5250->Client]: Socket error: %1").arg(errorString)
    );
    setState(ConnectionState::Error);
    emit errorOccurred(errorString);
}

#ifdef HAVE_QT6_SSL
void TN5250Client::onSslErrors(const QList<QSslError> &errors) {
    QStringList errorStrings;
    for (const QSslError &err : errors) {
        errorStrings << err.errorString();
        logger::Logger::instance()->warning(
            QString("[TN5250->Client]: SSL error: %1").arg(err.errorString()));
    }

    if (!m_allowInvalidCertificates) {
        const QString combined = errorStrings.join("; ");
        logger::Logger::instance()->error(
            QString("[TN5250->Client]: TLS certificate validation failed: %1").arg(combined));
        setState(ConnectionState::Error);
        emit errorOccurred(QString("TLS certificate validation failed: %1").arg(combined));
        if (m_sslSocket) {
            static_cast<QSslSocket *>(m_sslSocket)->abort();
        }
        return;
    }

    logger::Logger::instance()->warning(
        "[TN5250->Client]: Ignoring SSL errors (allowInvalidCertificates=true)");
    if (m_sslSocket) {
        m_ignoredTlsErrors = true;
        m_sslSocket->ignoreSslErrors();
    }
}
#endif

} // namespace tn5250::client
