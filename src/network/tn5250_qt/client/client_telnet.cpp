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

#include "../telnet/commands.h"
#include "../telnet/options.h"
#include "client.h"
#include "logger/logger.h"
#include "tn5250/protocol_constants.h"
#include <QChar>

namespace tn5250::client {

using telnet::TelnetCommand;
using telnet::telnetCommandToString;
using telnet::TelnetOption;
using telnet::telnetOptionToString;

void TN5250Client::processTelnetData(const QByteArray &data) {
    m_receiveBuffer.append(data);

    QByteArray processed;
    int i = 0;

    // Once EOR is negotiated, application bytes are collected per record and
    // handed over at IAC EOR (RFC 1205), so a record whose GDS length is
    // wrong cannot swallow the records that follow it.
    auto framing = [this]() { return m_handshakeComplete && m_eorNegotiated; };
    auto appendData = [&](uint8_t b) {
        if (framing()) {
            if (!processed.isEmpty()) {
                m_recordBuffer.append(processed);
                processed.clear();
            }
            m_recordBuffer.append(static_cast<char>(b));
        } else {
            processed.append(static_cast<char>(b));
        }
    };

    while (i < m_receiveBuffer.size()) {
        uint8_t byte = static_cast<uint8_t>(m_receiveBuffer[i]);

        if (byte == static_cast<uint8_t>(TelnetCommand::IAC)) {
            if (i + 1 >= m_receiveBuffer.size()) {
                // Need more data
                break;
            }

            uint8_t next = static_cast<uint8_t>(m_receiveBuffer[i + 1]);

            // Double IAC means literal 0xFF.  When we are inside a
            // subnegotiation (between IAC SB and IAC SE), that 0xFF belongs to
            // the SB payload — routing it to the application stream both
            // poisons the app data with a spurious 0xFF and silently drops the
            // byte from the SB buffer (so e.g. a 0xFF byte in an IBMRSEED
            // server seed would never reach handleSubnegotiation).
            if (next == static_cast<uint8_t>(TelnetCommand::IAC)) {
                if (m_inSubnegotiation) {
                    m_subnegotiationBuffer.append(
                        static_cast<uint8_t>(TelnetCommand::IAC));
                } else {
                    appendData(static_cast<uint8_t>(TelnetCommand::IAC));
                }
                i += 2;
                continue;
            }

            // Unescaped 0xFF in the data stream. Host Integration Server 2000
            // before the KB Q327297 hotfix forwards X'FF' bytes from the host's
            // GDS data without doubling them. Telnet commands are 0xEF (EOR)
            // and up, so any lower byte after IAC means the IAC was data.
            // Inside a record nothing but IAC IAC and IAC EOR is expected, so
            // there any other pair is data as well (e.g. 0xFF 0xF1).
            const bool midRecord = framing() && !m_recordBuffer.isEmpty();
            if (!m_inSubnegotiation &&
                (next < static_cast<uint8_t>(TelnetCommand::EOR) ||
                 (midRecord && next != static_cast<uint8_t>(TelnetCommand::EOR)))) {
                logger::Logger::instance()->warning(
                    QString("[TN5250->Client]: Unescaped 0xFF followed by 0x%1 in data "
                            "stream, treating it as data")
                        .arg(next, 2, 16, QChar('0'))
                );
                appendData(static_cast<uint8_t>(TelnetCommand::IAC));
                i += 1;
                continue;
            }

            // Check if it's a standalone command (no option byte)
            if (telnet::isStandaloneTelnetCommand(next)) {
                // Debug logging for standalone commands
                TelnetCommand standaloneCmd = static_cast<TelnetCommand>(next);
                logger::Logger::instance()->debug(
                    QString("[TN5250->Client]: Received Telnet standalone command: IAC %1 "
                            "(0xFF 0x%2)")
                        .arg(telnetCommandToString(standaloneCmd))
                        .arg(next, 2, 16, QChar('0'))
                );

                // Standalone command - handle it
                if (next == static_cast<uint8_t>(TelnetCommand::SE)) {
                    // SE can end a subnegotiation
                    if (m_inSubnegotiation) {
                        handleSubnegotiation(m_currentSubnegotiation, m_subnegotiationBuffer);
                        m_subnegotiationBuffer.clear();
                        m_inSubnegotiation = false;
                    }
                } else if (next == static_cast<uint8_t>(TelnetCommand::EOR)) {
                    // EOR marks end of a TN5250 GDS record - strip it silently.
                    // The decoder handles record boundaries via the 2-byte length prefix.
                    logger::Logger::instance()->debug(
                        "[TN5250->Client]: Received IAC EOR (end of GDS record)"
                    );
                    if (framing()) {
                        if (!processed.isEmpty()) {
                            m_recordBuffer.prepend(processed);
                            processed.clear();
                        }
                        flushRecord();
                    }
                } else {
                    // Other standalone commands - just skip for now
                    logger::Logger::instance()->warning(
                        QString("[TN5250->Client]: Unknown or unhandled Telnet standalone "
                                "command 0x%1")
                            .arg(QString::number(next, 16).toUpper())
                    );
                }
                i += 2;
                continue;
            }

            // Command with option byte (WILL, WONT, DO, DONT, SB)
            if (i + 2 >= m_receiveBuffer.size()) {
                // Need more data
                break;
            }

            uint8_t cmd = next;
            uint8_t opt = static_cast<uint8_t>(m_receiveBuffer[i + 2]);

            handleTelnetCommand(cmd, opt);
            i += 3;
        } else if (m_inSubnegotiation) {
            m_subnegotiationBuffer.append(byte);
            i++;
        } else {
            appendData(byte);
            i++;
        }
    }

    // Remove processed data from buffer
    if (i > 0) {
        m_receiveBuffer.remove(0, i);
    }

    // Process application data
    if (!processed.isEmpty()) {
        if (m_handshakeComplete) {
            logger::Logger::instance()->debug(
                QString("[TN5250->Client]: Received %1 bytes of application data, first "
                        "bytes hex=%2")
                    .arg(processed.size())
                    .arg(QString::fromLatin1(processed.left(32).toHex()))
            );
            emit dataReceived(processed);
        } else {
            logger::Logger::instance()->debug(
                QString("[TN5250->Client]: Received %1 bytes during handshake, first "
                        "bytes hex=%2")
                    .arg(processed.size())
                    .arg(QString::fromLatin1(processed.left(32).toHex()))
            );
            m_handshakeBuffer.append(processed);
            processHandshakeData(processed);
        }
    }
}

void TN5250Client::flushRecord() {
    if (m_recordBuffer.isEmpty()) {
        return;
    }
    QByteArray record = repairGdsRecordLength(m_recordBuffer);
    m_recordBuffer.clear();
    logger::Logger::instance()->debug(
        QString("[TN5250->Client]: Received %1 bytes of application data, first "
                "bytes hex=%2")
            .arg(record.size())
            .arg(QString::fromLatin1(record.left(32).toHex()))
    );
    emit dataReceived(record);
}

QByteArray TN5250Client::repairGdsRecordLength(const QByteArray &record) {
    using namespace tn5250::protocol;
    auto byteAt = [&](int pos) { return static_cast<uint8_t>(record[pos]); };

    // Walk the chain of GDS length fields; a well-formed record (or several
    // back-to-back records) ends exactly at the EOR.
    int pos = 0;
    while (pos + 2 <= record.size()) {
        const int len = (byteAt(pos) << 8) | byteAt(pos + 1);
        if (len < GDS_MIN_RECORD_LEN || pos + len > record.size()) {
            break;
        }
        pos += len;
    }
    if (pos == record.size()) {
        return record;
    }

    // The length disagrees with the EOR boundary (bytes lost or added in
    // transit). Trust the EOR so the decoder neither waits for bytes that
    // will never come nor reads into the next record.
    const int remaining = record.size() - pos;
    if (remaining < GDS_HEADER_SIZE || remaining > GDS_MAX_RECORD_LEN ||
        byteAt(pos + 2) != GDS_RECORD_TYPE_HI || byteAt(pos + 3) != GDS_RECORD_TYPE_LO) {
        return record;
    }
    logger::Logger::instance()->warning(
        QString("[TN5250->Client]: GDS record length %1 does not match the %2 bytes "
                "before IAC EOR, using the EOR boundary")
            .arg((byteAt(pos) << 8) | byteAt(pos + 1))
            .arg(remaining)
    );
    QByteArray repaired = record;
    repaired[pos] = static_cast<char>((remaining >> 8) & 0xFF);
    repaired[pos + 1] = static_cast<char>(remaining & 0xFF);
    return repaired;
}

void TN5250Client::sendTelnetCommand(TelnetCommand cmd, TelnetOption opt) {
    if (!m_socket) {
        return;
    }

    QByteArray command;
    command.append(static_cast<uint8_t>(TelnetCommand::IAC));
    command.append(static_cast<uint8_t>(cmd));
    command.append(static_cast<uint8_t>(opt));

    m_socket->write(command);

    // Debug logging
    logger::Logger::instance()->debug(
        QString("[TN5250->Client]: Sent Telnet command: IAC %1 %2 (0xFF 0x%3 0x%4)")
            .arg(telnetCommandToString(cmd))
            .arg(telnetOptionToString(opt))
            .arg(static_cast<uint8_t>(cmd), 2, 16, QChar('0'))
            .arg(static_cast<uint8_t>(opt), 2, 16, QChar('0'))
    );
}

void TN5250Client::acceptOption(TelnetCommand reply, TelnetOption opt) {
    // The first WILL/DO is acknowledged even when it answers the client's
    // own opening request: the IBM i telnet server sends its own WILL and
    // DO for BINARY and EOR after the terminal type and waits for the
    // acknowledgement before the first screen. Repeats are not answered
    // (see handleTelnetCommand), which ends any acknowledgement loop.
    sendTelnetCommand(reply, opt);
    (reply == TelnetCommand::DO ? m_optionsHim : m_optionsUs).insert(static_cast<uint8_t>(opt));
}

void TN5250Client::handleTelnetCommand(uint8_t cmd, uint8_t opt) {
    TelnetCommand command = static_cast<TelnetCommand>(cmd);
    TelnetOption option = static_cast<TelnetOption>(opt);

    // Debug logging
    logger::Logger::instance()->debug(
        QString(
            "[TN5250->Client]: Received Telnet command: IAC %1 %2 (0xFF 0x%3 0x%4)"
        )
            .arg(telnetCommandToString(command))
            .arg(telnetOptionToString(option))
            .arg(cmd, 2, 16, QChar('0'))
            .arg(opt, 2, 16, QChar('0'))
    );

    // RFC 854: do not acknowledge a request for a mode already in effect;
    // against a peer that does the same, negotiation would loop
    if ((command == TelnetCommand::WILL && m_optionsHim.contains(opt)) ||
        (command == TelnetCommand::DO && m_optionsUs.contains(opt))) {
        logger::Logger::instance()->debug(
            QString("[TN5250->Client]: Option %1 already enabled, not acknowledged again")
                .arg(telnetOptionToString(option)));
        return;
    }

    switch (command) {
    case TelnetCommand::WILL:
        // Server wants to enable an option
        if (option == TelnetOption::TRANSMIT_BINARY) {
            // Server is responding to our DO BINARY or offering binary mode
            acceptOption(TelnetCommand::DO, TelnetOption::TRANSMIT_BINARY);
            m_binaryNegotiated = true;
            logger::Logger::instance()->debug(
                "[TN5250->Client]: Binary mode negotiated (server WILL)"
            );
            checkHandshakeComplete();
        } else if (option == TelnetOption::END_OF_RECORD) {
            acceptOption(TelnetCommand::DO, TelnetOption::END_OF_RECORD);
            m_eorNegotiated = true;
            logger::Logger::instance()->debug("[TN5250->Client]: EOR negotiated");
            checkHandshakeComplete();
        } else if (option == TelnetOption::ECHO) {
            // RFC 1205: WILL ECHO signals the server is ready for 5250 data stream.
            // The client MUST accept with DO ECHO.
            acceptOption(TelnetCommand::DO, TelnetOption::ECHO);
            logger::Logger::instance()->debug(
                "[TN5250->Client]: Accepted ECHO (server enters 5250 data stream mode)"
            );
        } else if (option == TelnetOption::SUPPRESS_GO_AHEAD) {
            // RFC 1205: WILL SGA is part of 5250E negotiation - accept it.
            acceptOption(TelnetCommand::DO, TelnetOption::SUPPRESS_GO_AHEAD);
            logger::Logger::instance()->debug(
                "[TN5250->Client]: Accepted SUPPRESS_GO_AHEAD"
            );
        } else {
            // Refused, START_TLS included: the client does not implement
            // it (TLS is implicit, from the first byte), so the server is
            // answered instead of left waiting (#446)
            sendTelnetCommand(TelnetCommand::DONT, option);
        }
        break;

    case TelnetCommand::WONT:
        // Acknowledge only a change (RFC 854)
        if (m_optionsHim.remove(opt))
            sendTelnetCommand(TelnetCommand::DONT, option);
        // Server refuses an option
        if (option == TelnetOption::TRANSMIT_BINARY ||
            option == TelnetOption::END_OF_RECORD) {
            logger::Logger::instance()->warning(
                QString("[TN5250->Client]: Server refused %1 option")
                    .arg(option == TelnetOption::TRANSMIT_BINARY ? "BINARY" : "EOR")
            );
        }
        break;

    case TelnetCommand::DO:
        // Server wants us to enable an option
        if (option == TelnetOption::TIMING_MARK) {
            // Respond WONT TIMING_MARK per RFC 860 - acknowledges host's timing request
            sendTelnetCommand(TelnetCommand::WONT, TelnetOption::TIMING_MARK);
            logger::Logger::instance()->debug("[TN5250->Client]: Responded WONT TIMING_MARK");
            break;
        }
        if (option == TelnetOption::TRANSMIT_BINARY) {
            acceptOption(TelnetCommand::WILL, TelnetOption::TRANSMIT_BINARY);
            m_binaryNegotiated = true;
            logger::Logger::instance()->debug("[TN5250->Client]: Binary mode enabled");
            checkHandshakeComplete();
        } else if (option == TelnetOption::END_OF_RECORD) {
            acceptOption(TelnetCommand::WILL, TelnetOption::END_OF_RECORD);
            m_eorNegotiated = true;
            logger::Logger::instance()->debug("[TN5250->Client]: EOR enabled");
            checkHandshakeComplete();
        } else if (option == TelnetOption::TERMINAL_TYPE) {
            // Accept TERMINAL_TYPE so server can request our terminal type
            acceptOption(TelnetCommand::WILL, TelnetOption::TERMINAL_TYPE);
            logger::Logger::instance()->debug(
                "[TN5250->Client]: Accepted TERMINAL_TYPE negotiation"
            );
        } else if (option == TelnetOption::NEW_ENVIRON) {
            // Accept NEW_ENVIRON so server can request environment variables
            acceptOption(TelnetCommand::WILL, TelnetOption::NEW_ENVIRON);
            logger::Logger::instance()->debug(
                "[TN5250->Client]: Accepted NEW_ENVIRON negotiation"
            );
        } else {
            sendTelnetCommand(TelnetCommand::WONT, option);
        }
        break;

    case TelnetCommand::DONT:
        // Server wants us to disable an option: acknowledge only a change
        // (RFC 854)
        if (m_optionsUs.remove(opt))
            sendTelnetCommand(TelnetCommand::WONT, option);
        break;

    case TelnetCommand::SB:
        // Start subnegotiation
        m_inSubnegotiation = true;
        m_currentSubnegotiation = option;
        m_subnegotiationBuffer.clear();
        break;

    default:
        logger::Logger::instance()->debug(
            QString("[TN5250->Client]: Unhandled telnet command: %1").arg(cmd)
        );
        break;
    }
}

void TN5250Client::handleSubnegotiation(TelnetOption opt, const QByteArray &data) {
    switch (opt) {
    case TelnetOption::TERMINAL_TYPE:
        // Handle terminal type subnegotiation
        // Server sends: IAC SB TERMINAL_TYPE SEND IAC SE
        // We respond: IAC SB TERMINAL_TYPE IS <name> IAC SE
        // Some servers send empty subnegotiation (just SB TERMINAL_TYPE SE)
        // which also means "send your terminal type"
        if (data.size() >= 1 && data[0] == 1) { // SEND = 1
            logger::Logger::instance()->debug(
                "[TN5250->Client]: Terminal type requested by server (SEND)"
            );
            sendDeviceName();
        } else if (data.isEmpty()) {
            // Empty subnegotiation also means "send your terminal type"
            logger::Logger::instance()->debug("[TN5250->Client]: Terminal type requested "
                                              "by server (empty subnegotiation)");
            sendDeviceName();
        } else {
            logger::Logger::instance()->debug(
                QString("[TN5250->Client]: Terminal type subnegotiation (data: %1)")
                    .arg(QString::fromLatin1(data.toHex()))
            );
            // Still respond with terminal type even if format is unexpected
            sendDeviceName();
        }
        break;

    case TelnetOption::NEW_ENVIRON: {
        bool includeUser = data.size() <= 1;
        // Handle NEW_ENVIRON subnegotiation (RFC 1572 / RFC 4777)
        // Server may send:
        // - IAC SB NEW_ENVIRON SEND (0x01) [USERVAR name]... IAC SE
        // - IAC SB NEW_ENVIRON IS (0x00) [USERVAR name VALUE value]... IAC SE
        // - IAC SB NEW_ENVIRON INFO (0x02) ... IAC SE
        if (data.size() >= 1) {
            uint8_t firstByte = static_cast<uint8_t>(data[0]);
            if (firstByte == 0x01) { // SEND = 0x01 (request to send)
                // Parse requested variable names and extract IBMRSEED server seed.
                // RFC 4777: server embeds the 8-byte seed after the "IBMRSEED" name
                // in the SEND request.
                QString reqVars;
                m_serverSeed.clear();
                for (int si = 1; si < data.size(); ++si) {
                    uint8_t sb = static_cast<uint8_t>(data[si]);
                    if (sb == 0x00 || sb == 0x03) { // VAR or USERVAR
                        if (!reqVars.isEmpty()) reqVars += ", ";
                        // Read variable name + any trailing data until next
                        // marker, un-escaping RFC 1572 ESC (0x02) sequences.
                        // The IBMRSEED seed is 8 raw binary bytes embedded in
                        // the USERVAR name: bytes equal to VAR/VALUE/ESC/
                        // USERVAR arrive escaped, and treating them as
                        // markers truncates the seed — which silently
                        // downgrades the RFC 4777 password encryption to
                        // cleartext (the seed fails the 8-byte check).
                        int nameStart = si + 1;
                        int nameEnd = nameStart;
                        QByteArray rawName;
                        while (nameEnd < data.size()) {
                            uint8_t nb = static_cast<uint8_t>(data[nameEnd]);
                            if (nb == 0x02 && nameEnd + 1 < data.size()) {
                                rawName.append(data[nameEnd + 1]);
                                nameEnd += 2;
                                continue;
                            }
                            if (nb == 0x00 || nb == 0x01 || nb == 0x03) break;
                            rawName.append(static_cast<char>(nb));
                            nameEnd++;
                        }
                        if (sb == 0x00 && (rawName.isEmpty() || rawName == "USER")) {
                            includeUser = true;
                        }
                        // Check if this is IBMRSEED with embedded seed bytes
                        QByteArray ibmrseedTag("IBMRSEED");
                        if (rawName.startsWith(ibmrseedTag) &&
                            rawName.size() > ibmrseedTag.size()) {
                            m_serverSeed = rawName.mid(ibmrseedTag.size());
                            reqVars += "USERVAR IBMRSEED + seed(" +
                                       QString::number(m_serverSeed.size()) +
                                       " bytes, hex=" +
                                       QString::fromLatin1(m_serverSeed.toHex()) + ")";
                        } else {
                            QString varName = QString::fromLatin1(rawName);
                            reqVars += (sb == 0x03 ? "USERVAR " : "VAR ") + varName;
                        }
                        si = nameEnd - 1; // loop will increment
                    }
                }
                logger::Logger::instance()->debug(
                    QString("[TN5250->Client]: NEW_ENVIRON requested by server (SEND): %1"
                            " (raw hex: %2)")
                        .arg(reqVars.isEmpty() ? "(all)" : reqVars)
                        .arg(QString::fromLatin1(data.toHex()))
                );
            } else if (firstByte == 0x00) { // IS = 0x00 (server sending)
                logger::Logger::instance()->debug(
                    QString("[TN5250->Client]: NEW_ENVIRON IS from server (data: %1)")
                        .arg(QString::fromLatin1(data.mid(1).toHex()))
                );
            } else if (firstByte == 0x02) { // INFO = 0x02 (server sending, alt)
                logger::Logger::instance()->debug(
                    QString("[TN5250->Client]: NEW_ENVIRON INFO from server (data: %1)")
                        .arg(QString::fromLatin1(data.mid(1).toHex()))
                );
            } else {
                logger::Logger::instance()->debug(
                    QString(
                        "[TN5250->Client]: NEW_ENVIRON subnegotiation (first byte=0x%1, "
                        "data: %2)"
                    )
                        .arg(firstByte, 2, 16, QChar('0'))
                        .arg(QString::fromLatin1(data.toHex()))
                );
            }
        } else if (data.isEmpty()) {
            // Empty subnegotiation also means "send your environment".
            m_serverSeed.clear();
            logger::Logger::instance()->debug("[TN5250->Client]: NEW_ENVIRON requested "
                                              "by server (empty subnegotiation)");
        }
        // RFC 1572: only a SEND (some servers send it empty) asks for our
        // variables. Answering an unsolicited IS or INFO would also mark
        // DEVNAME as sent before the real SEND arrives. A SEND is answered
        // even without DO NEW-ENVIRON first, as tn5250j does.
        if (data.isEmpty() || static_cast<uint8_t>(data[0]) == 0x01)
            sendNewEnviron(includeUser);
        break;
    }

    case TelnetOption::NEGOTIATE_ABOUT_WINDOW_SIZE:
        // Handle window size subnegotiation
        logger::Logger::instance()->debug("[TN5250->Client]: NAWS subnegotiation");
        break;

    default:
        logger::Logger::instance()->debug(
            QString("[TN5250->Client]: Unhandled subnegotiation for option: %1")
                .arg(static_cast<int>(opt))
        );
        break;
    }
}

void TN5250Client::sendData(const QByteArray &data) {
    if (!isConnected()) {
        logger::Logger::instance()->warning(
            "[TN5250->Client]: Cannot send data, not connected"
        );
        return;
    }
    // Outbound payload carries field data (passwords included): size only.
    logger::Logger::instance()->debug(
        QString("[TN5250->Client]: sendData: %1 bytes payload").arg(data.size()));

    // Wrap payload in a GDS record per RFC 1205 / SA21-9247-6:
    // [recLen(2)] [0x12A0(2)] [0x0000(2)] [varLen=0x04(1)] [flagsHi(1)] [flagsLo(1)] [opcode(1)] [payload]
    // recLen includes itself (total record size).
    // Then IAC-escape the entire record and append IAC EOR.
    using namespace tn5250::protocol;
    QByteArray record;
    const qint64 recLen64 = static_cast<qint64>(GDS_HEADER_SIZE) + data.size();
    if (recLen64 > 0xFFFF) {
        logger::Logger::instance()->error(
            QString("[TN5250->Client]: sendData: GDS record length %1 exceeds "
                    "16-bit maximum (65535); refusing to send truncated record")
                .arg(recLen64));
        return;
    }
    const int recLen = static_cast<int>(recLen64);

    // 2-byte big-endian record length
    record.append(static_cast<char>((recLen >> 8) & 0xFF));
    record.append(static_cast<char>(recLen & 0xFF));
    // Record type 0x12A0
    record.append(static_cast<char>(GDS_RECORD_TYPE_HI));
    record.append(static_cast<char>(GDS_RECORD_TYPE_LO));
    // Reserved 0x0000
    record.append(static_cast<char>(0x00));
    record.append(static_cast<char>(0x00));
    // Variable header length (includes itself: 1 + 2 flags + 1 opcode = 4)
    record.append(static_cast<char>(GDS_VAR_HDR_LEN));
    // Flags (0x00), reserved (0x00), opcode PUT_GET (0x03) - client response to host's PUT_GET
    record.append(static_cast<char>(0x00));
    record.append(static_cast<char>(0x00));
    record.append(static_cast<char>(GDS_OPCODE_PUT_GET));
    // Payload
    record.append(data);

    sendRawData(record);
}

void TN5250Client::sendRawData(const QByteArray &data) {
    if (!m_socket) {
        return;
    }
    logger::Logger::instance()->debug(
        QString("[TN5250->Client]: sendRawData: %1 bytes (before IAC escaping)")
            .arg(data.size()));

    // Escape IAC bytes in data
    QByteArray escaped;
    for (uint8_t byte : data) {
        if (byte == static_cast<uint8_t>(TelnetCommand::IAC)) {
            escaped.append(static_cast<uint8_t>(TelnetCommand::IAC));
            escaped.append(static_cast<uint8_t>(TelnetCommand::IAC));
        } else {
            escaped.append(byte);
        }
    }

    // Append IAC EOR to terminate the GDS record
    escaped.append(static_cast<uint8_t>(TelnetCommand::IAC));
    escaped.append(static_cast<uint8_t>(TelnetCommand::EOR));

    m_socket->write(escaped);
}

void TN5250Client::sendGDS(uint8_t flagsHi, uint8_t opcode, const QByteArray &payload) {
    using namespace tn5250::protocol;
    QByteArray record;
    const qint64 recLen64 = static_cast<qint64>(GDS_HEADER_SIZE) + payload.size();
    if (recLen64 > 0xFFFF) {
        logger::Logger::instance()->error(
            QString("[TN5250->Client]: sendGDS: GDS record length %1 exceeds "
                    "16-bit maximum (65535); refusing to send truncated record")
                .arg(recLen64));
        return;
    }
    const int recLen = static_cast<int>(recLen64);

    // 2-byte big-endian record length
    record.append(static_cast<char>((recLen >> 8) & 0xFF));
    record.append(static_cast<char>(recLen & 0xFF));
    // Record type 0x12A0
    record.append(static_cast<char>(GDS_RECORD_TYPE_HI));
    record.append(static_cast<char>(GDS_RECORD_TYPE_LO));
    // Reserved 0x0000
    record.append(static_cast<char>(0x00));
    record.append(static_cast<char>(0x00));
    // Variable header length
    record.append(static_cast<char>(GDS_VAR_HDR_LEN));
    // Flags and opcode
    record.append(static_cast<char>(flagsHi));
    record.append(static_cast<char>(0x00));
    record.append(static_cast<char>(opcode));
    // Payload
    record.append(payload);

    sendRawData(record);
}

void TN5250Client::startHeartbeat() {
    if (m_keepaliveIntervalMs <= 0)
        return;
    if (!m_heartbeatTimer) {
        m_heartbeatTimer = new QTimer(this);
        connect(m_heartbeatTimer, &QTimer::timeout, this, &TN5250Client::sendHeartbeat);
    }
    m_heartbeatTimer->setInterval(m_keepaliveIntervalMs);
    m_heartbeatTimer->start();
}

void TN5250Client::stopHeartbeat() {
    if (m_heartbeatTimer) {
        m_heartbeatTimer->stop();
    }
}

void TN5250Client::sendHeartbeat() {
    if (!m_socket || m_socket->state() != QAbstractSocket::ConnectedState) {
        return;
    }
    // Send IAC NOP as keep-alive
    QByteArray nop;
    nop.append(static_cast<uint8_t>(TelnetCommand::IAC));
    nop.append(static_cast<uint8_t>(TelnetCommand::NOP));
    m_socket->write(nop);
    LOG_DEBUG("[TN5250->Client]: Sent heartbeat IAC NOP");
}

} // namespace tn5250::client
