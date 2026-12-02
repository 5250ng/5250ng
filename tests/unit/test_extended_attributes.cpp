// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "network/tn5250_qt/client/decoder_adapter.h"
#include "tn5250/protocol_constants.h"
#include "ui/rendering/tn5250_command_handler.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include <QtEndian>
#include <QtTest/QtTest>

using namespace tn5250::protocol;

namespace {

struct Terminal {
    ui::widgets::Q5250ScreenWidget widget;
    tn5250::client::DecoderAdapter decoder;
    ui::rendering::TN5250CommandHandler handler;

    Terminal() {
        handler.setDisplayWidget(&widget);
        handler.connectDecoder(&decoder);
    }

    void receive(uint8_t opcode, const QByteArray &payload) {
        QByteArray record = QByteArray::fromHex("000012A0000004000000") + payload;
        qToBigEndian<quint16>(record.size(), record.data());
        record[9] = static_cast<char>(opcode);
        decoder.parseData(record);
    }

    void write(const char *orders) {
        receive(GDS_OPCODE_PUT_GET, QByteArray::fromHex("04110000") + QByteArray::fromHex(orders));
    }
};

// Start with an underlined green marker. At B, select reversed blinking
// red. At C, continue primary attributes and change only foreground to
// white. At D, return both planes to the ordinary display attribute.
constexpr char sample[] = "11010124C112018B120388C212010012038EC3120180120380C4";

} // namespace

class TestExtendedAttributes : public QObject {
    Q_OBJECT

  private slots:
    void overridesArePositionalAndPersistAcrossRecords() {
        Terminal terminal;
        terminal.write(sample);
        auto *screen = terminal.widget.screenBuffer();
        QCOMPARE(screen->character(0, 1), uint8_t(0xC1));
        QVERIFY(screen->attributes(0, 1).underline);

        QCOMPARE(screen->character(0, 2), uint8_t(0xC2));
        QCOMPARE(uint8_t(screen->attributes(0, 2).color), uint8_t(12));
        QVERIFY(screen->attributes(0, 2).reverse);
        QVERIFY(screen->attributes(0, 2).blink);
        QVERIFY(!screen->attributes(0, 2).underline);

        QCOMPARE(screen->character(0, 3), uint8_t(0xC3));
        QCOMPARE(uint8_t(screen->attributes(0, 3).color), uint8_t(15));
        QVERIFY(screen->attributes(0, 3).reverse);
        QCOMPARE(screen->character(0, 4), uint8_t(0xC4));
        QCOMPARE(uint8_t(screen->attributes(0, 4).color), uint8_t(10));
        QVERIFY(screen->attributes(0, 4).underline);

        terminal.write("110103D1");
        QCOMPARE(screen->character(0, 2), uint8_t(0xD1));
        QCOMPARE(uint8_t(screen->attributes(0, 2).color), uint8_t(12));
        QVERIFY(screen->attributes(0, 2).reverse);

        // Clear only the foreground plane at B while retaining both data
        // and primary attributes. The next color position remains white.
        terminal.write("1101030301030203");
        QCOMPARE(screen->character(0, 2), uint8_t(0xD1));
        QCOMPARE(uint8_t(screen->attributes(0, 2).color), uint8_t(10));
        QVERIFY(screen->attributes(0, 2).reverse);
        QCOMPARE(uint8_t(screen->attributes(0, 3).color), uint8_t(15));

        terminal.write("1102011D27000212019FC5C6");
        QCOMPARE(screen->character(1, 1), uint8_t(0xC5));
        QCOMPARE(screen->displayedCharacter(1, 1), uint8_t(0x40));

        terminal.receive(GDS_OPCODE_PUT_GET, QByteArray::fromHex("0440"));
        terminal.write("110103D1");
        QCOMPARE(uint8_t(screen->attributes(0, 2).color), uint8_t(10));
        QVERIFY(!screen->attributes(0, 2).reverse);
    }

    void rollRecomputesAttributesAfterDroppingThePrecedingPosition() {
        Terminal terminal;
        terminal.write("110101120388C1110201C2");
        const auto *screen = terminal.widget.screenBuffer();
        QCOMPARE(uint8_t(screen->attributes(1, 0).color), uint8_t(12));

        // Rolling up moves B to the first row and discards the red
        // extended attribute on the previous first row.
        terminal.handler.onRollRequested(0, 1, 1, true);
        QCOMPARE(screen->character(0, 0), uint8_t(0xC2));
        QCOMPARE(uint8_t(screen->attributes(0, 0).color), uint8_t(10));
    }

    void queryAndReadScreenUseTheExtendedPlanes() {
        Terminal terminal;
        QByteArray query;
        terminal.handler.setSendGDSCallback([&](uint8_t, uint8_t, const QByteArray &data) {
            query = data;
        });
        terminal.receive(GDS_OPCODE_PUT_GET, QByteArray::fromHex("04F30004D970"));
        QCOMPARE(query.size(), ui::rendering::TN5250CommandHandler::kQueryReplySize);
        QCOMPARE(uint8_t(query[51]), uint8_t(0x05));
        QCOMPARE(uint8_t(query[52]) & 0xE0, 0);

        QByteArray reply;
        terminal.handler.setSendToHostCallback([&](const QByteArray &data) { reply = data; });
        // Read the same record's screen. Trailing nulls on row 1 are omitted.
        terminal.receive(GDS_OPCODE_PUT_GET, QByteArray::fromHex("04110000") +
            QByteArray::fromHex(sample) + QByteArray::fromHex("020150000464"));
        const auto firstRow = QByteArray::fromHex("24C110018B100388C210038EC3100180100380C4FF");
        QCOMPARE(reply.left(firstRow.size()), firstRow);
        QCOMPARE(reply.count(char(0xFF)), 24);

        QByteArray saved;
        terminal.handler.setSendGDSCallback([&](uint8_t, uint8_t opcode, const QByteArray &data) {
            if (opcode == GDS_OPCODE_SAVE_SCREEN)
                saved = data;
        });
        terminal.receive(GDS_OPCODE_SAVE_SCREEN, QByteArray::fromHex("04110000"));
        QVERIFY(saved.contains(QByteArray::fromHex("12018B120388C2")));
        terminal.receive(GDS_OPCODE_PUT_GET, QByteArray::fromHex("0440"));
        terminal.receive(GDS_OPCODE_RESTORE, saved);
        const auto *screen = terminal.widget.screenBuffer();
        QCOMPARE(uint8_t(screen->attributes(0, 2).color), uint8_t(12));
        QVERIFY(screen->attributes(0, 2).reverse);
        const auto expected = reply;
        reply.clear();
        terminal.receive(GDS_OPCODE_READ_SCREEN, QByteArray::fromHex("0464"));
        QCOMPARE(reply, expected);
    }
};

QTEST_MAIN(TestExtendedAttributes)
#include "test_extended_attributes.moc"
