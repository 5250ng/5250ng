// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "network/tn5250_qt/client/decoder_adapter.h"
#include "ui/rendering/tn5250_command_handler.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "tn5250/protocol_constants.h"
#include <QtEndian>
#include <QtTest/QtTest>

namespace {

QByteArray gdsRecord(uint8_t opcode, const QByteArray &payload) {
    QByteArray record = QByteArray::fromHex("000012A0000004000000") + payload;
    qToBigEndian<quint16>(record.size(), record.data());
    record[9] = static_cast<char>(opcode);
    return record;
}

void present(ui::widgets::Q5250ScreenWidget &widget, const QByteArray &orders) {
    tn5250::client::DecoderAdapter decoder;
    ui::rendering::TN5250CommandHandler handler;
    handler.setDisplayWidget(&widget);
    handler.connectDecoder(&decoder);
    decoder.parseData(gdsRecord(tn5250::protocol::GDS_OPCODE_PUT_GET,
                                QByteArray::fromHex("04110000") + orders));
}

} // namespace

class TestStartField : public QObject {
    Q_OBJECT

  private slots:
    void startFieldPreservesFollowingTextAndOrders_data() {
        QTest::addColumn<QByteArray>("field");
        QTest::addColumn<bool>("protectedField");
        QTest::newRow("output-only field") << QByteArray::fromHex("1D200005") << true;
        QTest::newRow("input field") << QByteArray::fromHex("1D4000200005") << false;
        QTest::newRow("input field with control word") << QByteArray::fromHex("1D40008000200005") << false;
    }

    void startFieldPreservesFollowingTextAndOrders() {
        QFETCH(QByteArray, field);
        QFETCH(bool, protectedField);
        ui::widgets::Q5250ScreenWidget widget;
        // Position the attribute, write HELLO in the new field, then move
        // to the next row and write W.
        present(widget, QByteArray::fromHex("110101") + field + QByteArray::fromHex("C8C5D3D3D6110201E6"));
        auto *screen = widget.screenBuffer();
        QCOMPARE(screen->fields().size(), 1);
        QCOMPARE(screen->fields().first().startCol, 1);
        QCOMPARE(screen->fields().first().length, 5);
        QCOMPARE(screen->fields().first().protected_field, protectedField);
        QByteArray text;
        for (int col = 1; col <= 5; ++col)
            text.append(static_cast<char>(screen->displayedCharacter(0, col)));
        QCOMPARE(text, QByteArray::fromHex("C8C5D3D3D6"));
        QCOMPARE(screen->displayedCharacter(1, 0), uint8_t(0xE6));
    }

    void firstCellFieldConsumesNoScreenAttribute() {
        using namespace tn5250::protocol;
        ui::widgets::Q5250ScreenWidget widget;
        tn5250::client::DecoderAdapter decoder;
        ui::rendering::TN5250CommandHandler handler;
        handler.setDisplayWidget(&widget);
        handler.connectDecoder(&decoder);
        decoder.parseData(gdsRecord(GDS_OPCODE_PUT_GET,
            QByteArray::fromHex("041100001101001D4800260003C1C2C304520000")));
        auto *screen = widget.screenBuffer();
        QCOMPARE(screen->getField(0, 0).length, 3);
        QVERIFY(!screen->isProtected(0, 0));
        QVERIFY(screen->isProtected(0, 3));
        QCOMPARE(screen->getFieldData(screen->getField(0, 0)), QByteArray::fromHex("C1C2C3"));
        for (int col = 0; col <= 3; ++col) {
            QCOMPARE(screen->attributes(0, col).markerByte, uint8_t(0));
            QVERIFY(!screen->attributes(0, col).underline);
        }

        widget.moveCursor(0, 0);
        widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);
        QSignalSpy reply(&widget, &ui::widgets::Q5250ScreenWidget::inputReady);
        widget.dispatchMappedAction(core::MappedAction::Enter);
        QCOMPARE(reply.size(), 1);
        QCOMPARE(reply.takeFirst().first().toByteArray(), QByteArray::fromHex("0101F1110101C1C2C3"));

