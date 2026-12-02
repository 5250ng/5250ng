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

#include "tn5250_stream_renderer.h"
#include "tn5250/erase_to_address.h"
#include "tn5250/start_field.h"
#include "display_attributes.h"
#include "logger/logger.h"
#include "tn5250/protocol_constants.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer.h"

namespace ui::rendering {

namespace {

ui::widgets::CellAttributes displayAttributes(uint8_t byte) {
    const auto &entry = kAttributeTable[byte & 0x1F];
    ui::widgets::CellAttributes attributes;
    attributes.color = entry.color;
    attributes.reverse = entry.reverse;
    attributes.blink = entry.blink;
    attributes.underline = entry.underline;
    attributes.nonDisplay = entry.nonDisplay;
    attributes.colSep = entry.colSep;
    return attributes;
}

ui::widgets::CellAttributes markerAttributes(uint8_t byte) {
    auto attributes = displayAttributes(byte);
    attributes.protected_field = true;
    attributes.nonDisplay = true;
    attributes.markerByte = byte;
    return attributes;
}

// SC30-3533-04, pp. 15-14–15-16. The foreground shades are
// paired in the seven-color capability advertised by Query.
void applyExtendedAttributes(ui::widgets::CellAttributes &attributes,
                             uint8_t primary, uint8_t foreground) {
    constexpr uint8_t colors[] = {0, 9, 10, 11, 12, 13, 14, 15};
    if (foreground > kNormalExtendedAttribute)
        attributes.color = colors[(foreground & 0x0F) >> 1];
    if (primary > kNormalExtendedAttribute) {
        attributes.reverse = (primary & 0x01) != 0;
        attributes.underline = (primary & 0x04) != 0;
        attributes.blink = (primary & 0x08) != 0;
        attributes.colSep = (primary & 0x10) != 0;
        if (attributes.color != 0)
            attributes.color = (attributes.color & 0x07) | ((primary & 0x02) ? 0x08 : 0);
    }
}

} // namespace

TN5250StreamRenderer::TN5250StreamRenderer(ui::widgets::Q5250ScreenWidget *widget)
    : m_widget(widget) {}

void TN5250StreamRenderer::render(const QByteArray &data) {
    if (!m_widget || !m_widget->screenBuffer()) {
        return;
    }

    LOG_DEBUG(QString("[StreamRenderer] render: %1 bytes of display data").arg(data.size()));

    auto *screen = m_widget->screenBuffer();
    int currentRow = 0;
    int currentCol = 0;
    ui::widgets::CellAttributes currentAttr;
    int i = 0;
    int totalCells = screen->rows() * screen->cols();

    while (i < data.size()) {
        uint8_t byte = static_cast<uint8_t>(data[i]);

        // 5250 display orders are in the 0x00-0x3F range.
        // EBCDIC printable characters are 0x40-0xFF.
        if (byte >= 0x40) {
            // Regular EBCDIC character data - write to screen
            screen->writeChar(currentRow, currentCol, byte, currentAttr);
            currentCol++;
            if (currentCol >= screen->cols()) {
                currentCol = 0;
                currentRow++;
                if (currentRow >= screen->rows()) {
                    currentRow = screen->rows() - 1;
                }
            }
            i++;
            continue;
        }

        // Handle display orders (0x00-0x3F range)
        switch (byte) {
        case 0x11: { // SBA - Set Buffer Address
            if (i + 2 >= data.size()) {
                i = data.size();
                break;
            }
            currentRow = static_cast<uint8_t>(data[i + 1]) - 1;
            currentCol = static_cast<uint8_t>(data[i + 2]) - 1;
            if (currentRow < 0) currentRow = 0;
            if (currentCol < 0) currentCol = 0;
            if (currentRow >= screen->rows()) currentRow = screen->rows() - 1;
            if (currentCol >= screen->cols()) currentCol = screen->cols() - 1;
            LOG_DEBUG(QString("[StreamRenderer] SBA: row=%1 col=%2").arg(currentRow).arg(currentCol));
            i += 3;
            break;
        }

        case 0x1D: { // SF - Start Field
            const auto field = tn5250::protocol::readStartFieldHeader(
                reinterpret_cast<const uint8_t *>(data.constData() + i), data.size() - i);
            if (!field) {
                i = data.size();
                break;
            }
            const uint8_t ffw1 = field->hasFormatWord ? static_cast<uint8_t>(data[i + 1]) : 0;
            const uint8_t ffw2 = field->hasFormatWord ? static_cast<uint8_t>(data[i + 2]) : 0;
            const uint8_t attrByte = field->attribute;
            const int fieldLen = field->fieldLength;

            // Find the display attributes that were in effect before this SF
            // by scanning backwards from the current position for the last
            // attribute marker.  currentAttr is unreliable here because it
            // may carry stale attributes from a completely different field.
            uint8_t previousMarker = 0x20;
            const int sfAddress = currentRow * screen->cols() + currentCol;
            for (int addr = sfAddress - 1; addr >= 0; --addr) {
                const auto &cell = screen->cell(addr / screen->cols(), addr % screen->cols());
                if (cell.attributes.markerByte) {
                    previousMarker = cell.attributes.markerByte;
                    break;
                }
            }

            screen->writeChar(currentRow, currentCol, 0x40, markerAttributes(attrByte));

            // Advance past attribute byte position
            int nextAddr = currentRow * screen->cols() + currentCol + 1;
            int fieldStartRow = nextAddr / screen->cols();
            int fieldStartCol = nextAddr % screen->cols();

            // Register the field
            const bool isProtected = !field->hasFormatWord || (ffw1 & 0x20) != 0;
            LOG_DEBUG(QString("[StreamRenderer] SF: attrPos=(%1,%2) fieldStart=(%3,%4) len=%5"
                " ffw1=0x%6 ffw2=0x%7 prot=%8 bypass=%9 attr=0x%10")
                .arg(currentRow).arg(currentCol).arg(fieldStartRow).arg(fieldStartCol)
                .arg(fieldLen).arg(ffw1, 2, 16, QChar('0')).arg(ffw2, 2, 16, QChar('0'))
                .arg(isProtected).arg((ffw1 & 0x20) != 0)
                .arg(attrByte, 2, 16, QChar('0')));
            screen->setField(fieldStartRow, fieldStartCol, fieldLen, isProtected, field->hasFormatWord);
            if (field->hasFormatWord)
                screen->setFieldFFW(fieldStartRow, fieldStartCol, ffw1, ffw2,
                                    data.mid(i + 3, field->attributeOffset - 3));

            currentAttr = displayAttributes(attrByte);
            currentAttr.protected_field = isProtected;
            // A new field replaces any old attribute positions within its data.
            for (int addr = nextAddr; addr < nextAddr + fieldLen && addr < totalCells; ++addr) {
                auto &attributes = screen->cell(addr / screen->cols(), addr % screen->cols()).attributes;
                attributes.markerByte = 0;
                attributes.nonDisplay = !isProtected && currentAttr.nonDisplay;
            }

            // Restore the pre-SF attributes after the field.
            const int endAddr = nextAddr + fieldLen;
            if (endAddr < totalCells) {
                const int endRow = endAddr / screen->cols();
                const int endCol = endAddr % screen->cols();
                if (!screen->cell(endRow, endCol).attributes.markerByte)
                    screen->writeChar(endRow, endCol, 0x40, markerAttributes(previousMarker));
            }

            // The final pass applies output-field protection and visibility
            // to its bounded range, including data written by a later WTD.
            if (!field->hasFormatWord) {
                currentAttr.protected_field = false;
                currentAttr.nonDisplay = false;
            }

            currentRow = fieldStartRow;
            currentCol = fieldStartCol;
            i += static_cast<int>(field->size());
            break;
        }

        case 0x02: { // RA - Repeat to Address
            if (i + 3 >= data.size()) {
                i = data.size();
                break;
            }
            int targetRow = static_cast<uint8_t>(data[i + 1]) - 1;
            int targetCol = static_cast<uint8_t>(data[i + 2]) - 1;
            uint8_t fillChar = static_cast<uint8_t>(data[i + 3]);
            if (targetRow < 0) targetRow = 0;
            if (targetCol < 0) targetCol = 0;
            LOG_DEBUG(QString("[StreamRenderer] RA: from=(%1,%2) to=(%3,%4)")
                .arg(currentRow).arg(currentCol).arg(targetRow).arg(targetCol));
            i += 4;

            int currentAddr = currentRow * screen->cols() + currentCol;
            int targetAddr = targetRow * screen->cols() + targetCol;

            for (int addr = currentAddr; addr <= targetAddr && addr < totalCells; ++addr) {
                int r = addr / screen->cols();
                int c = addr % screen->cols();
                screen->writeChar(r, c, fillChar, currentAttr);
            }

            int nextAddr = targetAddr + 1;
            if (nextAddr < totalCells) {
                currentRow = nextAddr / screen->cols();
                currentCol = nextAddr % screen->cols();
            } else {
                currentRow = screen->rows() - 1;
                currentCol = screen->cols() - 1;
            }
            break;
        }

        case 0x03: { // EA - Erase to Address
            const auto size = tn5250::protocol::eraseToAddressOrderSize(
                reinterpret_cast<const uint8_t *>(data.constData() + i), data.size() - i);
            if (size == 0) {
                i = data.size();
                break;
            }
            int targetRow = static_cast<uint8_t>(data[i + 1]) - 1;
            int targetCol = static_cast<uint8_t>(data[i + 2]) - 1;
            if (targetRow < 0) targetRow = 0;
            if (targetCol < 0) targetCol = 0;
            LOG_DEBUG(QString("[StreamRenderer] EA: from=(%1,%2) to=(%3,%4)")
                .arg(currentRow).arg(currentCol).arg(targetRow).arg(targetCol));
            const QByteArrayView types(data.constData() + i + 4, size - 4);
            const bool clearAll = types.contains(static_cast<char>(0xFF));
            const bool clearDisplay = clearAll || types.contains(char(0));
            const bool clearPrimary = clearAll || types.contains(char(kExtendedPrimary));
            const bool clearForeground = clearAll || types.contains(char(kExtendedForeground));
            const bool clearIdeographic = clearAll || types.contains(char(kExtendedIdeographic));
            i += static_cast<int>(size);

            const int currentAddr = currentRow * screen->cols() + currentCol;
            const int targetAddr = targetRow * screen->cols() + targetCol;
            for (int addr = currentAddr; addr <= targetAddr && addr < totalCells; ++addr) {
                const int row = addr / screen->cols();
                const int col = addr % screen->cols();
                if (clearDisplay)
                    screen->writeChar(row, col, 0x40, ui::widgets::CellAttributes());
                auto &extended = screen->cell(row, col).extended;
                if (clearPrimary)
                    extended.primary = 0;
                if (clearForeground)
                    extended.foreground = 0;
                if (clearIdeographic)
                    extended.ideographic = 0;
            }

            int nextAddr = targetAddr + 1;
            if (nextAddr < totalCells) {
                currentRow = nextAddr / screen->cols();
                currentCol = nextAddr % screen->cols();
            } else {
                currentRow = screen->rows() - 1;
                currentCol = screen->cols() - 1;
            }
            break;
        }

        case 0x13: { // IC - Insert Cursor
            if (i + 2 >= data.size()) {
                i = data.size();
                break;
            }
            int icRow = static_cast<uint8_t>(data[i + 1]) - 1;
            int icCol = static_cast<uint8_t>(data[i + 2]) - 1;
            if (icRow < 0) icRow = 0;
            if (icCol < 0) icCol = 0;
            LOG_DEBUG(QString("[StreamRenderer] IC: row=%1 col=%2").arg(icRow).arg(icCol));
            screen->setCursorPosition(icRow, icCol);
            if (m_widget) {
                m_widget->setICAddress(icRow, icCol);
            }
            i += 3;
            break;
        }

        case 0x14: { // MC - Move Cursor
            if (i + 2 >= data.size()) {
                i = data.size();
                break;
            }
            int mcRow = static_cast<uint8_t>(data[i + 1]) - 1;
            int mcCol = static_cast<uint8_t>(data[i + 2]) - 1;
            if (mcRow < 0) mcRow = 0;
            if (mcCol < 0) mcCol = 0;
            LOG_DEBUG(QString("[StreamRenderer] MC: row=%1 col=%2").arg(mcRow).arg(mcCol));
            currentRow = mcRow;
            currentCol = mcCol;
            i += 3;
            break;
        }

        case 0x12: { // WEA - Write Extended Attribute
            if (i + 2 >= data.size()) {
                i = data.size();
                break;
            }
            const uint8_t type = static_cast<uint8_t>(data[i + 1]);
            const uint8_t value = static_cast<uint8_t>(data[i + 2]);
            i += 3;
            if (currentRow >= screen->rows() || currentCol >= screen->cols())
                break;

            // WEA writes the extended plane without advancing the address.
            // A null slot inherits from the preceding slot in that plane.
            auto &extended = screen->cell(currentRow, currentCol).extended;
            switch (type) {
            case kExtendedPrimary:
                if (value == 0 || (value >= 0x80 && value <= 0x9F))
                    extended.primary = value;
                break;
            case kExtendedForeground:
                if (value == 0 || (value >= 0x80 && value <= 0x8F))
                    extended.foreground = value;
                break;
            case kExtendedIdeographic:
                if (value == 0 || value == 0x80 || value == 0x81)
                    extended.ideographic = value;
                break;
            }
            break;
        }

        case 0x15: { // WDSF - Write to Display Structured Field
            if (i + 2 >= data.size()) {
                i = data.size();
                break;
            }
            int wdsfLen = (static_cast<uint8_t>(data[i + 1]) << 8) |
                           static_cast<uint8_t>(data[i + 2]);
            if (wdsfLen < 2) wdsfLen = 2;

            // Parse WDSF minor type if available
            int wdsfStart = i + 3; // Past order + 2-byte length
            int wdsfEnd = i + 1 + wdsfLen;
            if (wdsfEnd > data.size()) wdsfEnd = data.size();

            if (wdsfStart < wdsfEnd) {
                uint8_t wdsfType = static_cast<uint8_t>(data[wdsfStart]);
                LOG_DEBUG(QString("[StreamRenderer] WDSF: len=%1 type=0x%2")
                    .arg(wdsfLen).arg(wdsfType, 2, 16, QChar('0')));

                if (wdsfType == 0x51) {
                    // Create Window (0xD9/0x51)
                    // Parse window depth, width, and border characters
                    int wi = wdsfStart + 1;
                    // Flags byte
                    uint8_t wflags = (wi < wdsfEnd) ? static_cast<uint8_t>(data[wi++]) : 0;
                    Q_UNUSED(wflags);
                    // Reserved
                    if (wi < wdsfEnd) wi++;
                    // Window depth (rows) and width (cols)
                    uint8_t winDepth = (wi < wdsfEnd) ? static_cast<uint8_t>(data[wi++]) : 0;
                    uint8_t winWidth = (wi < wdsfEnd) ? static_cast<uint8_t>(data[wi++]) : 0;

                    LOG_DEBUG(QString("[StreamRenderer] WDSF CreateWindow: depth=%1 width=%2 at (%3,%4)")
                        .arg(winDepth).arg(winWidth).arg(currentRow).arg(currentCol));

                    if (winDepth > 0 && winWidth > 0) {
                        // Draw window borders
                        // Default border chars: TL='.', TR='.', BL=':', BR=':', H='-', V='|'
                        // EBCDIC: '-'=0x60, '|'=0x4F, '.'=0x4B, ':'=0x7A
                        uint8_t borderH = 0x60;  // '-'
                        uint8_t borderV = 0x4F;  // '|'
                        uint8_t borderTL = 0x4B; // '.'
                        uint8_t borderTR = 0x4B; // '.'
                        uint8_t borderBL = 0x7A; // ':'
                        uint8_t borderBR = 0x7A; // ':'

                        // Parse optional border presentation minor structure
                        while (wi + 1 < wdsfEnd) {
                            uint8_t minorLen = static_cast<uint8_t>(data[wi]);
                            uint8_t minorType = static_cast<uint8_t>(data[wi + 1]);
                            if (minorType == 0x01 && minorLen >= 8 && wi + minorLen <= wdsfEnd) {
                                // Border presentation - extract border characters
                                // Skip flags (2 bytes), then: TL, T, TR, L, R, BL, B, BR
                                int bci = wi + 4; // past len, type, 2 flag bytes
                                if (bci + 7 < wi + minorLen) {
                                    borderTL = static_cast<uint8_t>(data[bci]);
                                    borderH  = static_cast<uint8_t>(data[bci + 1]);
                                    borderTR = static_cast<uint8_t>(data[bci + 2]);
                                    borderV  = static_cast<uint8_t>(data[bci + 3]);
                                    // bci+4 = right border (same as left)
                                    borderBL = static_cast<uint8_t>(data[bci + 5]);
                                    // bci+6 = bottom border (same as top)
                                    borderBR = static_cast<uint8_t>(data[bci + 7]);
                                }
                            }
                            wi += minorLen;
                            if (minorLen == 0) break; // prevent infinite loop
                        }

                        // Top row - SBA already set the window start position
                        // Adjust for border: window top-left is (currentRow-1, currentCol-1)
                        int winStartRow = currentRow;
                        int winStartCol = currentCol;

                        ui::widgets::CellAttributes borderAttr;
                        borderAttr.color = 10; // Green borders
                        borderAttr.protected_field = true;

                        // Top border
                        if (winStartRow > 0) {
                            int borderRow = winStartRow - 1;
                            if (winStartCol > 0)
                                screen->writeChar(borderRow, winStartCol - 1, borderTL, borderAttr);
                            for (int c = 0; c < winWidth && winStartCol + c < screen->cols(); ++c)
                                screen->writeChar(borderRow, winStartCol + c, borderH, borderAttr);
                            if (winStartCol + winWidth < screen->cols())
                                screen->writeChar(borderRow, winStartCol + winWidth, borderTR, borderAttr);
                        }

                        // Side borders
                        for (int r = 0; r < winDepth && winStartRow + r < screen->rows(); ++r) {
                            int bRow = winStartRow + r;
                            if (winStartCol > 0)
                                screen->writeChar(bRow, winStartCol - 1, borderV, borderAttr);
                            if (winStartCol + winWidth < screen->cols())
                                screen->writeChar(bRow, winStartCol + winWidth, borderV, borderAttr);
                        }

                        // Bottom border
                        if (winStartRow + winDepth < screen->rows()) {
                            int borderRow = winStartRow + winDepth;
                            if (winStartCol > 0)
                                screen->writeChar(borderRow, winStartCol - 1, borderBL, borderAttr);
                            for (int c = 0; c < winWidth && winStartCol + c < screen->cols(); ++c)
                                screen->writeChar(borderRow, winStartCol + c, borderH, borderAttr);
                            if (winStartCol + winWidth < screen->cols())
                                screen->writeChar(borderRow, winStartCol + winWidth, borderBR, borderAttr);
                        }
                    }
                } else if (wdsfType == 0x5F) {
                    // Remove GUI Window (0xD9/0x5F)
                    LOG_DEBUG("[StreamRenderer] WDSF RemoveGUI");
                    // No action needed - host will redraw underlying screen
                } else {
                    LOG_DEBUG(QString("[StreamRenderer] WDSF: unhandled type 0x%1")
                        .arg(wdsfType, 2, 16, QChar('0')));
                }
            } else {
                LOG_DEBUG(QString("[StreamRenderer] WDSF: len=%1 (no type byte)").arg(wdsfLen));
            }

            i = wdsfEnd;
            break;
        }

        case 0x10: { // TD - Transparent Data
            if (i + 2 >= data.size()) {
                i = data.size();
                break;
            }
            uint16_t tdLen = (static_cast<uint16_t>(static_cast<uint8_t>(data[i + 1])) << 8) |
                              static_cast<uint16_t>(static_cast<uint8_t>(data[i + 2]));
            LOG_DEBUG(QString("[StreamRenderer] TD: %1 transparent bytes at (%2,%3)")
                .arg(tdLen).arg(currentRow).arg(currentCol));
            i += 3;
            for (uint16_t t = 0; t < tdLen && i < data.size(); t++) {
                uint8_t tdByte = static_cast<uint8_t>(data[i]);
                screen->writeChar(currentRow, currentCol, tdByte, currentAttr);
                currentCol++;
                if (currentCol >= screen->cols()) {
                    currentCol = 0;
                    currentRow++;
                    if (currentRow >= screen->rows()) {
                        currentRow = screen->rows() - 1;
                    }
                }
                i++;
            }
            break;
        }

        case 0x04: { // ESC - should not appear here (already stripped by Decoder)
            i += 2;
            break;
        }

        default: {
            if (byte == 0x00) {
                // Null character - write to screen (marks unused field positions)
                screen->writeChar(currentRow, currentCol, 0x00, currentAttr);
                currentCol++;
                if (currentCol >= screen->cols()) {
                    currentCol = 0;
                    currentRow++;
                    if (currentRow >= screen->rows()) {
                        currentRow = screen->rows() - 1;
                    }
                }
                i++;
                break;
            }
            if (byte >= 0x20 && byte <= 0x3F) {
                // Attribute indicator byte - occupies a display position (shown as blank).
                // Store the display attributes it defines in the marker cell so the
                // final inheritance pass can propagate them to subsequent cells.
                screen->writeChar(currentRow, currentCol, 0x40, markerAttributes(byte));
                currentAttr = displayAttributes(byte);
                LOG_DEBUG(QString("[StreamRenderer] AttrByte: 0x%1 at (%2,%3) color=%4 rev=%5 ul=%6 nonDisp=%7")
                    .arg(byte, 2, 16, QChar('0')).arg(currentRow).arg(currentCol)
                    .arg(currentAttr.color).arg(currentAttr.reverse).arg(currentAttr.underline)
                    .arg(currentAttr.nonDisplay));
                currentCol++;
                if (currentCol >= screen->cols()) {
                    currentCol = 0;
                    currentRow++;
                    if (currentRow >= screen->rows()) {
                        currentRow = screen->rows() - 1;
                    }
                }
                i++;
                break;
            }
            // Truly unrecognized control byte - skip silently
            i++;
            break;
        }
        }
    }

    resolveDisplayAttributes();
}

void TN5250StreamRenderer::resolveDisplayAttributes() {
    auto *screen = m_widget ? m_widget->screenBuffer() : nullptr;
    if (!screen)
        return;
    const int totalCells = screen->rows() * screen->cols();

    // Attribute inheritance pass - resolve display attributes from markers.
    // In 5250, attribute indicator bytes and SF attribute bytes are positional
    // markers: every subsequent cell inherits their display attributes until
    // the next marker.  This pass scans the entire screen left-to-right,
    // top-to-bottom (wrapping), propagating attributes from markers to the
    // data cells that follow them.
    {
        ui::widgets::CellAttributes inherited;
        // Seed from the last marker on screen (attributes wrap around).
        // Scan backwards to find it.
        for (int addr = totalCells - 1; addr >= 0; --addr) {
            int r = addr / screen->cols();
            int c = addr % screen->cols();
            const auto &sc = screen->cell(r, c);
            if (sc.attributes.markerByte) {
                inherited.color = sc.attributes.color;
                inherited.reverse = sc.attributes.reverse;
                inherited.blink = sc.attributes.blink;
                inherited.underline = sc.attributes.underline;
                inherited.colSep = sc.attributes.colSep;
                break;
            }
        }
        uint8_t extendedPrimary = 0;
        uint8_t extendedForeground = 0;
        for (int addr = 0; addr < totalCells; ++addr) {
            int r = addr / screen->cols();
            int c = addr % screen->cols();
            auto &sc = screen->cell(r, c);
            if (sc.extended.primary)
                extendedPrimary = sc.extended.primary;
            if (sc.extended.foreground)
                extendedForeground = sc.extended.foreground;
            if (sc.attributes.markerByte) {
                // Attribute marker - extract its display info for inheritance
                inherited.color = sc.attributes.color;
                inherited.reverse = sc.attributes.reverse;
                inherited.blink = sc.attributes.blink;
                inherited.underline = sc.attributes.underline;
                inherited.colSep = sc.attributes.colSep;
            } else {
                // Data cell - inherit display attributes from preceding marker
                sc.attributes.color = inherited.color;
                sc.attributes.reverse = inherited.reverse;
                sc.attributes.blink = inherited.blink;
                sc.attributes.underline = inherited.underline;
                sc.attributes.colSep = inherited.colSep;
                applyExtendedAttributes(sc.attributes, extendedPrimary, extendedForeground);
            }
        }
    }

    const int cols = screen->cols();
    for (const auto &field : screen->fields()) {
        if (field.hasFormatWord)
            continue;
        const int start = field.startRow * cols + field.startCol;
        const int markerAddress = (start + totalCells - 1) % totalCells;
        const auto &marker = screen->cell(markerAddress / cols, markerAddress % cols);
        const bool nonDisplay = displayAttributes(marker.attributes.markerByte).nonDisplay;
        for (int addr = start; addr < start + field.length && addr < totalCells; ++addr) {
            auto &attributes = screen->cell(addr / cols, addr % cols).attributes;
            attributes.protected_field = true;
            if (!attributes.markerByte)
                attributes.nonDisplay = nonDisplay;
        }
    }

    // Notify screen changed
    m_widget->update();
}

} // namespace ui::rendering
