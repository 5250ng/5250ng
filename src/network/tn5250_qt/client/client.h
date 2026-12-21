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

#include "core/codepage.h"
#include "sign_on_options.h"
#include "network/tn5250_qt/telnet/commands.h"
#include "network/tn5250_qt/telnet/options.h"
#include "network/tn5250_qt/telnet/stream_reader.h"
#include <QByteArray>
#include <QObject>
#include <QSet>
#include <QString>
#include <QThread>
#include <QTimer>
#include <QtNetwork/QAbstractSocket>
#include <QtNetwork/QTcpSocket>
#include "core/pcap_recorder.h"
#include <memory>
#include <vector>

#ifdef HAVE_QT6_SSL
// moc registers the onSslErrors slot parameter (QList<QSslError>) in the
// metatype system, which requires the complete type, not a forward
// declaration.
#include <QtNetwork/QSslError>
#endif

// Forward declarations for optional SSL support
class QSslSocket;
#ifndef HAVE_QT6_SSL
class QSslError;
#endif

// Forward-declared in the global namespace so the friend declaration below
// names the test class defined at file scope in tests/unit/test_telnet_subnegotiation.cpp,
// not a nested ::tn5250::client::TestTelnetSubnegotiation.
class TestTelnetSubnegotiation;

namespace tn5250::client {

class TN5250Client : public QObject {
    Q_OBJECT

    friend class ::TestTelnetSubnegotiation;

  public:
    enum class ConnectionState {
        Disconnected,
        Connecting,
        Negotiating,
        Connected,
        Error
    };

    explicit TN5250Client(QObject *parent = nullptr);
    ~TN5250Client();

    // Connection management
    void connectToHost(const QString &hostname, quint16 port, bool useTLS = false);
    void disconnectFromHost();
    bool isConnected() const;
    ConnectionState state() const { return m_state; }

    QJsonObject startPcapRecording(const QString &path);
    QJsonObject stopPcapRecording();
    QJsonObject pcapStatus() const { return m_pcap.status(); }

    // Data transmission
    void sendData(const QByteArray &data);
    void sendRawData(const QByteArray &data);
    void sendGDS(uint8_t flagsHi, uint8_t opcode, const QByteArray &payload);

    // Configuration
    void setDeviceName(const QString &deviceName);
    QString deviceName() const { return m_deviceName; }

    // Terminal type sent in TERMINAL_TYPE negotiation (e.g. "IBM-3179-2")
    void setTerminalType(const QString &type) { m_terminalType = type; }
    QString terminalType() const { return m_terminalType; }
    bool isPrinterTerminal() const {
        return m_terminalType == QStringLiteral("IBM-3812-1") ||
               m_terminalType == QStringLiteral("IBM-5553-B01");
    }
    void setPrinterIgcFeature(const QByteArray &feature) { m_printerIgcFeature = feature; }
    void setAssociatedPrinter(const QString &name) { m_associatedPrinter = name; }

    // Credentials for IBMRSEED password encryption (RFC 4777)
    void setCredentials(const QString &username, const QString &password);
    void setSignOnOptions(const SignOnOptions &options) { m_signOnOptions = options; }
    QString username() const { return m_username; }
    QString password() const { return m_password; }

    // EBCDIC code page for this session (used in NEW_ENVIRON and password encryption)
    void setCodePage(core::CodePage::ID cp) { m_codePage = cp; }
    core::CodePage::ID codePage() const { return m_codePage; }

    // When true, SSL/TLS certificate validation errors (self-signed, expired,
    // hostname mismatch, untrusted chain) are ignored for this session. When
    // false (default), any SSL error aborts the connection before data flows.
    void setAllowInvalidCertificates(bool allow) { m_allowInvalidCertificates = allow; }
    bool allowInvalidCertificates() const { return m_allowInvalidCertificates; }

    // How long the TCP connection plus TLS handshake may take (default 30 s).
    // The TCP/TLS setup and the Telnet negotiation each get this deadline.
    void setConnectTimeout(int ms) { m_connectTimeoutMs = ms; }
    int connectTimeout() const { return m_connectTimeoutMs; }

    // Interval between IAC NOP keep-alives once connected; 0 disables them.
    void setKeepaliveInterval(int ms) { m_keepaliveIntervalMs = ms; }
    int keepaliveInterval() const { return m_keepaliveIntervalMs; }

    // Extra trusted CA certificate file (PEM or DER) for TLS, added to the
    // system CA store.
    void setTlsCaCertificateFile(const QString &path) { m_tlsCaCertificateFile = path; }
    QString tlsCaCertificateFile() const { return m_tlsCaCertificateFile; }

    // Client certificate for TLS. An empty key path reads the private key
    // from the certificate file (combined PEM).
    void setTlsClientCertificate(const QString &certPath, const QString &keyPath) {
        m_tlsClientCertificateFile = certPath;
        m_tlsClientKeyFile = keyPath;
    }
    QString tlsClientCertificateFile() const { return m_tlsClientCertificateFile; }
    QString tlsClientKeyFile() const { return m_tlsClientKeyFile; }

  signals:
    void connected();
    void disconnected();
    void dataReceived(const QByteArray &data);
    void tlsDetailsReceived(const QString &details);
    void deviceNameRequested(const QString &name);
    void deviceConfirmed(const QString &name, const QString &system);
    void applicationBytesQueued(qsizetype bytes);
    void pcapStatusChanged(const QJsonObject &status);
    void pcapWriteFailed(const QString &path, const QString &error);
    void errorOccurred(const QString &error);
    void stateChanged(ConnectionState state);

