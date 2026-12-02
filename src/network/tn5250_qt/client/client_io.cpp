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
    processTelnetData(data);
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
