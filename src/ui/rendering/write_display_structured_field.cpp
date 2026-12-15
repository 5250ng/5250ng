// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "write_display_structured_field.h"
#include "display_attributes.h"
#include <QSignalBlocker>
#include <QtEndian>
#include <array>
#include <optional>

namespace ui::rendering {
namespace {

using ui::widgets::ScreenBuffer;
using Kind = ScreenBuffer::GuiConstructKind;

constexpr uint8_t kSpace = 0x40;
constexpr uint8_t kDefaultAttribute = 0x20;

uint8_t byte(QByteArrayView data, qsizetype index) {
    return static_cast<uint8_t>(data[index]);
}

uint8_t attributeOr(uint8_t value, uint8_t fallback) {
    return (value & 0xE0) == 0x20 ? value : fallback;
}

std::optional<QVector<QByteArrayView>> minorFields(QByteArrayView field, qsizetype start) {
    if (start > field.size())
        return std::nullopt;
    QVector<QByteArrayView> result;
    for (qsizetype offset = start; offset < field.size();) {
        const auto length = byte(field, offset);
        if (length < 2 || length > field.size() - offset)
            return std::nullopt;
        result.append(field.sliced(offset, length));
        offset += length;
    }
    return result;
}

void put(ScreenBuffer &screen, int row, int col, uint8_t character, uint8_t marker = 0) {
    ui::widgets::ScreenCell cell;
    cell.character = character;
    cell.attributes.protected_field = true;
    if (marker)
        cell.attributes = markerAttributes(marker);
    screen.cell(row, col) = cell;
}

void putMarker(ScreenBuffer &screen, int row, int col, uint8_t marker) {
    put(screen, row, col, kSpace, marker);
}

uint8_t precedingAttribute(const ScreenBuffer &screen, int row, int col) {
    const int first = row * screen.cols() + col;
    const int count = screen.rows() * screen.cols();
    for (int offset = 0; offset < count; ++offset) {
        const int address = (first + count - offset) % count;
        const auto marker = screen.attributes(address / screen.cols(), address % screen.cols()).markerByte;
        if (marker)
            return marker;
    }
    return kDefaultAttribute;
}

// SC30-3533-04 pp. 15-35–15-41. Rows inside the window have two
// attribute cells and one border glyph on each side of the usable width.
bool createWindow(ScreenBuffer &screen, QPoint origin, QByteArrayView field) {
    if (field.size() < 9)
        return false;
    const auto minors = minorFields(field, 9);
    if (!minors)
        return false;

    const int depth = byte(field, 7);
    const int width = byte(field, 8);
    const bool pullDown = (byte(field, 4) & 0x40) != 0;
    const QRect area(origin, QSize(width + 6, depth + 2));
    if (depth < 1 || width < 1 || !screen.saveGuiConstruct(Kind::Window, origin, area, pullDown))
        return false;

    uint8_t borderAttr = 0x3A; // Blue on a color display.
    // Upper left, top, upper right, left, right, lower left, bottom, lower right.
    std::array<uint8_t, 8> border = {0x4B, 0x4B, 0x4B, 0x7A, 0x7A, 0x7A, 0x4B, 0x7A};
    if (!minors->isEmpty() && byte(minors->front(), 1) == 0x01) {
        const auto presentation = minors->front();
        if (presentation.size() >= 5)
            borderAttr = attributeOr(byte(presentation, 4), borderAttr);
        for (qsizetype i = 5; i < presentation.size() && i < 13; ++i) {
            if (const auto custom = byte(presentation, i))
                border[i - 5] = custom;
        }
    }

    // Preserve the attribute that applied immediately to the right of each
    // row before drawing the window. Capture them before any row changes.
    QVector<uint8_t> rightAttributes;
    for (int row = area.top(); row <= area.bottom(); ++row)
        rightAttributes.append(precedingAttribute(screen, row, area.right()));

    for (int row = area.top(); row <= area.bottom(); ++row) {
        const bool top = row == area.top();
        const bool bottom = row == area.bottom();
        putMarker(screen, row, area.left(), borderAttr);
        put(screen, row, area.left() + 1, top ? border[0] : bottom ? border[5] : border[3]);
        if (!top && !bottom) {
            putMarker(screen, row, area.left() + 2, kDefaultAttribute);
            for (int col = area.left() + 3; col < area.right() - 2; ++col)
                put(screen, row, col, kSpace);
            putMarker(screen, row, area.right() - 2, borderAttr);
        } else if (!top || !pullDown) {
            for (int col = area.left() + 2; col < area.right() - 1; ++col)
                put(screen, row, col, top ? border[1] : border[6]);
        }
        put(screen, row, area.right() - 1, top ? border[2] : bottom ? border[7] : border[4]);
        putMarker(screen, row, area.right(), rightAttributes[row - area.top()]);
    }

    for (const auto minor : *minors) {
        if (byte(minor, 1) != 0x10 || minor.size() <= 6)
            continue;
        const auto flags = byte(minor, 2);
        const bool footer = (flags & 0x20) != 0;
        if (pullDown && !footer)
            continue;
        const int row = footer ? area.bottom() : area.top();
        const auto textAttr = attributeOr(byte(minor, 4), 0);
        const int textSize = qMin(width, int(minor.size() - 6));
        const int span = textSize + (textAttr ? 2 : 0);
        const int start = area.left() + 2;
        const int available = width + 2;
        const int offset = (flags & 0xC0) == 0x40 ? available - span
                         : (flags & 0xC0) == 0x80 ? 0 : (available - span) / 2;
        int col = start + offset;
        if (textAttr)
            putMarker(screen, row, col++, textAttr);
        for (int i = 0; i < textSize; ++i)
            put(screen, row, col++, byte(minor, 6 + i));
        if (textAttr)
            putMarker(screen, row, col, borderAttr);
    }
    return true;
}

struct ScrollBarStyle {
    uint8_t ends = 0x23;
    uint8_t shaft = 0x23;
    uint8_t first;
    uint8_t last;
    uint8_t empty;
    uint8_t slider = 0x5C; // *
};

ScrollBarStyle scrollBarStyle(const QVector<QByteArrayView> &minors, bool horizontal) {
    ScrollBarStyle style{0x23, 0x23, uint8_t(horizontal ? 0x4C : 0xC1),
                         uint8_t(horizontal ? 0x6E : 0xE5), uint8_t(horizontal ? 0x60 : kSpace)};
    for (const auto minor : minors) {
        if (byte(minor, 1) != 0x03)
            continue;
        if (minor.size() > 4)
            style.ends = attributeOr(byte(minor, 4), style.ends);
        if (minor.size() > 6)
            style.shaft = attributeOr(byte(minor, 6), style.shaft);
        auto assign = [minor](uint8_t &destination, qsizetype index) {
            if (minor.size() > index && byte(minor, index))
                destination = byte(minor, index);
        };
        assign(style.first, 7);
        assign(style.last, 8);
        assign(style.empty, 9);
        assign(style.slider, 10);
        break;
    }
    return style;
}

void drawScrollBar(ScreenBuffer &screen, QRect area, bool horizontal, quint32 total,
                   quint32 position, const ScrollBarStyle &style) {
    const int length = horizontal ? area.width() - 2 : area.height();
    const bool arrows = horizontal || length >= 5;
    const int shaftLength = length - (arrows ? 2 : 0);
    const quint64 view = horizontal ? area.width() : area.height();
    const int slider = qMax(1, int(quint64(shaftLength) * view / total));
    const int offset = total > view ? int(quint64(shaftLength - slider) * position / (total - view)) : 0;
    if (horizontal) {
        putMarker(screen, area.top(), area.left(), style.ends);
        putMarker(screen, area.top(), area.right(), kDefaultAttribute);
    }
    for (int i = 0; i < length; ++i) {
        const bool first = arrows && i == 0;
        const bool last = arrows && i == length - 1;
        const int shaftPosition = i - (arrows ? 1 : 0);
        const bool inSlider = shaftPosition >= offset && shaftPosition < offset + slider;
        const auto glyph = first ? style.first : last ? style.last : inSlider ? style.slider : style.empty;
        if (horizontal) {
            put(screen, area.top(), area.left() + 1 + i, glyph);
        } else {
            const int row = area.top() + i;
            putMarker(screen, row, area.left(), first || last ? style.ends : style.shaft);
            put(screen, row, area.left() + 1, glyph);
            putMarker(screen, row, area.right(), kDefaultAttribute);
        }
    }
}

// SC30-3533-04 Table 15-25.
bool defineScrollBar(ScreenBuffer &screen, QPoint origin, QByteArrayView field) {
    if (field.size() < 15)
        return false;
    const auto minors = minorFields(field, 15);
    if (!minors)
        return false;
    const bool horizontal = (byte(field, 4) & 0x80) != 0;
    const int length = byte(field, 14);
    const auto total = qFromBigEndian<quint32>(field.data() + 6);
    const auto position = qFromBigEndian<quint32>(field.data() + 10);
    const QRect area(origin, horizontal ? QSize(length, 1) : QSize(3, length));
    if (length < (horizontal ? 7 : 3) || quint64(position) + length > total ||
        !screen.saveGuiConstruct(Kind::ScrollBar, origin, area))
        return false;
    drawScrollBar(screen, area, horizontal, total, position, scrollBarStyle(*minors, horizontal));
    return true;
}

struct Choice {
    QByteArrayView text;
    QByteArrayView number;
    int state;
    bool newRow;
    bool noBox;
};

struct MenuSeparator {
    QRect area;
    uint8_t attribute;
    uint8_t glyph;
};

std::optional<MenuSeparator> menuSeparator(const QVector<QByteArrayView> &minors, int row) {
    for (const auto minor : minors) {
        if (byte(minor, 1) != 0x09 || minor.size() < 5)
            continue;
        const int first = byte(minor, 3) - 1;
        const int last = byte(minor, 4) - 1;
        if (first < 0 || last <= first)
            return std::nullopt;
        const bool marker = (byte(minor, 2) & 0x40) == 0;
        const uint8_t chosen = minor.size() > 6 ? attributeOr(byte(minor, 6), 0x3A) : 0x3A;
        const uint8_t glyph = minor.size() > 7 && byte(minor, 7) ? byte(minor, 7) : 0x60;
        return MenuSeparator{QRect(QPoint(first, row), QPoint(last, row)), uint8_t(marker ? chosen : 0), glyph};
    }
    return std::nullopt;
}

std::optional<Choice> readChoice(QByteArrayView minor, int textSize) {
    if (minor.size() < 5)
        return std::nullopt;
    const uint8_t flags = byte(minor, 2);
    const int state = flags >> 6;
    const int numberSize = flags & 0x03;
    const int numberStart = 5 + int(bool(flags & 0x08)) + int(bool(flags & 0x04));
    const int textStart = numberStart + numberSize;
    if (state == 3 || numberSize == 3 || textStart > minor.size())
        return std::nullopt;
    return Choice{minor.sliced(textStart, qMin(qsizetype(textSize), minor.size() - textStart)),
                  minor.sliced(numberStart, numberSize), state, bool(flags & 0x20), bool(byte(minor, 3) & 0x04)};
}

// SC30-3533-04 Tables 15-18–15-23. Choices occupy a column before the
// next column starts. Menu bars lay out variable-width labels by row.
bool defineSelectionField(ScreenBuffer &screen, QPoint origin, QByteArrayView field) {
    if (field.size() < 20)
        return false;
    const uint8_t selectionType = byte(field, 7);
    const bool menu = selectionType == 0x01;
    const bool buttons = selectionType == 0x41 || selectionType == 0x51;
    const bool ordinary = selectionType == 0x11 || selectionType == 0x12 || selectionType == 0x21 ||
                          selectionType == 0x22 || selectionType == 0x31 || selectionType == 0x32;
    const bool scroll = (byte(field, 5) & 0x80) != 0;
    const auto minors = minorFields(field, scroll ? 28 : 20);
    const int textSize = byte(field, 13);
    const int rows = byte(field, 14);
    const int columns = byte(field, 15);
    const int padding = byte(field, 16);
    if ((!menu && !buttons && !ordinary) || !minors || !textSize || (!menu && !rows) || !columns)
        return false;

    const bool choiceIndicator = ordinary && (byte(field, 9) & 0xF0) == 0;
    const bool boxed = buttons && (byte(field, 9) & 0xF0) != 0xF0;
    const bool numeric = ordinary && (byte(field, 9) & 0xF0) == 0x80;
    const int numberWidth = numeric ? ((byte(field, 9) & 0x07) == 5 ? 2 : 1) : 0;
    const bool padNumber = (byte(field, 5) & 0x40) != 0;
    const int prefixWidth = numeric ? numberWidth + 1 + int(padNumber) : int(choiceIndicator || boxed);
    const int contentSize = textSize - (numeric ? prefixWidth : boxed ? 2 : 0);
    if (contentSize < 0)
        return false;

    QVector<Choice> choices;
    std::array<uint8_t, 3> choiceAttributes = {0x20, 0x22, 0x3A};
    std::array<uint8_t, 2> indicators = {uint8_t(buttons ? 0x4C : 0x4B), uint8_t(buttons ? 0x6E : 0x61)};
    for (const auto minor : *minors) {
        switch (byte(minor, 1)) {
        case 0x10:
            if (minor.size() < 5)
                return false;
            if (byte(minor, 4) & 0x40) {
                const auto choice = readChoice(minor, contentSize);
                if (!choice)
                    return false;
                choices.append(*choice);
            }
            break;
        case 0x01:
            if (minor.size() < 3 || !(byte(minor, 2) & 0x40))
                break;
            for (int i = 0; i < 3; ++i) {
                const int attrIndex = 10 + i * 2;
                if (minor.size() > attrIndex)
                    choiceAttributes[i] = attributeOr(byte(minor, attrIndex), choiceAttributes[i]);
            }
            break;
        case 0x02:
            for (qsizetype i = 0; i < 2; ++i) {
                if (minor.size() > 3 + i && byte(minor, 3 + i))
                    indicators[i] = byte(minor, 3 + i);
            }
            break;
        }
    }

    if (choices.isEmpty() || choices.size() > (menu ? columns : rows * columns))
        return false;
    const int slot = textSize + 2 + int(choiceIndicator);
    const int choicesWidth = columns * slot + (columns - 1) * padding;
    QVector<QRect> areas;
    QRect selectionArea;
    int menuRow = 0;
    int menuCol = 0;
    for (qsizetype i = 0; i < choices.size(); ++i) {
        const auto &choice = choices[i];
        if (menu && choice.newRow && i > 0) {
            ++menuRow;
            menuCol = 0;
        }
        const int left = menu ? menuCol : int(i / rows) * (slot + padding);
        const int top = menu ? menuRow : int(i % rows);
        const int width = menu ? int(choice.text.size()) + 2 : slot;
        if (!menu && top >= rows)
            return false;
        const QRect area(origin + QPoint(left, top), QSize(width, 1));
        areas.append(area);
        selectionArea = selectionArea.united(area);
        menuCol += width + padding;
    }
    if (!menu)
        selectionArea = QRect(origin, QSize(choicesWidth + (scroll ? 2 : 0), rows));
    const auto separator = menu ? menuSeparator(*minors, selectionArea.bottom() + 1) : std::nullopt;
    const QRect constructArea = separator ? selectionArea.united(separator->area) : selectionArea;

    const auto total = scroll ? qFromBigEndian<quint32>(field.data() + 20) : 0;
    const auto position = scroll ? qFromBigEndian<quint32>(field.data() + 24) : 0;
    if ((scroll && (menu || quint64(position) + rows > total)) ||
        !screen.saveGuiConstruct(Kind::SelectionField, origin, constructArea))
        return false;

    for (int row = selectionArea.top(); row <= selectionArea.bottom(); ++row)
        for (int col = selectionArea.left(); col <= selectionArea.right(); ++col)
            put(screen, row, col, kSpace);
    for (qsizetype i = 0; i < choices.size(); ++i) {
        const auto &choice = choices[i];
        const auto &area = areas[i];
        const int row = area.top();
        int col = area.left();
        putMarker(screen, row, col++, choiceAttributes[choice.state]);
        if (numeric) {
            for (int j = 0; j < numberWidth; ++j)
                put(screen, row, col++, j < choice.number.size() ? byte(choice.number, j) : kSpace);
            const auto separator = byte(field, 17);
            put(screen, row, col++, separator ? separator : 0x4B);
            if (padNumber)
                ++col;
        } else if (choiceIndicator || boxed) {
            const auto indicator = choiceIndicator && choice.state == 2 ? uint8_t(0x5C)
                : boxed && choice.noBox ? kSpace : indicators[choiceIndicator && choice.state == 1 ? 1 : 0];
            put(screen, row, col++, indicator);
        }
        for (qsizetype j = 0; j < choice.text.size(); ++j)
            put(screen, row, col++, byte(choice.text, j));
        if (boxed && !choice.noBox)
            put(screen, row, area.right() - 1, indicators[1]);
        putMarker(screen, row, area.right(), kDefaultAttribute);
    }
    if (scroll) {
        const QRect bar(origin + QPoint(choicesWidth - 1, 0), QSize(3, rows));
        drawScrollBar(screen, bar, false, total, position, scrollBarStyle(*minors, false));
    }
    if (separator) {
        const int row = separator->area.top();
        int first = separator->area.left();
        int last = separator->area.right();
        if (separator->attribute) {
            putMarker(screen, row, first++, separator->attribute);
            putMarker(screen, row, last--, kDefaultAttribute);
        }
        for (int col = first; col <= last; ++col)
            put(screen, row, col, separator->glyph);
    }
    return true;
}

// SC30-3533-04 Table 15-27. The field data is contiguous for a normal
// entry field. The operation fills the remainder with nulls and leaves MDT alone.
bool writeEntryField(ScreenBuffer &screen, QPoint origin, QByteArrayView field) {
    if (field.size() <= 6 || (byte(field, 4) & 0x80) == 0)
        return false;
    const auto entry = screen.getField(origin.y(), origin.x());
    const auto data = field.sliced(6);
    const int start = origin.y() * screen.cols() + origin.x();
    if (!entry.hasFormatWord || entry.protected_field || entry.bypass || data.size() > entry.length ||
        origin != QPoint(entry.startCol, entry.startRow) || start + entry.length > screen.cols() * screen.rows())
        return false;
    for (const char value : data) {
        const auto ch = static_cast<uint8_t>(value);
        if ((ch & 0xE0) == 0x20 || ch == 0xFF)
            return false;
    }
    const QSignalBlocker batch(&screen);
    for (int i = 0; i < entry.length; ++i) {
        const int address = start + i;
        screen.writeChar(address / screen.cols(), address % screen.cols(),
                         i < data.size() ? byte(data, i) : 0);
    }
    return true;
}

} // namespace

bool writeDisplayStructuredField(ScreenBuffer &screen, QPoint origin, QByteArrayView field) {
    constexpr uint8_t displayClass = 0xD9;
    if (field.size() < 4 || byte(field, 2) != displayClass ||
        !QRect(0, 0, screen.cols(), screen.rows()).contains(origin))
        return false;

    switch (byte(field, 3)) {
    case 0x50: return defineSelectionField(screen, origin, field);
    case 0x51: return createWindow(screen, origin, field);
    case 0x53: return defineScrollBar(screen, origin, field);
    case 0x54: return writeEntryField(screen, origin, field);
    case 0x58: return field.size() == 6 && screen.removeGuiConstruct(Kind::SelectionField, origin);
    case 0x59: return field.size() == 7 && screen.removeGuiConstruct(Kind::Window, origin, byte(field, 4) & 0x40);
    case 0x5B: return field.size() == 6 && screen.removeGuiConstruct(Kind::ScrollBar, origin);
    case 0x5F: return field.size() == 7 && screen.removeAllGuiConstructs();
    default: return false;
    }
}

} // namespace ui::rendering
