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
#include "ibmrseed.h"
#include "kerberos.h"
#include "logger/logger.h"

#include <QRegularExpression>
#include <QFutureWatcher>
#include <QPointer>
#include <QtConcurrentRun>
#include <algorithm>

namespace tn5250::client {

using telnet::TelnetCommand;
using telnet::TelnetOption;

void TN5250Client::performHandshake() {
    logger::Logger::instance()->debug("[TN5250->Client]: Starting TN5250 handshake");

    // Request binary mode from server
    sendTelnetCommand(TelnetCommand::DO, TelnetOption::TRANSMIT_BINARY);

    // Offer binary mode to server
    sendTelnetCommand(TelnetCommand::WILL, TelnetOption::TRANSMIT_BINARY);

    // Request EOR (End of Record) from server
    sendTelnetCommand(TelnetCommand::DO, TelnetOption::END_OF_RECORD);

    // Offer EOR to server
    sendTelnetCommand(TelnetCommand::WILL, TelnetOption::END_OF_RECORD);

    // Note: Some servers may not send explicit BINARY responses, so we'll
    // consider binary negotiated when we receive server responses or data
    // Device name will be sent when server requests it via TERMINAL_TYPE
    // subnegotiation
}

void TN5250Client::sendDeviceName() {
    // TN5250 TERMINAL_TYPE negotiation
    // Format: IAC SB TERMINAL_TYPE IS <terminal_type> IAC SE
    // IS = 0 (we're sending our terminal type)
    // Note: m_terminalType is the terminal MODEL (e.g. "IBM-3179-2"),
    //       m_deviceName is the virtual device NAME sent via NEW_ENVIRON DEVNAME.
    QByteArray negotiation;
    negotiation.append(static_cast<uint8_t>(TelnetCommand::IAC));
    negotiation.append(static_cast<uint8_t>(TelnetCommand::SB));
    negotiation.append(static_cast<uint8_t>(TelnetOption::TERMINAL_TYPE));
    negotiation.append(static_cast<uint8_t>(0)); // IS = 0
    negotiation.append(m_terminalType.toUtf8());
    negotiation.append(static_cast<uint8_t>(TelnetCommand::IAC));
    negotiation.append(static_cast<uint8_t>(TelnetCommand::SE));

    if (m_socket) {
        writeSocket(negotiation, true);
        m_terminalTypeSent = true;
        logger::Logger::instance()->debug(
            QString("[TN5250->Client]: Sent terminal type: %1").arg(m_terminalType)
        );

        // If binary wasn't explicitly negotiated via responses, assume it's
        // negotiated since we've sent DO BINARY and WILL BINARY, and server
        // accepted TERMINAL_TYPE
        if (!m_binaryNegotiated) {
            logger::Logger::instance()->debug("[TN5250->Client]: Assuming binary mode "
                                              "negotiated (no explicit response)");
            m_binaryNegotiated = true;
        }

        checkHandshakeComplete();
    }
}

namespace {

bool isAsciiValue(const QString &value, qsizetype limit) {
    return !value.isEmpty() && value.size() <= limit &&
        std::all_of(value.cbegin(), value.cend(), [](QChar character) {
            return character.unicode() >= 0x20 && character.unicode() <= 0x7E;
        });
}

} // namespace

void TN5250Client::requestKerberosTicket() {
    if (!m_socket || m_kerberosRequestPending)
        return;
    m_kerberosRequestPending = true;
    const QPointer<QAbstractSocket> socket(m_socket);
    auto *request = new QFutureWatcher<QByteArray>(m_socket);
    connect(request, &QFutureWatcher<QByteArray>::finished, this, [this, request, socket] {
        const QByteArray ticket = request->result();
        request->deleteLater();
        if (!socket || socket != m_socket || socket->state() != QAbstractSocket::ConnectedState)
            return;
        m_kerberosRequestPending = false;
        if (ticket.isEmpty()) {
            disconnectFromHost();
            emit errorOccurred(tr("Kerberos could not obtain a service ticket for this IBM i host. "
                                  "Check your sign-in, ticket cache, and the host's Kerberos registration."));
            return;
        }
        sendNewEnviron(false, false, ticket);
        if (m_kerberosTicketSent)
            checkHandshakeComplete();
    });
    request->setFuture(QtConcurrent::run([hostname = m_hostname] { return kerberosServiceTicket(hostname); }));
}

void TN5250Client::sendNewEnviron(bool includeUser, bool deviceNameOnly, const QByteArray &ticket) {
    if (!m_socket)
        return;

    // IBM's collision response requests DEVNAME alone (RFC 4777 §7).
    // Only that narrow request tries another suffix. A subsequent general
    // SEND can ask for more variables for the same selected workstation.
    constexpr int maxDeviceRetries = 99;
    auto deviceNameForAttempt = [&] {
        if (m_deviceNameRetries > maxDeviceRetries)
            return QString(); // Let the server allocate a name.
        if (m_deviceNameRetries == 0)
            return m_deviceName;
        const QString suffix = QString::number(m_deviceNameRetries);
        return m_deviceName.left(10 - suffix.size()) + suffix;
    };
    QString requestedDevice = deviceNameForAttempt();
    if (deviceNameOnly && m_deviceNameSent && !m_deviceName.isEmpty()) {
        m_kerberosTicketSent = false;
        do {
            m_deviceNameRetries = qMin(m_deviceNameRetries + 1, maxDeviceRetries + 1);
            requestedDevice = deviceNameForAttempt();
        } while (requestedDevice == m_deviceName);
    }

    QByteArray negotiation;
    negotiation.append(static_cast<uint8_t>(TelnetCommand::IAC));
    negotiation.append(static_cast<uint8_t>(TelnetCommand::SB));
    negotiation.append(static_cast<uint8_t>(TelnetOption::NEW_ENVIRON));
    negotiation.append(char(0)); // IS
    auto append = [&](const char *name, const QByteArray &value, bool wellKnown = false) {
        negotiation.append(wellKnown ? char(0) : char(3)); // VAR or USERVAR
        negotiation.append(name);
        negotiation.append(char(1)); // VALUE
        negotiation.append(IBMRSeed::escapeNewEnviron(value));
    };

    bool encrypted = false;
    qsizetype ticketStart = 0;
    qsizetype ticketEnd = 0;
    if (deviceNameOnly) {
        append("DEVNAME", requestedDevice.toUtf8());
    } else if (isPrinterTerminal()) {
        append("DEVNAME", requestedDevice.toUtf8());
        append("IBMSENDCONFREC", QByteArrayLiteral("YES"));
        append("IBMTRANSFORM", QByteArrayLiteral("0")); // Receive SCS rather than device-specific data.
        if (!m_printerIgcFeature.isEmpty())
            append("IBMIGCFEAT", m_printerIgcFeature);
    } else {
        const QString user = m_username.toUpper();
        const bool validUser = !m_signOnOptions.kerberos && includeUser && isAsciiValue(user, 10)
            && !user.contains(QLatin1Char(' '));
        if (validUser)
            append("USER", user.toLatin1(), true);
        append("DEVNAME", requestedDevice.toUtf8());
        if (!m_associatedPrinter.isEmpty())
            append("IBMASSOCPRT", m_associatedPrinter.toLatin1());

        if (validUser && !m_password.isEmpty() && m_serverSeed.size() == 8) {
            const QByteArray clientSeed = IBMRSeed::generateClientSeed();
            const auto substitute = IBMRSeed::substitutePassword(m_signOnOptions.passwordSubstitute,
                user, m_password, m_serverSeed, clientSeed, core::CodePage(m_codePage));
            if (!substitute.isEmpty()) {
                append("IBMRSEED", clientSeed);
                append("IBMSUBSPW", substitute);
                encrypted = true;
            }
        }
        if (!encrypted && !m_signOnOptions.kerberos) {
            append("IBMRSEED", {});
            if (includeUser && m_serverSeed.size() == 8)
                LOG_WARNING("[TN5250->Client]: Password substitute unavailable; continuing with manual sign-on");
        }

        const auto startupValue = [&](const char *name, const QString &configured) {
            const auto nameValue = configured.trimmed();
            if (isAsciiValue(nameValue, 10))
                append(name, nameValue.toLatin1().toUpper());
        };
        startupValue("IBMCURLIB", m_signOnOptions.currentLibrary);
        startupValue("IBMIMENU", m_signOnOptions.initialMenu);
        startupValue("IBMPROGRAM", m_signOnOptions.initialProgram);
        append("IBMSUBSVAR", {});

        const auto configuredKeyboard = m_signOnOptions.keyboardType.trimmed().toUpper();
        const bool validKeyboard = configuredKeyboard.size() == 3 &&
            std::all_of(configuredKeyboard.cbegin(), configuredKeyboard.cend(), [](QChar character) {
                const auto ch = character.unicode();
                return (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
            });
        const auto keyboard = validKeyboard ? configuredKeyboard : core::CodePage::keyboardType(m_codePage);
        append("KBDTYPE", keyboard.toLatin1());
        append("CODEPAGE", QByteArray::number(static_cast<int>(m_codePage)));
        append("CHARSET", QByteArray::number(core::CodePage::characterSet(m_codePage)));
        // Request the actual device and system names (RFC 4777 §10).
        append("IBMSENDCONFREC", QByteArrayLiteral("YES"));
        if (!ticket.isEmpty()) {
            negotiation.append(char(3)); // USERVAR
            negotiation.append("IBMTICKET");
            negotiation.append(char(1)); // VALUE
            ticketStart = negotiation.size();
            negotiation.append(IBMRSeed::escapeNewEnviron(ticket));
            ticketEnd = negotiation.size();
        }
    }

    negotiation.append(static_cast<uint8_t>(TelnetCommand::IAC));
    negotiation.append(static_cast<uint8_t>(TelnetCommand::SE));
    QByteArray captured;
    if (ticketEnd > ticketStart) {
        captured = negotiation;
        std::fill(captured.begin() + ticketStart, captured.begin() + ticketEnd, 'X');
    }
    const auto queued = writeSocket(negotiation, true, captured);
    if (!ticket.isEmpty()) {
        if (queued != negotiation.size()) {
            disconnectFromHost();
            emit errorOccurred(tr("The Kerberos service ticket could not be sent."));
            return;
        }
        m_kerberosTicketSent = true;
    }
    m_deviceNameSent = true;
    emit deviceNameRequested(requestedDevice);
    LOG_DEBUG(QString("[TN5250->Client]: Sent NEW_ENVIRON (device name only=%1, password substitute=%2)")
        .arg(deviceNameOnly).arg(encrypted));
}

bool TN5250Client::processStartupResponse(const QByteArray &record) {
    // RFC 4777 §10.1/10.2. The startup response is a 73-byte pass-through
    // record with a diagnostic fixed header rather than display commands.
    static const auto header = QByteArray::fromHex("004912a0900005600600");
    static const auto diagnostics = QByteArray::fromHex("003d0000");
    if (record.size() != 73 || !record.startsWith(header) || record.sliced(12, 4) != diagnostics)
        return false;

    static const auto success = QByteArray::fromHex("c9f9f0"); // EBCDIC I90
    if (record.sliced(16, 3) != success ||
        (record[19] != char(0xf1) && record[19] != char(0xf2) && record[19] != char(0xf6)))
        return true;

    const core::CodePage codePage(m_codePage);
    static const QRegularExpression objectName(QStringLiteral("^[A-Z$#@][A-Z0-9_$#@]*$"));
    auto readName = [&](qsizetype offset, qsizetype length) {
        QByteArray bytes = record.mid(offset, length);
        if (const auto end = bytes.indexOf('\0'); end >= 0)
            bytes.truncate(end);
        const QString name = codePage.toUnicode(bytes).trimmed();
        return objectName.match(name).hasMatch() ? name : QString();
    };
    emit deviceConfirmed(readName(28, 10), readName(20, 8));
    return true;
}

void TN5250Client::processHandshakeData(const QByteArray &data) {
    // Handshake completion is checked via checkHandshakeComplete()
    // which is called when negotiations complete
    // If we receive non-telnet data, the handshake is likely complete
    if (!m_handshakeComplete && data.size() > 0) {
        // If we've sent DO BINARY and WILL BINARY but haven't received explicit
        // responses, receiving data means the server accepted binary mode
        if (!m_binaryNegotiated) {
            logger::Logger::instance()->debug(
                "[TN5250->Client]: Assuming binary mode negotiated (received data)"
            );
            m_binaryNegotiated = true;
        }
        // Receiving actual data means handshake is complete
        checkHandshakeComplete();
    }
}

void TN5250Client::checkHandshakeComplete() {
    // IBM i can request NEW-ENVIRON after TERMINAL-TYPE. Keep the connect
    // timeout active until Kerberos has supplied the initial service ticket.
    if (m_signOnOptions.kerberos && !isPrinterTerminal() && !m_kerberosTicketSent)
        return;
    // Handshake is complete when:
    // 1. Binary mode is negotiated (required)
    // 2. We've either sent terminal type OR received data OR server didn't
    // request terminal type Note: EOR is optional, so we don't require it Note:
    // Some servers may not request terminal type, so we complete after binary +
    // data
    if (!m_handshakeComplete && m_binaryNegotiated) {
        // Complete handshake if:
        // - Terminal type was sent (server requested it and we responded), OR
        // - We've received data (server is sending screen data, handshake is done),
        // OR
        // - Server accepted TERMINAL_TYPE but hasn't requested it yet (give it a
        // moment)
        //   In this case, we'll complete when we receive data
        bool shouldComplete = false;

        if (m_terminalTypeSent) {
            // We sent terminal type, handshake should be complete
            shouldComplete = true;
            logger::Logger::instance()->debug(
                "[TN5250->Client]: Handshake complete - terminal type sent"
            );
        } else if (m_handshakeBuffer.size() > 0) {
            // We received data, server is ready
            shouldComplete = true;
            logger::Logger::instance()->debug(
                "[TN5250->Client]: Handshake complete - data received"
            );
        }
        // Note: If server doesn't request terminal type, we'll complete when data
        // arrives

        if (shouldComplete) {
            m_handshakeComplete = true;
            setState(ConnectionState::Connected);
            startHeartbeat();
            emit connected();
            logger::Logger::instance()->debug("[TN5250->Client]: Handshake complete");

            // Process any buffered data
            if (m_handshakeBuffer.size() > 0) {
                emit dataReceived(m_handshakeBuffer);
                m_handshakeBuffer.clear();
            }
        }
    }
}

} // namespace tn5250::client
