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

#include <QByteArray>
#include <QObject>
#include <QPoint>
#include <QRect>
#include <QVector>
#include <cstdint>

namespace ui::widgets {

// Screen cell attributes
struct CellAttributes {
    uint8_t color : 4;        // Color code (0-15)
    bool reverse : 1;         // Reverse video
    bool blink : 1;           // Blinking
    bool underline : 1;       // Underline
    bool protected_field : 1; // Protected field (read-only)
    bool modified : 1;        // Field has been modified
    bool nonDisplay : 1;      // Non-display (hidden, e.g. password fields)
    bool colSep : 1;          // Column separator (vertical line on left edge)
    uint8_t markerByte = 0;    // Attribute position (0x20–0x3F), or data (0)

    CellAttributes()
        : color(10), reverse(false), blink(false), underline(false),
          protected_field(false), modified(false), nonDisplay(false), colSep(false) {}
};

// Positional extended character buffer entries, independent of character writes.
struct ExtendedAttributes {
    uint8_t primary = 0;
    uint8_t foreground = 0;
    uint8_t ideographic = 0;
};

// Screen cell containing character and attributes
struct ScreenCell {
    uint8_t character; // EBCDIC character
    CellAttributes attributes;
    ExtendedAttributes extended;

    ScreenCell() : character(0x40) {} // Default to EBCDIC space
};

// Screen buffer for TN5250 display
class ScreenBuffer : public QObject {
    Q_OBJECT

  public:
    explicit ScreenBuffer(int rows = 24, int cols = 80, QObject *parent = nullptr);
    ~ScreenBuffer();

    // Dimensions
    int rows() const { return m_rows; }
    int cols() const { return m_cols; }
    void resize(int rows, int cols);

    // Cell access
    const QVector<ScreenCell> &cells() const { return m_buffer; }
    ScreenCell &cell(int row, int col);
    const ScreenCell &cell(int row, int col) const;
    uint8_t character(int row, int col) const;
    // The character as the screen shows it: a non-display (DSPATR(ND)) cell
    // reads as a blank. Use this for any text that leaves the screen (MCP,
    // agent, scripts); character() is the raw value the host is sent.
    uint8_t displayedCharacter(int row, int col) const;
    CellAttributes attributes(int row, int col) const;

    // Cursor management
    QPoint cursorPosition() const { return m_cursorPos; }
    void setCursorPosition(int row, int col);
    void setCursorPosition(const QPoint &pos);
    bool isCursorVisible() const { return m_cursorVisible; }
    void setCursorVisible(bool visible);

    // Field management
    struct Field {
        int startRow = 0;
        int startCol = 0;
        int length = 0;
        bool protected_field = false;
        bool modified = false;

        // FFW (Field Format Word) — parsed from SF order
        uint8_t ffw1 = 0;           // Raw FFW byte 1
        uint8_t ffw2 = 0;           // Raw FFW byte 2
        QByteArray controlWords;
        uint8_t shiftType = 0;      // FFW1 bits 5-7: field shift/data type
        bool bypass = false;        // FFW1 bit 2: tab skips this field
        bool autoEnter = false;     // FFW2 bit 0: auto-enter when field full
        bool fieldExitReq = false;  // FFW2 bit 1: field exit required
        bool monocase = false;      // FFW2 bit 2: uppercase only
        bool mandatoryEnter = false;// FFW2 bit 4: mandatory enter
        uint8_t rightAdjust = 0;    // FFW2 bits 5-7: right-adjust type
        bool hasFormatWord = true; // Output-only fields omit the FFW
        uint64_t guiConstructId = 0;
    };