        const QByteArray saved = handler.buildSaveScreenResponse();
        QVERIFY(saved.contains(QByteArray::fromHex("1101001D4800200003")));
        decoder.parseData(gdsRecord(GDS_OPCODE_RESTORE, saved));
        QCOMPARE(screen->getFieldData(screen->getField(0, 0)), QByteArray::fromHex("C1C2C3"));
        QVERIFY(!screen->isProtected(0, 0));
    }

    void hostSetMdtReturnsUneditedField() {
        ui::widgets::Q5250ScreenWidget widget;
        QSignalSpy reply(&widget, &ui::widgets::Q5250ScreenWidget::inputReady);
        present(widget, QByteArray::fromHex("1101011D4800200003C104520000"));
        QVERIFY(widget.screenBuffer()->getField(0, 1).modified);
        widget.moveCursor(0, 1);
        widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);
        widget.dispatchMappedAction(core::MappedAction::Enter);
        QCOMPARE(reply.size(), 1);
        QCOMPARE(reply.takeFirst().first().toByteArray(), QByteArray::fromHex("0102F1110102C14040"));
    }

    void saveRestoreKeepsCurrentMdtFlags() {
        using namespace tn5250::protocol;
        ui::widgets::Q5250ScreenWidget widget;
        tn5250::client::DecoderAdapter decoder;
        ui::rendering::TN5250CommandHandler handler;
        handler.setDisplayWidget(&widget);
        handler.connectDecoder(&decoder);
        decoder.parseData(gdsRecord(GDS_OPCODE_PUT_GET,
            QByteArray::fromHex("041100001101011D4800200003C11102011D4000200003C2")));

        auto *screen = widget.screenBuffer();
        screen->resetAllMDTFlags();
        screen->markFieldModified(1, 1);
        QByteArray saved;
        handler.setSendGDSCallback([&](uint8_t, uint8_t, const QByteArray &payload) {
            saved = payload;
        });
        decoder.parseData(gdsRecord(GDS_OPCODE_SAVE_SCREEN, QByteArray::fromHex("04110000")));
        QVERIFY(!saved.isEmpty());
        decoder.parseData(gdsRecord(GDS_OPCODE_RESTORE, saved));

        QCOMPARE(screen->fields().size(), 2);
        QVERIFY(!screen->getField(0, 1).modified);
        QVERIFY(screen->getField(1, 1).modified);
    }

    void transparentInputPreservesNulls() {
        ui::widgets::Q5250ScreenWidget widget;
        ui::rendering::TN5250CommandHandler handler;
        handler.setDisplayWidget(&widget);
        handler.handleRawScreenData(QByteArray::fromHex("1102011D40008000840020000410000400C10000"));
        const auto *screen = widget.screenBuffer();
        const auto field = screen->getField(1, 1);
        QCOMPARE(field.controlWords, QByteArray::fromHex("80008400"));
        QCOMPARE(screen->getInboundFieldData(field), QByteArray::fromHex("00C10000"));
    }

    void writeDisplayClearsOnlyModifiedFields_data() {
        QTest::addColumn<int>("cc1");
        QTest::addColumn<bool>("keepsMdt");
        QTest::newRow("clear modified") << 0x80 << true;
        QTest::newRow("clear modified and reset MDT") << 0xC0 << false;
    }

    void writeDisplayClearsOnlyModifiedFields() {
        QFETCH(int, cc1);
        QFETCH(bool, keepsMdt);
        ui::widgets::Q5250ScreenWidget widget;
        present(widget, QByteArray::fromHex("1101011D4800200003C11102011D4000200003C2"));
        tn5250::client::DecoderAdapter decoder;
        ui::rendering::TN5250CommandHandler handler;
        handler.setDisplayWidget(&widget);
        handler.connectDecoder(&decoder);
        QByteArray command = QByteArray::fromHex("04110000");
        command[2] = static_cast<char>(cc1);
        decoder.parseData(gdsRecord(tn5250::protocol::GDS_OPCODE_PUT_GET, command));
        auto *screen = widget.screenBuffer();
        QCOMPARE(screen->character(0, 1), uint8_t(0x00));
        QCOMPARE(screen->character(1, 1), uint8_t(0xC2));
        QCOMPARE(screen->getField(0, 1).modified, keepsMdt);
        QVERIFY(!screen->getField(1, 1).modified);
    }

    void outputFieldCanPrecedeGraphics() {
        ui::widgets::Q5250ScreenWidget widget;
        const QByteArray outputField = QByteArray::fromHex("1101011D200004");
        const QByteArray graphic = QByteArray::fromHex("FF93B041A04040404A41644072425640599295");
        present(widget, outputField + graphic);
        QCOMPARE(widget.screenBuffer()->fields().size(), 1);
        QVERIFY(widget.screenBuffer()->fields().first().protected_field);
        QVERIFY(widget.gddmGraphicsVisible());
        QCOMPARE(widget.gddmGraphicsPlane().pixelColor(0, 277), QColor(Qt::red));
    }

    void readInputUsesMasterMdtAndFixedScreenOrder() {
        ui::widgets::Q5250ScreenWidget widget;
        // Define the later field first, then an earlier one with nulls.
        tn5250::client::DecoderAdapter decoder;
        ui::rendering::TN5250CommandHandler handler;
        handler.setDisplayWidget(&widget);
        handler.connectDecoder(&decoder);
        decoder.parseData(gdsRecord(tn5250::protocol::GDS_OPCODE_PUT_GET,
            QByteArray::fromHex("041100001102051D4000200003C240401101011D4000200003C10000")));
        QSignalSpy reply(&widget, &ui::widgets::Q5250ScreenWidget::inputReady);
        const auto pressEnter = [&] {
            decoder.parseData(gdsRecord(tn5250::protocol::GDS_OPCODE_PUT_GET, QByteArray::fromHex("04420000")));
            widget.moveCursor(0, 1);
            widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);
            widget.dispatchMappedAction(core::MappedAction::Enter);
        };
        pressEnter();
        QCOMPARE(reply.size(), 1);
        QCOMPARE(reply.takeFirst().first().toByteArray(), QByteArray::fromHex("0102F1"));

        auto *screen = widget.screenBuffer();
        screen->markFieldModified(1, 5);
        // Keep the NULs explicit regardless of how Enter touches the cursor field.
        screen->writeChar(0, 2, 0x00);
        screen->writeChar(0, 3, 0x00);
        pressEnter();
        QCOMPARE(reply.size(), 1);
        QCOMPARE(reply.takeFirst().first().toByteArray(), QByteArray::fromHex("0102F1C14040C24040"));

        screen->resetAllMDTFlags();
        pressEnter();
        QCOMPARE(reply.size(), 1);
        QCOMPARE(reply.takeFirst().first().toByteArray(), QByteArray::fromHex("0102F1"));
    }

    void outputFieldCanHidePreviouslyWrittenCells() {
        ui::widgets::Q5250ScreenWidget widget;
        present(widget, QByteArray::fromHex("110102C1C21101011D270002"));
        auto *screen = widget.screenBuffer();
        QCOMPARE(screen->character(0, 1), uint8_t(0xC1));
        QCOMPARE(screen->displayedCharacter(0, 1), uint8_t(0x40));
        QCOMPARE(screen->displayedCharacter(0, 2), uint8_t(0x40));
    }

    void readImmediateSendsZeroAidAndLeavesPendingRead() {
        using namespace tn5250::protocol;
        ui::widgets::Q5250ScreenWidget widget;
        tn5250::client::DecoderAdapter decoder;
        ui::rendering::TN5250CommandHandler handler;
        handler.setDisplayWidget(&widget);
        handler.connectDecoder(&decoder);
        decoder.parseData(gdsRecord(GDS_OPCODE_PUT_GET,
            QByteArray::fromHex("041100001102051D4000200003C240401101011D4000200003C1404004420000")));
        widget.moveCursor(0, 0);
        QByteArray response;
        handler.setSendToHostCallback([&](const QByteArray &bytes) { response = bytes; });

        const QByteArray read = gdsRecord(GDS_OPCODE_PUT_GET, QByteArray::fromHex("0472"));
        decoder.parseData(read);
        QCOMPARE(response, QByteArray::fromHex("010100"));

        widget.screenBuffer()->markFieldModified(0, 1);
        response.clear();
        decoder.parseData(read);
        QCOMPARE(response, QByteArray::fromHex("010100C14040C24040"));
        QCOMPARE(widget.readType(), uint8_t(0x42));
        QVERIFY(widget.screenBuffer()->getField(0, 1).modified);
    }

    void applyReadControlsOnceAfterSendingAid_data() {
        QTest::addColumn<QByteArray>("read");
        QTest::addColumn<QByteArray>("response");
        QTest::newRow("input fields") << QByteArray::fromHex("04424009") << QByteArray::fromHex("0102F1C14040");
        QTest::newRow("MDT fields") << QByteArray::fromHex("04524009") << QByteArray::fromHex("0102F1110102C14040");
        QTest::newRow("MDT alternate") << QByteArray::fromHex("04824009") << QByteArray::fromHex("0102F1110102C14040");
    }

    void applyReadControlsOnceAfterSendingAid() {
        using namespace tn5250::protocol;
        QFETCH(QByteArray, read);
        QFETCH(QByteArray, response);
        ui::widgets::Q5250ScreenWidget widget;
        tn5250::client::DecoderAdapter decoder;
        ui::rendering::TN5250CommandHandler handler;
        handler.setDisplayWidget(&widget);
        handler.connectDecoder(&decoder);
        auto *screen = widget.screenBuffer();
        decoder.parseData(gdsRecord(GDS_OPCODE_PUT_GET, QByteArray::fromHex("041100001101011D4800200003C1")));
        widget.moveCursor(0, 1);
        widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);

        decoder.parseData(gdsRecord(GDS_OPCODE_PUT_GET, read));
        QVERIFY(screen->getField(0, 1).modified);
        QVERIFY(!widget.messageWaiting());
        QByteArray sent;
        bool modifiedAtSend = false;
        connect(&widget, &ui::widgets::Q5250ScreenWidget::inputReady, this, [&](const QByteArray &payload) {
            sent = payload;
            modifiedAtSend = screen->getField(0, 1).modified;
        });
        widget.dispatchMappedAction(core::MappedAction::Enter);
        QCOMPARE(sent, response);
        QVERIFY(modifiedAtSend);
        QVERIFY(!screen->getField(0, 1).modified);
        QVERIFY(widget.messageWaiting());
        QCOMPARE(widget.keyboardState(), ui::widgets::KeyboardState::Unlocked);

        screen->markFieldModified(0, 1);
        widget.dispatchMappedAction(core::MappedAction::Enter);
        QVERIFY(screen->getField(0, 1).modified);
        QCOMPARE(widget.keyboardState(), ui::widgets::KeyboardState::Locked);
    }

    void restoreReinstatesPendingReadAndControls() {
        using namespace tn5250::protocol;
        ui::widgets::Q5250ScreenWidget widget;
        tn5250::client::DecoderAdapter decoder;
        ui::rendering::TN5250CommandHandler handler;
        handler.setDisplayWidget(&widget);
        handler.connectDecoder(&decoder);
        decoder.parseData(gdsRecord(GDS_OPCODE_PUT_GET,
            QByteArray::fromHex("041100001101011D4800200003C113010204424009")));
        const QByteArray saved = handler.buildSaveScreenResponse();
        decoder.parseData(gdsRecord(GDS_OPCODE_PUT_GET, QByteArray::fromHex("0440")));
        QCOMPARE(widget.readType(), uint8_t(CC_READ_MDT_FIELDS));
        decoder.parseData(gdsRecord(GDS_OPCODE_RESTORE, saved));
        QCOMPARE(widget.readType(), uint8_t(CC_READ_INPUT_FIELDS));

        QSignalSpy reply(&widget, &ui::widgets::Q5250ScreenWidget::inputReady);
        widget.dispatchMappedAction(core::MappedAction::Enter);
        QCOMPARE(reply.size(), 1);
        QCOMPARE(reply.takeFirst().first().toByteArray(), QByteArray::fromHex("0102F1C14040"));
        QVERIFY(!widget.screenBuffer()->getField(0, 1).modified);
        QVERIFY(widget.messageWaiting());
    }

    void readMdtAlternatePreservesLeadingAndEmbeddedNulls() {
        using namespace tn5250::protocol;
        ui::widgets::Q5250ScreenWidget widget;
        tn5250::client::DecoderAdapter decoder;
        ui::rendering::TN5250CommandHandler handler;
        handler.setDisplayWidget(&widget);
        handler.connectDecoder(&decoder);
        decoder.parseData(gdsRecord(GDS_OPCODE_PUT_GET,
            QByteArray::fromHex("041100001101011D480020000600C100C200001102011D4000200003C3")));
        widget.moveCursor(1, 1);
        QByteArray immediate;
        handler.setSendToHostCallback([&](const QByteArray &response) { immediate = response; });
        const auto read = [&](const char *bytes) {
            decoder.parseData(gdsRecord(GDS_OPCODE_PUT_GET, QByteArray::fromHex(bytes)));
        };

        read("04420000");
        read("0483");
        QCOMPARE(immediate, QByteArray::fromHex("02020011010200C100C2"));
        QCOMPARE(widget.readType(), uint8_t(CC_READ_INPUT_FIELDS));

        read("04820000");
        QCOMPARE(widget.readType(), uint8_t(CC_READ_MDT_FIELDS_ALT));
        QSignalSpy reply(&widget, &ui::widgets::Q5250ScreenWidget::inputReady);
        const auto pressEnter = [&] {
            widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);
            widget.dispatchMappedAction(core::MappedAction::Enter);
        };
        pressEnter();
        QCOMPARE(reply.size(), 1);
        QCOMPARE(reply.takeFirst().first().toByteArray(), QByteArray::fromHex("0202F111010200C100C2"));

        read("04520000");
        pressEnter();
        QCOMPARE(reply.size(), 1);
        QCOMPARE(reply.takeFirst().first().toByteArray(), QByteArray::fromHex("0202F111010240C140C2"));
    }

    void saveRestoreKeepsOutputFieldsAndHiddenData() {
        using namespace tn5250::protocol;
        ui::widgets::Q5250ScreenWidget widget;
        tn5250::client::DecoderAdapter decoder;
        ui::rendering::TN5250CommandHandler handler;
        handler.setDisplayWidget(&widget);
        handler.connectDecoder(&decoder);
        const auto writeDisplay = [&](const char *orders) {
            decoder.parseData(gdsRecord(GDS_OPCODE_PUT_GET,
                QByteArray::fromHex("04110000") + QByteArray::fromHex(orders)));
        };

        // A visible underlined output field, a visible ordinary input field,
        // and a hidden output field updated in a later record.
        writeDisplay("1101011D260002C8C91102011D4000200003C1C21103011D270002");
        writeDisplay("110302C3C4110401E6");

        auto *screen = widget.screenBuffer();
        const auto attributes = handler.buildReadScreenResponse(true);
        QCOMPARE(attributes.mid(0, 3), QByteArray::fromHex("26C8C9"));
        QCOMPARE(attributes.mid(screen->cols() * 2, 3), QByteArray::fromHex("27C3C4"));
        QCOMPARE(screen->displayedCharacter(2, 1), uint8_t(0x40));
        QCOMPARE(screen->displayedCharacter(3, 0), uint8_t(0xE6));

        QByteArray saved;
        uint8_t responseOpcode = 0;
        handler.setSendGDSCallback([&](uint8_t, uint8_t opcode, const QByteArray &payload) {
            responseOpcode = opcode;
            saved = payload;
        });
        decoder.parseData(gdsRecord(GDS_OPCODE_SAVE_SCREEN, QByteArray::fromHex("04110000")));
        QCOMPARE(responseOpcode, GDS_OPCODE_SAVE_SCREEN);
        QVERIFY(saved.contains(QByteArray::fromHex("1D260002C8C9")));
        QVERIFY(saved.contains(QByteArray::fromHex("1D270002C3C4")));
        decoder.parseData(gdsRecord(GDS_OPCODE_RESTORE, saved));

        QCOMPARE(screen->fields().size(), 3);
        QVERIFY(screen->isProtected(0, 1));
        QVERIFY(!screen->isProtected(1, 1));
        QVERIFY(screen->isProtected(2, 1));
        QVERIFY(screen->attributes(0, 1).underline);
        QCOMPARE(screen->character(2, 1), uint8_t(0xC3));
        QCOMPARE(screen->character(2, 2), uint8_t(0xC4));
        QCOMPARE(screen->displayedCharacter(2, 1), uint8_t(0x40));
        QCOMPARE(screen->displayedCharacter(3, 0), uint8_t(0xE6));
    }
};

QTEST_MAIN(TestStartField)
#include "test_start_field.moc"