  private slots:
    void onSocketConnected();
    void onSocketDisconnected();
    void onSocketReadyRead();
    void onSocketError(QAbstractSocket::SocketError error);
    void onConnectTimeout();
#ifdef HAVE_QT6_SSL
    void onSslErrors(const QList<QSslError> &errors);
#endif

  private:
    // Bound a printer application batch independently of the SCS job size.
    static constexpr qsizetype maxReceiveBytes = 4 * 1024 * 1024;
    static constexpr qint64 printerSocketReadBufferBytes = 64 * 1024;

    // State management
    void setState(ConnectionState newState);

    // Telnet negotiation
    void processTelnetData(const QByteArray &data);
    void flushRecord();
    qint64 writeSocket(const QByteArray &data, bool negotiation = false, QByteArrayView captureData = {});
    void captureTraffic(bool inbound, QByteArrayView data);
    void rememberNegotiation(bool inbound, QByteArrayView data);
    void reportPcapError();

    struct CapturedChunk {
        bool inbound;
        QByteArray data;
        qint64 timestamp;
    };
    core::pcap::Recorder m_pcap;
    QVector<CapturedChunk> m_negotiationCapture;
    qsizetype m_negotiationCaptureSize = 0;
    qint64 m_lastReadTimestamp = 0;
    void sendTelnetCommand(telnet::TelnetCommand cmd, telnet::TelnetOption opt);
    // Agree to the server's WILL (reply DO) or DO (reply WILL) and record
    // the option as enabled, so a repeat is not acknowledged again
    void acceptOption(telnet::TelnetCommand reply, telnet::TelnetOption opt);
    void handleTelnetCommand(uint8_t cmd, uint8_t opt);
    void handleSubnegotiation(telnet::TelnetOption opt, const QByteArray &data);

    // TN5250 handshake
    void performHandshake();
    void sendDeviceName();
    void sendNewEnviron(bool includeUser, bool deviceNameOnly, const QByteArray &ticket = {});
    void requestKerberosTicket();
    void processHandshakeData(const QByteArray &data);
    bool processStartupResponse(const QByteArray &record);
    void checkHandshakeComplete();

    // TLS (implicit, from the first byte; telnet START_TLS is refused)
    // Load the configured CA / client certificate files into the TLS socket.
    // Returns false with a user-facing message when a file can't be used.
    bool applyTlsFiles(QString *error);

    bool m_allowInvalidCertificates = false;
#ifdef HAVE_QT6_SSL
    bool m_ignoredTlsErrors = false;
#endif
    int m_connectTimeoutMs = 30000;
    int m_keepaliveIntervalMs = 30000;
    QString m_tlsCaCertificateFile;
    QString m_tlsClientCertificateFile;
    QString m_tlsClientKeyFile;
    QAbstractSocket *m_socket;
#ifdef HAVE_QT6_SSL
    QSslSocket *m_sslSocket;
#else
    void *m_sslSocket; // Placeholder when SSL not available
#endif
    QTcpSocket *m_tcpSocket;
    bool m_useTLS;
    bool m_tlsStarted;

    ConnectionState m_state;
    QString m_hostname;
    quint16 m_port;
    QString m_deviceName;
    bool m_deviceNameSent = false; // Track if we already sent DEVNAME
    int m_deviceNameRetries = 0;
    // Options enabled on the server side (it WILL) and on ours (we WILL)
    QSet<uint8_t> m_optionsHim;
    QSet<uint8_t> m_optionsUs;
    QString m_terminalType = QStringLiteral("IBM-3179-2");
    QByteArray m_printerIgcFeature;
    QString m_associatedPrinter;
    QString m_username;
    QString m_password;
    core::CodePage::ID m_codePage = core::CodePage::ID::CP037;

    // IBMRSEED state (RFC 4777)
    QByteArray m_serverSeed;  // 8-byte seed from server's NEW_ENVIRON SEND
    SignOnOptions m_signOnOptions;
    bool m_kerberosRequestPending = false;
    bool m_kerberosTicketSent = false;

    telnet::StreamReader m_telnetReader;
    // Application bytes of the current record, held until IAC EOR once EOR
    // is negotiated so each record reaches the decoder whole.
    QByteArray m_recordBuffer;
    std::vector<std::size_t> m_recordNops;

    bool m_handshakeComplete;
    QByteArray m_handshakeBuffer;
    bool m_binaryNegotiated;
    bool m_eorNegotiated;
    bool m_terminalTypeSent;

    // Keep-alive heartbeat
    QTimer *m_heartbeatTimer = nullptr;
    void startHeartbeat();
    void stopHeartbeat();
    void sendHeartbeat();

    // Connect timeout: owned QTimer so each connect attempt can arm it and
    // any later successful connect, user-initiated disconnect, or subsequent
    // connectToHost() cancels it. A fire-and-forget QTimer::singleShot would
    // leave stale timers live across reconnects and could abort an unrelated
    // later attempt that happens to be in the Connecting state.
    QTimer *m_connectTimeoutTimer = nullptr;
    void armConnectTimeout();
};

} // namespace tn5250::client
