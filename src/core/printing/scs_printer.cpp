// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// with any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include "scs_printer.h"

#include <QBitArray>
#include <QChar>
#include <QtEndian>

#ifdef HAVE_ICU
#include <memory>
#include <unicode/ucnv.h>
#endif

namespace core::printing {

namespace {

constexpr uint8_t printOpcode = 0x01;
constexpr uint8_t clearOpcode = 0x02;
constexpr uint8_t lastInChain = 0x08;
constexpr qsizetype maxJobBytes = 2 * 1024 * 1024;
constexpr qsizetype maxTextUnits = 2 * 1024 * 1024;
constexpr qsizetype maxLineColumns = 256;
constexpr qsizetype maxOutputLines = 6000;

#ifdef HAVE_ICU
using Converter = std::unique_ptr<UConverter, decltype(&ucnv_close)>;

Converter makeConverter(const QByteArray &encoding) {
    UErrorCode status = U_ZERO_ERROR;
    Converter converter(ucnv_open(encoding.constData(), &status), ucnv_close);
    if (U_SUCCESS(status))
        ucnv_setToUCallBack(converter.get(), UCNV_TO_U_CALLBACK_STOP, nullptr, nullptr, nullptr, &status);
    if (U_FAILURE(status))
        converter.reset();
    return converter;
}
#endif

} // namespace

ScsPrinter::ScsPrinter(CodePage::ID codePage, const QByteArray &dbcsEncoding)
    : m_codePage(codePage), m_dbcsEncoding(dbcsEncoding) {}

bool ScsPrinter::supportsDbcs(const QByteArray &encoding) {
#ifdef HAVE_ICU
    return !encoding.isEmpty() && bool(makeConverter(encoding));
#else
    Q_UNUSED(encoding);
    return false;
#endif
}

void ScsPrinter::reset() {
    m_data.clear();
    m_discardingJob = false;
}

ScsPrinter::Result ScsPrinter::receive(const QByteArray &record) {
    if (record.size() < 6 || record.size() != qFromBigEndian<quint16>(record.constData()) ||
        record[2] != '\x12' || record[3] != '\xa0') {
        if (!m_data.isEmpty()) {
            m_data.clear();
            m_discardingJob = true;
        }
        return {0, {}, QStringLiteral("Invalid printer record length or type.")};
    }

    const auto byte = [&](qsizetype offset) { return static_cast<uint8_t>(record[offset]); };
    if (byte(4) & 0x40) {
        reset();
        Result result;
        result.terminated = true;
        return result;
    }
    if (byte(4) != 0x01 || byte(5) != 0x01)
        return {};
    if (record.size() < 10 || byte(6) < 4 || 6 + byte(6) > record.size()) {
        m_discardingJob = true;
        return {printOpcode, {}, QStringLiteral("Invalid printer record header.")};
    }

    const uint8_t opcode = byte(9);
    if (opcode == clearOpcode) {
        reset();
        return {opcode, {}, {}};
    }
    if (opcode != printOpcode) {
        m_discardingJob = true;
        return {opcode, {}, QStringLiteral("Unsupported printer operation.")};
    }

    const QByteArray payload = record.sliced(6 + byte(6));
    const bool endOfJob = (byte(7) & lastInChain) &&
        (payload.isEmpty() || (payload.size() == 1 && payload.front() == '\0'));
    if (endOfJob) {
        Result result;
        result.opcode = opcode;
        if (m_discardingJob) {
            result.error = QStringLiteral("The printer job was discarded.");
        } else if (!m_data.isEmpty()) {
            decode(result);
            result.complete = result.error.isEmpty() && !result.text.isEmpty();
        }
        reset();
        return result;
    }

    if (m_discardingJob)
        return {opcode, {}, QStringLiteral("The printer job was discarded.")};
    if (payload.size() > maxJobBytes - m_data.size()) {
        m_data.clear();
        m_discardingJob = true;
        return {opcode, {}, QStringLiteral("The printer job exceeds the supported size.")};
    }
    m_data.append(payload);
    return {opcode, {}, {}};
}

QByteArray ScsPrinter::response(uint8_t opcode, bool success) {
    QByteArray reply = success ? QByteArray::fromHex("000a12a0010204000000")
                               : QByteArray::fromHex("000e12a001020880000008110229");
    reply[9] = static_cast<char>(opcode);
    return reply;
}

void ScsPrinter::decode(Result &result) const {
    auto *error = &result.error;
    QString output;
    QString line;
    QBitArray underline(maxLineColumns);
    qsizetype column = 0;
    qsizetype lineCount = 0;
    qsizetype pageRow = 0;
    bool shiftedOut = false;
    if (!m_dbcsEncoding.isEmpty() && !supportsDbcs(m_dbcsEncoding)) {
        *error = QStringLiteral("The requested double-byte printer encoding is unavailable.");
        return;
    }
#ifdef HAVE_ICU
    const auto converter = m_dbcsEncoding.isEmpty() ? Converter(nullptr, ucnv_close)
                                                    : makeConverter(m_dbcsEncoding);
#endif

    const auto appendLine = [&] {
        for (qsizetype start = 0; start < line.size();) {
            if (!underline.testBit(start)) {
                ++start;
                continue;
            }
            qsizetype end = start + 1;
            while (end < line.size() && underline.testBit(end))
                ++end;
            result.underlines.append({output.size() + start, end - start});
            start = end;
        }
        output.append(line);
        line.clear();
        underline.fill(false);
    };
    auto nextLine = [&](QChar separator, bool keepColumn) {
        appendLine();
        output.append(separator);
        if (!keepColumn)
            column = 0;
        pageRow = separator == '\f' ? 0 : pageRow + 1;
        ++lineCount;
    };
    auto addCharacter = [&](QChar character) {
        if (column == maxLineColumns)
            nextLine(QLatin1Char('\n'), false);
        if (column >= line.size()) {
            line.append(QString(column - line.size(), QLatin1Char(' ')) + character);
        } else if (character == QLatin1Char('_') && !line.at(column).isSpace() && line.at(column) != character) {
            // SCS underlines a glyph by backing up and overprinting an underscore.
            underline.setBit(column);
        } else {
            line[column] = character;
            underline.clearBit(column);
        }
        ++column;
    };

    auto byte = [&](qsizetype index) { return static_cast<uint8_t>(m_data[index]); };
    for (qsizetype index = 0; index < m_data.size() && error->isEmpty(); ++index) {
        const uint8_t value = byte(index);
        if (value >= 0x40) {
            QChar character;
#ifdef HAVE_ICU
            if (converter) {
                const char first = m_data[index];
                char input[] = {first, 0, 0, 0};
                int length = 1;
                if (shiftedOut) {
                    if (index + 1 >= m_data.size() || byte(index + 1) < 0x40) {
                        *error = QStringLiteral("Incomplete double-byte printer character.");
                        break;
                    }
                    input[0] = 0x0e;
                    input[1] = first;
                    input[2] = m_data[++index];
                    input[3] = 0x0f;
                    length = 4;
                }
                UChar decoded[2];
                UErrorCode status = U_ZERO_ERROR;
                const int units = ucnv_toUChars(converter.get(), decoded, 2, input, length, &status);
                if (U_FAILURE(status) || units != 1) {
                    *error = QStringLiteral("Invalid double-byte printer character.");
                    break;
                }
                character = QChar(decoded[0]);
            } else
#endif
                character = m_codePage.toUnicode(value);
            addCharacter(character.isPrint() ? character : QLatin1Char(' '));
        } else {
            switch (value) {
            case 0x00: // Null
            case 0x09: // Superscript. The text renderer keeps the base character.
            case 0x0a: // Repeat (no operation on 3812).
            case 0x23: // Word underscore.
            case 0x2a: // Switch (no operation on 3812).
            case 0x2f: // Bell.
                break;
            case 0x05: // Horizontal tab, eight-column tab stops.
                column = ((column / 8) + 1) * 8;
                column = qMin(column, maxLineColumns);
                break;
            case 0x06: // Required new line.
            case 0x15: // New line.
            case 0x1e: // Record separator.
                nextLine(QLatin1Char('\n'), false);
                break;
            case 0x0c: // Form feed.
            case 0x3a: // Required form feed.
                nextLine(QLatin1Char('\f'), false);
                break;
            case 0x0d: // Carrier return.
                column = 0;
                break;
            case 0x0e: // Shift out.
            case 0x0f: // Shift in.
                if (m_dbcsEncoding.isEmpty())
                    *error = QStringLiteral("Double-byte data requires a 5553 printer session.");
                shiftedOut = value == 0x0e;
                break;
            case 0x16: // Backspace.
            case 0x1a: // Unit backspace.
                if (column > 0) --column;
                break;
            case 0x25: // Line feed.
                nextLine(QLatin1Char('\n'), true);
                break;
            case 0x2b: { // Multibyte formatting control. Length includes itself.
                if (index + 2 >= m_data.size() || !byte(index + 2) ||
                    index + 2 + byte(index + 2) > m_data.size()) {
                    *error = QStringLiteral("Incomplete SCS formatting order.");
                    break;
                }
                index += 1 + byte(index + 2);
                break;
            }
            case 0x34: { // Print position (absolute/relative, horizontal/vertical).
                if (index + 2 >= m_data.size()) {
                    *error = QStringLiteral("Incomplete SCS print position.");
                    break;
                }
                const auto function = byte(++index);
                const qsizetype position = byte(++index);
                if (function == 0xc0) {
                    column = qMax<qsizetype>(0, position - 1);
                } else if (function == 0xc8) {
                    column = qMin(maxLineColumns, column + position);
                } else if (function == 0xc4 || function == 0xcc) {
                    const auto target = function == 0xcc ? pageRow + position
                                                        : qMax<qsizetype>(0, position - 1);
                    if (target < pageRow)
                        nextLine(QLatin1Char('\f'), true);
                    while (pageRow < target && lineCount <= maxOutputLines)
                        nextLine(QLatin1Char('\n'), true);
                } else {
                    *error = QStringLiteral("Unsupported SCS print position.");
                }
                break;
            }
            case 0x03: // ASCII transparency carries printer command bytes.
            case 0x35: // Transparent binary data.
                *error = QStringLiteral("The printer sent device-specific data. Disable Host Print Transform for text or PDF.");
                break;
            default:
                *error = QStringLiteral("Unsupported SCS order 0x%1.").arg(value, 2, 16, QLatin1Char('0'));
                break;
            }
        }
        if (output.size() + line.size() > maxTextUnits || lineCount > maxOutputLines)
            *error = QStringLiteral("The decoded printer job exceeds the supported size.");
    }
    if (shiftedOut && error->isEmpty())
        *error = QStringLiteral("The SCS job ends in double-byte mode.");
    if (error->isEmpty()) {
        appendLine();
        result.text = std::move(output);
    } else {
        result.underlines.clear();
    }
}

} // namespace core::printing
