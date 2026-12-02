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
#include "logger/logger.h"

#include <QRegularExpression>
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
        m_socket->write(negotiation);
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

void TN5250Client::sendNewEnviron(bool includeUser) {
    // NEW_ENVIRON subnegotiation per RFC 1572 / RFC 4777
    // A reply can include the well-known USER variable and IBM user variables.
    QByteArray negotiation;
    negotiation.append(static_cast<uint8_t>(TelnetCommand::IAC));
    negotiation.append(static_cast<uint8_t>(TelnetCommand::SB));
    negotiation.append(static_cast<uint8_t>(TelnetOption::NEW_ENVIRON));
    negotiation.append(static_cast<uint8_t>(0x00)); // IS

    const QString user = m_username.toUpper();
    const bool validUser = includeUser && !user.isEmpty() && user.size() <= 10 &&
        std::all_of(user.cbegin(), user.cend(), [](QChar character) {
            return character.unicode() >= 0x21 && character.unicode() <= 0x7e;
        });
    if (validUser) {
        // RFC 4777 defines USER as a well-known RFC 1572 variable.
        negotiation.append(static_cast<uint8_t>(0x00)); // VAR
        negotiation.append("USER");
        negotiation.append(static_cast<uint8_t>(0x01)); // VALUE
        negotiation.append(IBMRSeed::escapeNewEnviron(user.toLatin1()));
    }

    // DEVNAME - virtual device name (empty = server auto-assigns)
    // If the server re-requests DEVNAME after we already sent it, the name is
    // taken. Send empty to let the server auto-assign a unique name.
    negotiation.append(static_cast<uint8_t>(0x03)); // USERVAR
    negotiation.append("DEVNAME");
    negotiation.append(static_cast<uint8_t>(0x01)); // VALUE
    const QString requestedDevice = m_deviceNameSent ? QString() : m_deviceName;
    if (!requestedDevice.isEmpty()) {
        // RFC 1572 reserves 0x00 (VAR), 0x01 (VALUE), 0x02 (ESC) and 0x03
        // (USERVAR) as in-band markers, and 0xFF (IAC) must be doubled
        // inside the subnegotiation; user-supplied bytes must be escaped
        // before being placed in the value, otherwise a
        // NUL or SOH in the device name would prematurely terminate the
        // value and confuse the host parser.
        negotiation.append(IBMRSeed::escapeNewEnviron(requestedDevice.toUtf8()));
    } else if (m_deviceNameSent) {
        logger::Logger::instance()->debug(
            "[TN5250->Client]: Server re-requested DEVNAME, sending empty (auto-assign)");
    }
    m_deviceNameSent = true;

    const auto appendUserVar = [&](const QByteArray &name, const QByteArray &value) {
        negotiation.append(char(0x03));
        negotiation.append(name);
        negotiation.append(char(0x01));
        negotiation.append(IBMRSeed::escapeNewEnviron(value));
    };
    if (isPrinterTerminal()) {
        appendUserVar("IBMSENDCONFREC", "YES");
        appendUserVar("IBMTRANSFORM", "0"); // Receive SCS, not device-specific data.
        if (!m_printerIgcFeature.isEmpty())
            appendUserVar("IBMIGCFEAT", m_printerIgcFeature);
        negotiation.append(static_cast<uint8_t>(TelnetCommand::IAC));
        negotiation.append(static_cast<uint8_t>(TelnetCommand::SE));
        if (m_socket)
            m_socket->write(negotiation);
        return;
    }
    if (!m_associatedPrinter.isEmpty()) {
        appendUserVar("IBMASSOCPRT", m_associatedPrinter.toLatin1());
    }

    // IBMRSEED + IBMSUBSPW: password encryption (RFC 4777)
    bool encrypted = false;
    QByteArray clientSeed;
    core::CodePage cp(m_codePage);
    if (m_serverSeed.size() == 8 && validUser && !m_password.isEmpty()) {
        clientSeed = IBMRSeed::generateClientSeed();
        QByteArray pwSub = IBMRSeed::encryptPassword(
            user, m_password, m_serverSeed, clientSeed, cp);
        if (!pwSub.isEmpty()) {
            encrypted = true;
            // IBMRSEED VALUE <escaped client seed>
            negotiation.append(static_cast<uint8_t>(0x03)); // USERVAR
            negotiation.append("IBMRSEED");
            negotiation.append(static_cast<uint8_t>(0x01)); // VALUE
            negotiation.append(IBMRSeed::escapeNewEnviron(clientSeed));

            // IBMSUBSPW VALUE <escaped encrypted password>
            negotiation.append(static_cast<uint8_t>(0x03)); // USERVAR
            negotiation.append("IBMSUBSPW");
            negotiation.append(static_cast<uint8_t>(0x01)); // VALUE
            negotiation.append(IBMRSeed::escapeNewEnviron(pwSub));

            // The seed and password substitute are not logged: with the
            // server seed they allow an offline attack on the password.
            logger::Logger::instance()->debug(
                "[TN5250->Client]: IBMRSEED encrypted password prepared");
        }
    }
    if (!encrypted) {
        // No encryption - send empty IBMRSEED
        negotiation.append(static_cast<uint8_t>(0x03)); // USERVAR
        negotiation.append("IBMRSEED");
        negotiation.append(static_cast<uint8_t>(0x01)); // VALUE
        // Empty value

        if (includeUser && m_serverSeed.size() == 8) {
            logger::Logger::instance()->warning(
                "[TN5250->Client]: Password substitute unavailable; continuing with manual sign-on");
        }
    }

    // IBMSUBSVAR - subsystem info (empty)
    negotiation.append(static_cast<uint8_t>(0x03)); // USERVAR
    negotiation.append("IBMSUBSVAR");
    negotiation.append(static_cast<uint8_t>(0x01)); // VALUE

    // KBDTYPE and CHARSET follow the session's code page, so the host
    // creates the device with a matching keyboard and a valid CCSID pair
    const QByteArray keyboardType = core::CodePage::keyboardType(m_codePage).toLatin1();
    const QByteArray characterSet = QByteArray::number(core::CodePage::characterSet(m_codePage));

    // KBDTYPE - national keyboard type
    negotiation.append(static_cast<uint8_t>(0x03)); // USERVAR
    negotiation.append("KBDTYPE");
    negotiation.append(static_cast<uint8_t>(0x01)); // VALUE
    negotiation.append(keyboardType);

    // CODEPAGE - use the session's configured code page
    negotiation.append(static_cast<uint8_t>(0x03)); // USERVAR
    negotiation.append("CODEPAGE");
    negotiation.append(static_cast<uint8_t>(0x01)); // VALUE
    negotiation.append(QByteArray::number(static_cast<int>(m_codePage)));

    // CHARSET - graphic character set paired with the code page
    negotiation.append(static_cast<uint8_t>(0x03)); // USERVAR
    negotiation.append("CHARSET");
    negotiation.append(static_cast<uint8_t>(0x01)); // VALUE
    negotiation.append(characterSet);

    // Ask the server for the actual device and system names (RFC 4777 §10).
    negotiation.append(static_cast<uint8_t>(0x03)); // USERVAR
    negotiation.append("IBMSENDCONFREC");
    negotiation.append(static_cast<uint8_t>(0x01)); // VALUE
    negotiation.append("YES");

    negotiation.append(static_cast<uint8_t>(TelnetCommand::IAC));
    negotiation.append(static_cast<uint8_t>(TelnetCommand::SE));

    if (m_socket) {
        m_socket->write(negotiation);
        emit deviceNameRequested(requestedDevice);
        logger::Logger::instance()->debug(
            QString("[TN5250->Client]: Sent NEW_ENVIRON: DEVNAME=%1 IBMRSEED=%2"
                    " IBMSUBSVAR=(empty) KBDTYPE=%3 CODEPAGE=%4 CHARSET=%5")
                .arg(requestedDevice.isEmpty() ? "(auto)" : requestedDevice)
                .arg(encrypted ? "encrypted" : "(empty)")
                .arg(QString::fromLatin1(keyboardType))
                .arg(static_cast<int>(m_codePage))
                .arg(QString::fromLatin1(characterSet)));
    }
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
