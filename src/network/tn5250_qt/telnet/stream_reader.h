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

#include "commands.h"
#include <QByteArray>
#include <optional>

namespace telnet {

// Incremental Telnet framing without negotiation replies or socket state.
class StreamReader {
  public:
    enum class Kind { Data, UnescapedIac, AmbiguousNop, Command, Negotiation, Subnegotiation };

    struct Token {
        Kind kind;
        uint8_t byte;  // literal data, Telnet command, or byte following a bare IAC
        uint8_t option = 0;
        QByteArray payload;
    };

    void append(const QByteArray &data);
    // A bare IAC NOP inside an EOR-framed record is reported separately so
    // the consumer can decide whether its GDS length accounts for the bytes.
    std::optional<Token> next(bool midRecord);
    void reset();
    QByteArray pendingWireBytes() const;
    qsizetype pendingSubnegotiationBytes() const { return m_subnegotiationPayload.size(); }

  private:
    QByteArray m_buffer;
    qsizetype m_offset = 0;
    std::optional<uint8_t> m_subnegotiationOption;
    QByteArray m_subnegotiationPayload;
};

// Trust a complete EOR boundary when a GDS record length disagrees with it.
QByteArray repairGdsRecordLength(const QByteArray &record);

} // namespace telnet
