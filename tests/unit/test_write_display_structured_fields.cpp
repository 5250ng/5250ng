// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "network/tn5250_qt/client/decoder_adapter.h"
#include "tn5250/protocol_constants.h"
#include "ui/rendering/tn5250_command_handler.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include <QtEndian>
#include <QtTest/QtTest>
#include <initializer_list>

namespace {

using namespace tn5250::protocol;

struct Terminal {
    ui::widgets::Q5250ScreenWidget widget;
    tn5250::client::DecoderAdapter decoder;
    ui::rendering::TN5250CommandHandler handler;

    Terminal() {
        handler.setDisplayWidget(&widget);
        handler.connectDecoder(&decoder);
    }

    void parse(uint8_t opcode, const QByteArray &payload) {
        auto record = QByteArray::fromHex("000012A0000004000000") + payload;
        record[9] = char(opcode);
        qToBigEndian<quint16>(record.size(), record.data());
        decoder.parseData(record);
    }

    void write(const QByteArray &orders) {
        parse(GDS_OPCODE_PUT_GET, QByteArray::fromHex("04110000") + orders);
    }
};

QByteArray bytes(std::initializer_list<char> data) {
    return QByteArray(data.begin(), data.size());
}

QByteArray at(uint8_t row, uint8_t col) {
    return bytes({char(ORDER_SBA), char(row), char(col)});
}

QByteArray field(uint8_t type, const QByteArray &body) {
    auto order = bytes({char(ORDER_WDSF), '\0', '\0', char(0xD9), char(type)});
    qToBigEndian<quint16>(4 + body.size(), order.data() + 1);
    return order + body;
}

QByteArray window(uint8_t depth = 2, uint8_t width = 3) {
    return field(0x51, bytes({'\0', '\0', '\0', char(depth), char(width)}) +
                        QByteArray::fromHex("0D01802028C1C2C3C4C5C6C7C8"));
}

QByteArray choice(uint8_t state, const QByteArray &text) {
    return bytes({char(5 + text.size()), char(0x10), char(state << 6), '\0', char(0x40)}) + text;
}

QByteArray selection(uint8_t type, uint8_t mode, uint8_t rows, uint8_t cols,
                     const QByteArray &choices) {
    QByteArray body(16, '\0');
    body[3] = char(type);
    body[5] = char(mode);
    body[9] = 4;
    body[10] = char(rows);
    body[11] = char(cols);
    body[12] = 1;
    return field(0x50, body + choices);
}

QByteArray scrollBar(bool horizontal) {
    QByteArray body(11, '\0');
    body[0] = horizontal ? char(0x80) : '\0';
    qToBigEndian<quint32>(100, body.data() + 2);
    qToBigEndian<quint32>(40, body.data() + 6);
    body[10] = horizontal ? 9 : 6;
    return field(0x53, body);
}

} // namespace

class TestWriteDisplayStructuredFields : public QObject {
    Q_OBJECT

  private slots:
    void windowUsesDistinctBorderCharactersAndRestoresUnderlyingCells() {
        Terminal terminal;
        const auto *screen = terminal.widget.screenBuffer();
        terminal.write(at(3, 5) + QByteArray::fromHex("E2") + at(3, 4) + window() +
                       at(4, 7) + QByteArray::fromHex("E6"));
        QCOMPARE(screen->character(2, 4), uint8_t(0xC1)); // Upper left after color byte
        QCOMPARE(screen->character(2, 5), uint8_t(0xC2));
        QCOMPARE(screen->character(2, 10), uint8_t(0xC3));
        QCOMPARE(screen->character(3, 4), uint8_t(0xC4));
        QCOMPARE(screen->character(3, 10), uint8_t(0xC5));
        QCOMPARE(screen->character(5, 4), uint8_t(0xC6));
        QCOMPARE(screen->character(5, 5), uint8_t(0xC7));
        QCOMPARE(screen->character(5, 10), uint8_t(0xC8));
        QCOMPARE(screen->character(3, 6), uint8_t(0xE6));
        QCOMPARE(uint8_t(screen->attributes(2, 4).color), uint8_t(12));

        terminal.write(at(3, 4) + field(0x59, QByteArray(3, '\0')));
        QCOMPARE(screen->character(2, 4), uint8_t(0xE2));
        QCOMPARE(screen->character(3, 6), uint8_t(0x40));
    }

