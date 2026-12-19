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

#include "stream_reader.h"
#include "tn5250/protocol_constants.h"
#include <utility>

namespace telnet {

void StreamReader::append(const QByteArray &data) {
    m_buffer.remove(0, m_offset);
    m_offset = 0;
    m_buffer.append(data);
}

std::optional<StreamReader::Token> StreamReader::next(bool midRecord) {
    constexpr auto iac = static_cast<uint8_t>(TelnetCommand::IAC);
    constexpr auto eor = static_cast<uint8_t>(TelnetCommand::EOR);
    constexpr auto sb = static_cast<uint8_t>(TelnetCommand::SB);
    constexpr auto se = static_cast<uint8_t>(TelnetCommand::SE);

    while (m_offset < m_buffer.size()) {
        const auto byte = static_cast<uint8_t>(m_buffer[m_offset]);
        if (byte != iac) {
            ++m_offset;
            if (!m_subnegotiationOption)
                return Token{Kind::Data, byte, 0, {}};
            m_subnegotiationPayload.append(static_cast<char>(byte));
            continue;
        }

        if (m_buffer.size() - m_offset < 2)
            return std::nullopt;
        const auto following = static_cast<uint8_t>(m_buffer[m_offset + 1]);
        if (following == iac) {
            m_offset += 2;
            if (!m_subnegotiationOption)
                return Token{Kind::Data, iac, 0, {}};
            m_subnegotiationPayload.append(static_cast<char>(iac));
            continue;
        }

        if (!m_subnegotiationOption && midRecord && following == static_cast<uint8_t>(TelnetCommand::NOP)) {
            m_offset += 2;
            return Token{Kind::AmbiguousNop, following, 0, {}};
        }

        // HIS 2000 before KB Q327297 sent literal X'FF' without doubling it.
        if (!m_subnegotiationOption && (following < eor || (midRecord && following != eor))) {
            ++m_offset;
            return Token{Kind::UnescapedIac, following, 0, {}};
        }

        if (isStandaloneTelnetCommand(following)) {
            m_offset += 2;
            if (following == se && m_subnegotiationOption) {
                const uint8_t option = *m_subnegotiationOption;
                m_subnegotiationOption.reset();
                return Token{Kind::Subnegotiation, se, option, std::exchange(m_subnegotiationPayload, {})};
            }
            return Token{Kind::Command, following, 0, {}};
        }

        if (m_buffer.size() - m_offset < 3)
            return std::nullopt;
        const auto option = static_cast<uint8_t>(m_buffer[m_offset + 2]);
        m_offset += 3;
        if (following == sb) {
            m_subnegotiationOption = option;
            m_subnegotiationPayload.clear();
        }
        return Token{Kind::Negotiation, following, option, {}};
    }
    return std::nullopt;
}

QByteArray StreamReader::pendingWireBytes() const {
    QByteArray pending;
    if (m_subnegotiationOption) {
        pending = QByteArray::fromHex("fffa");
        pending += char(*m_subnegotiationOption);
        QByteArray payload = m_subnegotiationPayload;
        payload.replace(QByteArray(1, char(0xFF)), QByteArray(2, char(0xFF)));
        pending += payload;
    }
    pending.append(m_buffer.constData() + m_offset, m_buffer.size() - m_offset);
    return pending;
}

void StreamReader::reset() {
    m_buffer.clear();
    m_offset = 0;
    m_subnegotiationOption.reset();
    m_subnegotiationPayload.clear();
}

QByteArray repairGdsRecordLength(const QByteArray &record) {
    using namespace tn5250::protocol;
    const auto byteAt = [&](qsizetype pos) { return static_cast<uint8_t>(record[pos]); };

    // One EOR can delimit several valid GDS records. Only repair the
    // first length that cannot be reconciled with the remaining bytes.
    qsizetype pos = 0;
    while (record.size() - pos >= 2) {
        const int length = (byteAt(pos) << 8) | byteAt(pos + 1);
        if (length < GDS_MIN_RECORD_LEN || length > record.size() - pos)
            break;
        pos += length;
    }

    const qsizetype remaining = record.size() - pos;
    if (remaining < GDS_HEADER_SIZE || remaining > GDS_MAX_RECORD_LEN ||
        byteAt(pos + 2) != GDS_RECORD_TYPE_HI || byteAt(pos + 3) != GDS_RECORD_TYPE_LO)
        return record;

    QByteArray repaired = record;
    repaired[pos] = static_cast<char>((remaining >> 8) & 0xFF);
    repaired[pos + 1] = static_cast<char>(remaining & 0xFF);
    return repaired;
}

} // namespace telnet
