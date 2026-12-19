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
#include "write_display_structured_field.h"
#include "tn5250/write_display_structured_field.h"
#include "tn5250/erase_to_address.h"
#include "tn5250/start_field.h"
#include "display_attributes.h"
#include "logger/logger.h"
#include "tn5250/protocol_constants.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer.h"

namespace ui::rendering {

namespace {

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

void TN5250StreamRenderer::resetRecordWriteAddress() {
    if (m_recordWriteState)
        beginRecord();
}

bool TN5250StreamRenderer::render(const QByteArray &data) {
    if (!m_widget || !m_widget->screenBuffer()) {
        return false;
    }

    LOG_DEBUG(QString("[StreamRenderer] render: %1 bytes of display data").arg(data.size()));

    auto *screen = m_widget->screenBuffer();
    // Separate writes in one record share the address and attributes that
    // were previously carried by a single combined display stream.
    WriteState write = m_recordWriteState.value_or(WriteState{});
    int &currentRow = write.row;
    int &currentCol = write.column;
    auto &currentAttr = write.attributes;
    int i = 0;
    int totalCells = screen->rows() * screen->cols();
    bool guiChanged = false;
    bool cursorOverride = false;
    std::optional<QPoint> cursorMove;

    while (i < data.size()) {
        uint8_t byte = static_cast<uint8_t>(data[i]);
        const bool startFieldAtOrigin = write.beforeOrigin && byte == 0x1D;
        write.beforeOrigin = false;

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
            write.beforeOrigin = currentRow == 0 && currentCol == -1;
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

            // RFC 1205 section 5.2: SBA (1,0) followed by SF
            // discards the attribute and begins the field at (1,1).
            if (!startFieldAtOrigin)
                screen->writeChar(currentRow, currentCol, 0x40, markerAttributes(attrByte));

            int nextAddr = startFieldAtOrigin ? 0 : sfAddress + 1;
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

            if (!startFieldAtOrigin)
                currentAttr = displayAttributes(attrByte);
            else
                currentAttr.nonDisplay = false;
            currentAttr.protected_field = isProtected;
            // A new field replaces any old attribute positions within its data.
            const auto fieldOwner = screen->guiConstructAt(fieldStartRow, fieldStartCol);
            for (int addr = nextAddr; addr < nextAddr + fieldLen && addr < totalCells; ++addr) {
                if (screen->guiConstructAt(addr / screen->cols(), addr % screen->cols()) != fieldOwner)
                    continue;
                auto &cell = screen->cell(addr / screen->cols(), addr % screen->cols());
                auto &attributes = cell.attributes;
                if (attributes.markerByte && cell.character == attributes.markerByte)
                    cell.character = 0x40;
                attributes.markerByte = 0;
                attributes.nonDisplay = !isProtected && currentAttr.nonDisplay;
            }

            // Restore the pre-SF attributes after the field.
            const int endAddr = nextAddr + fieldLen;
            if (!startFieldAtOrigin && endAddr < totalCells) {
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
            if (icRow < screen->rows() && icCol < screen->cols())
                cursorMove.reset();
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
            const int mcRow = static_cast<uint8_t>(data[i + 1]) - 1;
            const int mcCol = static_cast<uint8_t>(data[i + 2]) - 1;
            if (mcRow >= 0 && mcRow < screen->rows() && mcCol >= 0 && mcCol < screen->cols()) {
                cursorMove = QPoint(mcCol, mcRow);
                cursorOverride = true;
            }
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
            const auto size = tn5250::protocol::writeDisplayStructuredFieldOrderSize(
                reinterpret_cast<const uint8_t *>(data.constData() + i), data.size() - i);
            if (size == 0) {
                i = data.size();
                break;
            }
            guiChanged |= writeDisplayStructuredField(*screen, QPoint(currentCol, currentRow),
                                                       QByteArrayView(data.constData() + i + 1, size - 1));
            i += static_cast<int>(size);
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
                const auto field = screen->getField(currentRow, currentCol);
                const bool editable = field.length > 0 && !field.protected_field;
                auto attributes = markerAttributes(byte);
                attributes.protected_field = !editable;
                screen->writeChar(currentRow, currentCol, editable ? byte : 0x40, attributes);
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

    if (m_recordWriteState)
        *m_recordWriteState = write;
    resolveDisplayAttributes();
    if (cursorMove)
        screen->setCursorPosition(*cursorMove);
    if (guiChanged)
        emit screen->screenChanged();
    return cursorOverride;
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
    for (const auto &field : screen->logicalFields()) {
        if (field.hasFormatWord)
            continue;
        const int start = field.startRow * cols + field.startCol;
        // A window can cover the SF marker while some protected text stays
        // outside. Use that field's own attribute while its marker is covered.
        const bool nonDisplay = displayAttributes(screen->fieldMarkerByte(field)).nonDisplay;
        for (int addr = start; addr < start + field.length && addr < totalCells; ++addr) {
            if (screen->guiConstructAt(addr / cols, addr % cols) != field.guiConstructId)
                continue;
            auto &attributes = screen->cell(addr / cols, addr % cols).attributes;
            attributes.protected_field = true;
            if (!attributes.markerByte)
                attributes.nonDisplay = nonDisplay;
        }
    }

    m_widget->update();
}

} // namespace ui::rendering