    void selectionFieldsAndScrollBarsAppearAndAreRemoved() {
        Terminal terminal;
        const auto *screen = terminal.widget.screenBuffer();
        const auto labels = choice(0, QByteArray::fromHex("C1")) +
                            choice(1, QByteArray::fromHex("C2")) +
                            choice(2, QByteArray::fromHex("C3"));
        terminal.write(at(3, 5) + selection(0x12, 0x00, 2, 2, labels) +
                       at(7, 5) + selection(0x41, 0x30, 1, 3, labels) +
                       at(9, 5) + selection(0x01, 0xF0, 1, 3, labels + QByteArray::fromHex("080900050A203ACB")) +
                       at(11, 5) + scrollBar(true) + at(12, 20) + scrollBar(false));
        QCOMPARE(screen->character(2, 5), uint8_t(0x4B)); // Unselected indicator
        QCOMPARE(screen->character(2, 6), uint8_t(0xC1));
        QCOMPARE(screen->character(3, 5), uint8_t(0x61)); // Selected indicator
        QCOMPARE(screen->character(3, 6), uint8_t(0xC2));
        QCOMPARE(screen->character(2, 14), uint8_t(0xC3)); // Column-major
        QCOMPARE(uint8_t(screen->attributes(2, 14).color), uint8_t(9));
        QCOMPARE(screen->character(6, 5), uint8_t(0x4C)); // Left button bracket
        QCOMPARE(screen->character(8, 5), uint8_t(0xC1)); // Bare menu label
        QCOMPARE(screen->character(9, 5), uint8_t(0xCB)); // Requested menu separator
        QCOMPARE(screen->character(10, 5), uint8_t(0x4C)); // Horizontal bar left arrow
        QCOMPARE(screen->character(10, 11), uint8_t(0x6E));
        QCOMPARE(screen->character(11, 20), uint8_t(0xC1)); // Vertical bar up arrow

        terminal.write(at(7, 5) + field(0x58, QByteArray(2, '\0')) +
                       at(11, 5) + field(0x5B, QByteArray(2, '\0')));
        QCOMPARE(screen->character(6, 5), uint8_t(0x40));
        QCOMPARE(screen->character(10, 5), uint8_t(0x40));
        QCOMPARE(screen->character(3, 6), uint8_t(0xC2));
        terminal.write(field(0x5F, QByteArray(3, '\0')));
        QCOMPARE(screen->character(3, 6), uint8_t(0x40));
        QCOMPARE(screen->character(9, 5), uint8_t(0x40));
        QCOMPARE(screen->character(11, 20), uint8_t(0x40));
    }

    void removingAnOlderWindowPreservesAnOverlappingWindow() {
        Terminal terminal;
        const auto *screen = terminal.widget.screenBuffer();
        terminal.write(at(4, 8) + QByteArray::fromHex("E2") +
                       at(3, 5) + window(3, 12) + at(4, 7) + window());
        QCOMPARE(screen->character(3, 7), uint8_t(0xC1));
        terminal.write(at(3, 5) + field(0x59, QByteArray(3, '\0')));
        QCOMPARE(screen->character(3, 7), uint8_t(0xC1));
        terminal.write(at(4, 7) + field(0x59, QByteArray(3, '\0')));
        QCOMPARE(screen->character(3, 7), uint8_t(0xE2));
    }

    void windowNeverRevealsAnUncoveredPartOfAHiddenOutputField_data() {
        QTest::addColumn<bool>("updatedAttribute");
        QTest::newRow("hidden at definition") << false;
        QTest::newRow("hidden by a subsequent ordinary write") << true;
    }

    void windowNeverRevealsAnUncoveredPartOfAHiddenOutputField() {
        QFETCH(bool, updatedAttribute);
        Terminal terminal;
        const auto *screen = terminal.widget.screenBuffer();
        terminal.write(at(3, 5) + QByteArray::fromHex(updatedAttribute ? "1D20000A" : "1D27000A") +
                       QByteArray::fromHex("C1C2C3C4C5C6C7C8C9D1"));
        if (updatedAttribute)
            terminal.write(at(3, 5) + QByteArray::fromHex("27"));
        QCOMPARE(screen->displayedCharacter(2, 13), uint8_t(0x40));
        terminal.write(at(3, 5) + window());
        QCOMPARE(screen->character(2, 13), uint8_t(0xC9));
        QCOMPARE(screen->displayedCharacter(2, 13), uint8_t(0x40));
        QCOMPARE(screen->displayedCharacter(2, 5), uint8_t(0xC1)); // Visible window border

        Terminal restored;
        terminal.handler.setSendGDSCallback([&](uint8_t, uint8_t opcode, const QByteArray &payload) {
            QCOMPARE(opcode, GDS_OPCODE_SAVE_SCREEN);
            QVERIFY(!payload.contains(QByteArray::fromHex("C9D1")));
            restored.parse(GDS_OPCODE_RESTORE, payload);
        });
        terminal.parse(GDS_OPCODE_SAVE_SCREEN, QByteArray::fromHex("04110000"));
        QCOMPARE(restored.widget.screenBuffer()->displayedCharacter(2, 13), uint8_t(0x40));
        QCOMPARE(restored.widget.screenBuffer()->displayedCharacter(2, 5), uint8_t(0xC1));

        terminal.write(at(3, 5) + field(0x59, QByteArray(3, '\0')));
        QCOMPARE(screen->character(2, 5), uint8_t(0xC1));
        QCOMPARE(screen->displayedCharacter(2, 5), uint8_t(0x40));
        QCOMPARE(screen->displayedCharacter(2, 13), uint8_t(0x40));
    }