    void setField(int row, int col, int length, bool protected_field, bool hasFormatWord = true);
    void setFieldFFW(int row, int col, uint8_t ffw1, uint8_t ffw2, const QByteArray &controlWords = {});
    Field getField(int row, int col) const;
    bool isInField(int row, int col) const;
    bool isProtected(int row, int col) const;
    QVector<Field> fields() const;
    void resetAllMDTFlags(bool includeBypass = true);
    QVector<Field> getModifiedFields() const;
    QByteArray getFieldData(const Field &field) const;
    // A field's data as sent to the host: trailing nulls stripped, other
    // nulls as blanks. A signed numeric field's sign position is not sent; a
    // '-' there sets the D zone of the last digit (5494 Functions Reference,
    // FFW "Signed numeric" and READ INPUT FIELDS)
    enum class InboundFieldFormat { Modified, ModifiedAlternate, FixedWidth };
    QByteArray getInboundFieldData(const Field &field,
                                  InboundFieldFormat format = InboundFieldFormat::Modified) const;
    QByteArray getOrderedInputData() const;
    // FFW shift type 7; the last position holds the sign
    static bool isSignedNumeric(const Field &field) { return field.shiftType == 7 && field.length >= 2; }
    // The positions the operator can type into: all but a signed numeric
    // field's sign position
    static int inputLength(const Field &field) { return field.length - (isSignedNumeric(field) ? 1 : 0); }
    // getFieldData() with non-display cells as blanks (see displayedCharacter())
    QByteArray getDisplayedFieldData(const Field &field) const;
    void markFieldModified(int row, int col);

    // Screen operations
    void clear();
    void clearRow(int row);
    void clearField(int row, int col);
    void scrollUp(int lines = 1);
    void scrollDown(int lines = 1);
    void scrollRegion(int topRow, int botRow, int lines, bool up);
    void clearFields();
    enum class GuiConstructKind { Window, SelectionField, ScrollBar };
    bool saveGuiConstruct(GuiConstructKind kind, QPoint origin, const QRect &area, bool pullDown = false);
    bool removeGuiConstruct(GuiConstructKind kind, QPoint origin, bool pullDown = false);
    bool removeAllGuiConstructs();
    uint64_t guiConstructAt(int row, int col) const;
    const QVector<Field> &logicalFields() const { return m_fields; }
    bool fieldIsActive(const Field &field) const;
    uint8_t fieldMarkerByte(const Field &field) const;

    // Save/restore entire screen state
    struct SavedState {
        QVector<ScreenCell> buffer;
        QVector<Field> fields;
        QPoint cursorPos;
        bool masterMdt = false;
        int rows;
        int cols;
    };
    SavedState saveState() const;
    void restoreState(const SavedState &state);

    // Write operations
    void writeChar(int row, int col, uint8_t ch);
    void copyFieldCharacter(int fromRow, int fromCol, int toRow, int toCol);
    void writeChar(int row, int col, uint8_t ch, const CellAttributes &attr);
    void writeString(int row, int col, const QByteArray &data, const CellAttributes &attr = CellAttributes());
    void eraseWrite(int row, int col, int length);
    void eraseWriteAlternate(int row, int col, int length);

    // Attribute operations
    void setAttributes(int row, int col, const CellAttributes &attr);
    void setColor(int row, int col, uint8_t color);
    void setReverse(int row, int col, bool reverse);
    void setBlink(int row, int col, bool blink);
    void setUnderline(int row, int col, bool underline);

    // Notify current cursor position to listeners even if unchanged
    void notifyCursor() { emit cursorMoved(m_cursorPos); }

  signals:
    void screenChanged();
    void cursorMoved(const QPoint &pos);
    void fieldChanged(int row, int col);

  private:
    int m_rows;
    int m_cols;
    QVector<ScreenCell> m_buffer;
    QPoint m_cursorPos;
    bool m_cursorVisible;
    QVector<Field> m_fields;
    bool m_masterMdt = false;
    struct GuiConstruct {
        GuiConstructKind kind;
        uint64_t id;
        QPoint origin;
        QRect area;
        bool pullDown;
        QVector<ScreenCell> underneath;
    };
    QVector<GuiConstruct> m_guiConstructs;
    uint64_t m_guiConstructSerial = 0;
    void removeGuiConstructAt(qsizetype position);

    void replaceCharacter(int row, int col, uint8_t ch);
    int index(int row, int col) const;
    bool isValidPosition(int row, int col) const;
    void updateField(int row, int col);
};

} // namespace ui::widgets
