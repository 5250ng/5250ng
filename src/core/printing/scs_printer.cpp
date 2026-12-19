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
#include <algorithm>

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
    qsizetype wordStart = 0;
    qsizetype lineCount = 0;
    qsizetype pageRow = 0;
    qsizetype lineWidth = maxLineColumns;
    int pageHeightPoints = 0;
    int verticalPosition = 0;
    int lineDensity = 0;
    int recordedDensity = 0;
    QList<qsizetype> tabStops;
    bool customTabStops = false;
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
        if (lineDensity != recordedDensity) {
            result.lineDensities.append({output.size(), lineDensity});
            recordedDensity = lineDensity;
        }
        // A null cell is the second half of a DBCS glyph. It occupies a
        // physical column, but contributes no character to the output.
        qsizetype underlineStart = -1;
        const auto closeUnderline = [&] {
            if (underlineStart < 0)
                return;
            result.underlines.append({underlineStart, output.size() - underlineStart});
            underlineStart = -1;
        };
        for (qsizetype pos = 0; pos < line.size(); ++pos) {
            if (line.at(pos).isNull())
                continue;
            if (underline.testBit(pos)) {
                if (underlineStart < 0)
                    underlineStart = output.size();
            } else {
                closeUnderline();
            }
            if (pos + 1 < line.size() && line.at(pos + 1).isNull())
                result.doubleWidthOffsets.append(output.size());
            output.append(line.at(pos));
        }
        closeUnderline();
        line.clear();
        underline.fill(false);
    };
    const auto beginLine = [&] {
        if (pageHeightPoints > 0 && verticalPosition >= pageHeightPoints && line.isEmpty()) {
            // Convert the previous line ending only when another line is needed.
            if (output.endsWith(QLatin1Char('\n')))
                output.back() = QLatin1Char('\f');
            verticalPosition = 0;
            pageRow = 0;
        }
    };
    auto nextLine = [&](QChar separator, bool keepColumn) {
        if (separator != QLatin1Char('\f'))
            beginLine();
        appendLine();
        output.append(separator);
        if (!keepColumn)
            column = 0;
        wordStart = column;
        if (separator == QLatin1Char('\f')) {
            pageRow = 0;
            verticalPosition = 0;
        } else {
            ++pageRow;
            verticalPosition += lineDensity > 0 ? lineDensity : 12;
        }
        ++lineCount;
    };
    auto addCharacter = [&](QChar character, qsizetype width) {
        if (width > lineWidth) {
            *error = QStringLiteral("A double-byte printer glyph is wider than the configured line.");
            return;
        }
        if (column + width > lineWidth)
            nextLine(QLatin1Char('\n'), false);
        beginLine();

        const qsizetype end = column + width;
        if (column < line.size() && width == 1 && character == QLatin1Char('_')) {
            const qsizetype glyph = line.at(column).isNull() ? column - 1 : column;
            if (!line.at(glyph).isSpace() && line.at(glyph) != character) {
                underline.setBit(glyph);
                column = end;
                wordStart = column;
                return;
            }
        }

        // Overwriting either half of a DBCS glyph clears the other half.
        // Leave an ordinary blank where the previous glyph extended beyond
        // the new one so already-positioned text retains its columns.
        if (column < line.size() && line.at(column).isNull()) {
            line[column - 1] = QLatin1Char(' ');
            underline.clearBit(column - 1);
        }
        if (end < line.size() && line.at(end).isNull()) {
            line[end] = QLatin1Char(' ');
            underline.clearBit(end);
        }
        if (end > line.size())
            line.resize(end, QLatin1Char(' '));

        line[column] = character;
        underline.clearBit(column);
        if (width == 2) {
            line[column + 1] = QChar::Null;
            underline.clearBit(column + 1);
        }
        column = end;
        if (character.isSpace() || character == QLatin1Char('_'))
            wordStart = column;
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
            addCharacter(character.isPrint() ? character : QLatin1Char(' '), shiftedOut ? 2 : 1);
        } else {
            switch (value) {
            case 0x00: // Null
            case 0x09: // Superscript. The text renderer keeps the base character.
            case 0x0a: // Repeat (no operation on 3812).
            case 0x2a: // Switch (no operation on 3812).
            case 0x2f: // Bell.
                break;
            case 0x23: { // Word Underscore.
                const qsizetype end = qMin(column, line.size());
                for (qsizetype pos = wordStart; pos < end; ++pos)
                    underline.setBit(pos);
                wordStart = column;
                break;
            }
            case 0x05: { // Horizontal tab.
                if (customTabStops) {
                    const auto next = std::upper_bound(tabStops.cbegin(), tabStops.cend(), column);
                    column = next != tabStops.cend() ? *next : column + 1;
                } else {
                    column = ((column / 8) + 1) * 8;
                }
                column = qMin(column, lineWidth);
                wordStart = column;
                break;
            }
            case 0x06: // Required new line.
            case 0x15: // New line.
            case 0x1e: // Record separator.
            case 0x33: // Index return (required new line).
                nextLine(QLatin1Char('\n'), false);
                break;
            case 0x0c: // Form feed.
            case 0x3a: // Required form feed.
                nextLine(QLatin1Char('\f'), false);
                break;
            case 0x0d: // Carrier return.
                column = 0;
                wordStart = column;
                break;
            case 0x0e: // Shift out.
            case 0x0f: // Shift in.
                if (m_dbcsEncoding.isEmpty())
                    *error = QStringLiteral("Double-byte data requires a 5553 printer session.");
                shiftedOut = value == 0x0e;
                break;
            case 0x16: // Backspace follows the active shift width.
                column = qMax<qsizetype>(0, column - (shiftedOut ? 2 : 1));
                wordStart = column;
                break;
            case 0x1a: // Unit backspace.
            case 0x36: // Numeric backspace.
                if (column > 0) --column;
                wordStart = column;
                break;
            case 0x25: // Line feed.
                nextLine(QLatin1Char('\n'), true);
                break;
            case 0x2b: { // SCS formatting control. Length includes itself.
                if (index + 2 >= m_data.size()) {
                    *error = QStringLiteral("Incomplete SCS formatting order.");
                    break;
                }
                const qsizetype length = byte(index + 2);
                if (!length || index + 2 + length > m_data.size()) {
                    *error = QStringLiteral("Incomplete SCS formatting order.");
                    break;
                }
                const auto code = byte(index + 1);
                const qsizetype parameters = index + 3;
                if (code == 0xc1 && length <= 2) { // Set Horizontal Format.
                    const int columns = length == 2 ? byte(parameters) : 0;
                    lineWidth = columns > 0 ? columns : 132;
                    if (column > lineWidth || line.size() > lineWidth)
                        *error = QStringLiteral("SCS horizontal format is narrower than the current line.");
                } else if (code == 0xc2 && length <= 2) { // Set Vertical Format.
                    beginLine();
                    if (pageRow != 0) {
                        *error = QStringLiteral("Unsupported SCS page length change within a page.");
                        break;
                    }
                    const int lines = length == 2 ? byte(parameters) : 0;
                    if (lineDensity == 0)
                        lineDensity = 12;
                    pageHeightPoints = (lines > 0 ? lines : 66) * lineDensity;
                    if (result.pageLengthStart < 0)
                        result.pageLengthStart = output.size();
                } else if (code == 0xc6 && (length == 1 || (length == 2 && byte(parameters) <= 0x55))) {
                    const int points = length == 2 ? byte(parameters) : 0;
                    lineDensity = points > 0 ? points : 12;
                } else if (code == 0xd2 && length >= 3 && byte(parameters) == 1) {
                    if (byte(parameters + 1) != 0 || (length - 3) % 3 != 0) {
                        *error = QStringLiteral("Unsupported SCS horizontal tab format. Column tab stops are supported.");
                        break;
                    }
                    QList<qsizetype> stops;
                    for (qsizetype pos = parameters + 2; pos < index + 2 + length; pos += 3) {
                        const auto stop = qFromBigEndian<quint16>(m_data.constData() + pos + 1);
                        if (stop == 0)
                            continue;
                        if (stop > maxLineColumns) {
                            *error = QStringLiteral("Unsupported SCS horizontal tab position.");
                            break;
                        }
                        stops.append(stop - 1);
                    }
                    std::sort(stops.begin(), stops.end());
                    tabStops = std::move(stops);
                    customTabStops = true;
                } else if (code != 0xc8) { // Set Graphic Error Action does not position text.
                    *error = QStringLiteral("Unsupported SCS formatting order 0x2b%1.").arg(code, 2, 16, QLatin1Char('0'));
                }
                index += 1 + length;
                break;
            }
            case 0x34: { // Print position (absolute/relative, horizontal/vertical).
                if (index + 2 >= m_data.size()) {
                    *error = QStringLiteral("Incomplete SCS print position.");
                    break;
                }
                const auto function = byte(++index);
                const qsizetype position = byte(++index);
                if (function == 0xc0 || function == 0xc8) {
                    const auto target = function == 0xc0 ? qMax<qsizetype>(0, position - 1) : column + position;
                    if (target >= lineWidth && (function == 0xc0 || position != 0)) {
                        *error = QStringLiteral("SCS horizontal print position extends beyond the line.");
                        break;
                    }
                    column = target;
                } else if (function == 0xc4 || function == 0x4c || function == 0xcc) {
                    beginLine();
                    const bool absolute = function == 0xc4;
                    const auto target = qMax<qsizetype>(0, position - 1);
                    const bool newPage = absolute && target < pageRow;
                    const auto rows = absolute ? target - (newPage ? 0 : pageRow) : position;
                    const int distance = lineDensity > 0 ? lineDensity : 12;
                    if (pageHeightPoints > 0 && rows > 0 &&
                        (newPage ? 0 : verticalPosition) + rows * distance >= pageHeightPoints) {
                        *error = QStringLiteral("SCS vertical print position extends beyond the page.");
                        break;
                    }
                    if (newPage)
                        nextLine(QLatin1Char('\f'), true);
                    for (qsizetype row = 0; row < rows && lineCount <= maxOutputLines; ++row)
                        nextLine(QLatin1Char('\n'), true);
                } else {
                    *error = QStringLiteral("Unsupported SCS print position.");
                }
                wordStart = column;
                break;
            }
            case 0x03: // ASCII transparency carries printer command bytes.
                *error = QStringLiteral("The selected print output cannot render the SCS ASCII Transparency command (ATRN, 0x03).");
                break;
            case 0x35: // Transparent binary data.
                *error = QStringLiteral("The selected print output cannot render the SCS Transparent command (TRN, 0x35).");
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
        result.lineDensities.clear();
        result.doubleWidthOffsets.clear();
        result.pageLengthStart = -1;
    }
}

} // namespace core::printing
