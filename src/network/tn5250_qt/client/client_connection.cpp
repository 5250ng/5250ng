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
#include "kerberos.h"
#include "logger/logger.h"
#include <QHostAddress>
#include <QString>
#include <QTimer>

#ifdef HAVE_QT6_SSL
#include <QtNetwork/QSslSocket>
#endif

namespace tn5250::client {

using telnet::TelnetOption;

TN5250Client::TN5250Client(QObject *parent) : QObject(parent), m_socket(nullptr), m_sslSocket(nullptr), m_tcpSocket(nullptr), m_useTLS(false), m_tlsStarted(false), m_state(ConnectionState::Disconnected), m_port(23), m_deviceName("IBM-3179-2"), m_handshakeComplete(false), m_binaryNegotiated(false), m_eorNegotiated(false), m_terminalTypeSent(false) {}

TN5250Client::~TN5250Client() { disconnectFromHost(); }

void TN5250Client::connectToHost(const QString &hostname, quint16 port, bool useTLS) {
    if (m_state != ConnectionState::Disconnected) {
        logger::Logger::instance()->warning(
            "[TN5250->Client]: Already connected or connecting"
        );
        return;
    }

    if (m_signOnOptions.kerberos && !isPrinterTerminal()) {
        QString error;
        if (!kerberosAvailable())
            error = tr("Kerberos sign-on is unavailable in this build.");
        else if (!useTLS || m_allowInvalidCertificates)
            error = tr("Kerberos sign-on requires TLS with certificate verification enabled.");
        else if (QHostAddress().setAddress(hostname))
            error = tr("Enter the IBM i hostname registered for Kerberos sign-on.");
        if (!error.isEmpty()) {
            setState(ConnectionState::Error);
            emit errorOccurred(error);
            return;
        }
    }

    m_hostname = hostname;
    m_port = port;
    m_useTLS = useTLS;
    m_tlsStarted = false;
#ifdef HAVE_QT6_SSL
    m_ignoredTlsErrors = false;
#endif
    m_handshakeComplete = false;
    m_binaryNegotiated = false;
    m_eorNegotiated = false;
    m_terminalTypeSent = false;
    m_deviceNameSent = false;
    m_deviceNameRetries = 0;
    m_kerberosRequestPending = false;
    m_kerberosTicketSent = false;
    m_optionsHim.clear();
    m_optionsUs.clear();
    m_telnetReader.reset();
    m_recordBuffer.clear();
    m_recordNops.clear();
    m_handshakeBuffer.clear();
    m_negotiationCapture.clear();
    m_negotiationCaptureSize = 0;
    m_lastReadTimestamp = 0;

    setState(ConnectionState::Connecting);

#ifdef HAVE_QT6_SSL
    if (useTLS) {
        m_sslSocket = new QSslSocket(this);
        m_socket = m_sslSocket;
        m_socket->setReadBufferSize(isPrinterTerminal() ? printerSocketReadBufferBytes : maxReceiveBytes);

        connect(m_sslSocket, &QSslSocket::connected, this, &TN5250Client::onSocketConnected);
        // QSslSocket emits connected() at TCP establishment, before the TLS
        // handshake; onSocketConnected early-returns there because
        // isEncrypted() is still false. encrypted() is the actual
        // "link ready" event for implicit TLS — route it to the same
        // handler, which then enters Negotiating and performs the telnet
        // handshake.
        connect(m_sslSocket, &QSslSocket::encrypted, this, &TN5250Client::onSocketConnected);
        connect(m_sslSocket, &QSslSocket::disconnected, this, &TN5250Client::onSocketDisconnected);
        connect(m_sslSocket, &QSslSocket::readyRead, this, &TN5250Client::onSocketReadyRead);
        connect(
            m_sslSocket,
            QOverload<QAbstractSocket::SocketError>::of(&QSslSocket::errorOccurred),
            this, &TN5250Client::onSocketError
        );
#ifdef HAVE_QT6_SSL
        connect(m_sslSocket, &QSslSocket::sslErrors, this, &TN5250Client::onSslErrors);
#endif

        QString tlsError;
        if (!applyTlsFiles(&tlsError)) {
            logger::Logger::instance()->error(
                QString("[TN5250->Client]: %1").arg(tlsError));
            m_sslSocket->deleteLater();
            m_sslSocket = nullptr;
            m_socket = nullptr;
            setState(ConnectionState::Error);
            emit errorOccurred(tlsError);
            return;
        }

        armConnectTimeout();
        m_sslSocket->connectToHostEncrypted(hostname, port);
    } else {
#else
    if (useTLS) {
        QString errorMsg =
            "TLS/SSL support is not available. "
            "Please install Qt6 SSL libraries (libqt6network6, libssl-dev) "
            "and rebuild the application.";
        logger::Logger::instance()->error(
            "[TN5250->Client]: TLS requested but SSL support not available"
        );
        emit errorOccurred(errorMsg);
        return;
    } else {
#endif
        m_tcpSocket = new QTcpSocket(this);
        m_socket = m_tcpSocket;
        m_socket->setReadBufferSize(isPrinterTerminal() ? printerSocketReadBufferBytes : maxReceiveBytes);

        connect(m_tcpSocket, &QTcpSocket::connected, this, &TN5250Client::onSocketConnected);
        connect(m_tcpSocket, &QTcpSocket::disconnected, this, &TN5250Client::onSocketDisconnected);
        connect(m_tcpSocket, &QTcpSocket::readyRead, this, &TN5250Client::onSocketReadyRead);
        connect(
            m_tcpSocket,
            QOverload<QAbstractSocket::SocketError>::of(&QTcpSocket::errorOccurred),
            this, &TN5250Client::onSocketError
        );

        armConnectTimeout();
        m_tcpSocket->connectToHost(hostname, port);
    }
}

void TN5250Client::armConnectTimeout() {
    if (!m_connectTimeoutTimer) {
        m_connectTimeoutTimer = new QTimer(this);
        m_connectTimeoutTimer->setSingleShot(true);
        connect(m_connectTimeoutTimer, &QTimer::timeout,
                this, &TN5250Client::onConnectTimeout);
    }
    m_connectTimeoutTimer->start(m_connectTimeoutMs);
}

void TN5250Client::onConnectTimeout() {
    QString error;
    if (m_state == ConnectionState::Negotiating) {
        if (m_kerberosRequestPending)
            error = tr("Timed out waiting for the Kerberos service ticket.");
        else if (m_signOnOptions.kerberos && !m_kerberosTicketSent && !isPrinterTerminal())
            error = tr("The IBM i host did not request Kerberos sign-on before the connection timed out.");
        else
            error = QStringLiteral("Telnet negotiation timed out");
    } else if (m_state == ConnectionState::Connecting) {
        error = m_useTLS ? QStringLiteral("TLS handshake timed out")
                         : QStringLiteral("Connection timed out");
    } else {
        return;
    }

    logger::Logger::instance()->error(
        QString("[TN5250->Client]: %1 after %2 ms").arg(error).arg(m_connectTimeoutMs));
    disconnectFromHost();
    emit errorOccurred(error);
}

void TN5250Client::disconnectFromHost() {
    stopHeartbeat();

    if (m_connectTimeoutTimer) {
        m_connectTimeoutTimer->stop();
    }

    if (m_socket) {
        // Abort instead of blocking - avoids freezing the thread for up to 3s
        m_socket->abort();
    }

#ifdef HAVE_QT6_SSL
    if (m_sslSocket) {
        static_cast<QSslSocket *>(m_sslSocket)->deleteLater();
        m_sslSocket = nullptr;
    }
#endif

    if (m_tcpSocket) {
        m_tcpSocket->deleteLater();
        m_tcpSocket = nullptr;
    }

    m_socket = nullptr;
    setState(ConnectionState::Disconnected);
}

bool TN5250Client::isConnected() const {
    return m_state == ConnectionState::Connected && m_socket &&
           m_socket->state() == QAbstractSocket::ConnectedState;
}

void TN5250Client::setDeviceName(const QString &deviceName) {
    m_deviceName = deviceName;
}

void TN5250Client::setCredentials(const QString &username, const QString &password) {
    m_username = username;
    m_password = password;
}

void TN5250Client::setState(ConnectionState newState) {
    if (m_state != newState) {
        if (m_connectTimeoutTimer &&
            newState != ConnectionState::Connecting && newState != ConnectionState::Negotiating)
            m_connectTimeoutTimer->stop();
        m_state = newState;
        if (newState == ConnectionState::Disconnected || newState == ConnectionState::Error) {
            stopPcapRecording();
            m_negotiationCapture.clear();
        }
        emit stateChanged(newState);
    }
}

} // namespace tn5250::client