    void windowEntryFieldDoesNotReplaceTheBaseFormatTable() {
        Terminal terminal;
        const auto *screen = terminal.widget.screenBuffer();
        terminal.write(at(4, 6) + QByteArray::fromHex("1D4000200003C1C2C3"));
        QCOMPARE(screen->getField(3, 6).length, 3);
        terminal.write(at(3, 3) + window(3, 8) + at(4, 6) + QByteArray::fromHex("1D4080200002D1D2"));
        QCOMPARE(screen->getField(3, 6).length, 2);
        QVERIFY(screen->getField(3, 6).autoEnter);
        QCOMPARE(screen->character(3, 6), uint8_t(0xD1));
        terminal.write(at(3, 3) + field(0x59, QByteArray(3, '\0')));
        QCOMPARE(screen->getField(3, 6).length, 3);
        QVERIFY(!screen->getField(3, 6).autoEnter);
        QCOMPARE(screen->character(3, 6), uint8_t(0xC1));
    }

    void fieldCoveredByAWindowCannotReceiveInputUntilRevealed() {
        Terminal terminal;
        auto *screen = terminal.widget.screenBuffer();
        terminal.write(at(3, 3) + QByteArray::fromHex("1D4000200007D1D2D3D4D5D6D7"));
        screen->markFieldModified(2, 3);
        terminal.write(at(3, 5) + window());
        QVERIFY(screen->fields().isEmpty());
        QVERIFY(screen->getModifiedFields().isEmpty());
        QVERIFY(screen->isProtected(2, 3));
        terminal.write(at(3, 4) + field(0x54, QByteArray::fromHex("8000E2")));
        QCOMPARE(screen->character(2, 3), uint8_t(0xD1));
        QCOMPARE(screen->character(2, 5), uint8_t(0xC1)); // The window border stays intact
        terminal.write(at(3, 5) + field(0x59, QByteArray(3, '\0')));
        QCOMPARE(screen->fields().size(), 1);
        QCOMPARE(screen->getModifiedFields().size(), 1);
        QVERIFY(!screen->isProtected(2, 3));
        QCOMPARE(screen->character(2, 5), uint8_t(0xD3));
    }

    void numericChoiceFitsItsTextSizeAtTheScreenEdge() {
        Terminal terminal;
        const auto *screen = terminal.widget.screenBuffer();
        const auto label = QByteArray::fromHex("0810010040F1C1C2");
        terminal.write(at(3, 75) + selection(0x11, 0x84, 1, 1, label));
        QCOMPARE(screen->character(2, 75), uint8_t(0xF1));
        QCOMPARE(screen->character(2, 76), uint8_t(0x4B));
        QCOMPARE(screen->character(2, 77), uint8_t(0xC1));
        QCOMPARE(screen->character(2, 78), uint8_t(0xC2));
        QCOMPARE(screen->attributes(2, 79).markerByte, uint8_t(0x20));
    }

    void menuBarRowsFollowTheChoiceFlags() {
        Terminal terminal;
        const auto *screen = terminal.widget.screenBuffer();
        auto second = choice(0, QByteArray::fromHex("C2"));
        second[2] = char(0x20);
        terminal.write(at(3, 5) + selection(0x01, 0xF0, 1, 2,
                       choice(0, QByteArray::fromHex("C1")) + second));
        QCOMPARE(screen->character(2, 5), uint8_t(0xC1));
        QCOMPARE(screen->character(3, 5), uint8_t(0xC2));
    }

    void writeDataUpdatesAnEntryFieldWithoutLeakingHiddenValues() {
        Terminal terminal;
        const auto *screen = terminal.widget.screenBuffer();
        terminal.write(at(4, 5) + QByteArray::fromHex("1D4000270005C1C2C3C4C5") + at(4, 6) +
                       field(0x54, QByteArray::fromHex("8000E6E7")) +
                       at(6, 1) + QByteArray::fromHex("E8"));
        QCOMPARE(screen->character(3, 5), uint8_t(0xE6));
        QCOMPARE(screen->character(3, 6), uint8_t(0xE7));
        QCOMPARE(screen->character(3, 7), uint8_t(0x00));
        QCOMPARE(screen->displayedCharacter(3, 5), uint8_t(0x40));
        QVERIFY(!screen->getField(3, 5).modified);
        QCOMPARE(screen->character(5, 0), uint8_t(0xE8));

        terminal.write(at(4, 6) + field(0x54, QByteArray::fromHex("8000C1C2C3C4C5C6")));
        QCOMPARE(screen->character(3, 5), uint8_t(0xE6));
    }
};

QTEST_MAIN(TestWriteDisplayStructuredFields)
#include "test_write_display_structured_fields.moc"
