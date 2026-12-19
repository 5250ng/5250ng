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

#include "core/ebcdic.h"
#include "network/tn5250_qt/client/decoder_adapter.h"
#include "ui/rendering/tn5250_command_handler.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer_adapter.h"
#include <5250script/script_executor.h>
#include <5250script/script_parser.h>
#include <QtTest/QtTest>

using ui::rendering::TN5250CommandHandler;
using ui::widgets::KeyboardState;
using ui::widgets::Q5250ScreenWidget;

// Regression tests for issue #238: a record holding WTD (CC2 = unlock)
// followed by Write Error Code (a DDS ERRMSG) left the keyboard unlocked,
// because the WTD's CC2 was applied at the end of the record, after the
// Write Error Code had locked it.
class TestWriteErrorCodeLock : public QObject {
    Q_OBJECT

    Q5250ScreenWidget *m_widget = nullptr;
    TN5250CommandHandler *m_handler = nullptr;

    // Exercise the fallback for an error while a keyboard unlock is pending.
    void receiveWtdThenErrorCode(const QByteArray &errorData) {
        m_handler->onControlCharactersReceived(0x00, 0x08);
        m_handler->onWriteErrorCode(errorData);
        m_handler->handleRawScreenData(QByteArray());
    }

    static QByteArray ebcdic(const char *text) { return core::EBCDIC::stringToEBCDIC(text); }

  private slots:
    void init() {
        m_widget = new Q5250ScreenWidget();
        m_widget->setScreenSize(24, 80);
        m_handler = new TN5250CommandHandler(this);
        m_handler->setDisplayWidget(m_widget);
        auto *screen = m_widget->screenBuffer();
        screen->setField(4, 9, 5, false);
        screen->setFieldFFW(4, 9, 0x40, 0x00);
        m_widget->setKeyboardState(KeyboardState::Locked);
    }
    void cleanup() {
        delete m_handler;
        delete m_widget;
    }

    void errorCodeAfterUnlockStaysErrorLocked() {
        receiveWtdThenErrorCode(ebcdic("Error message test 50"));
        QCOMPARE(m_widget->keyboardState(), KeyboardState::ErrorLocked);
        // The cursor stays visible, as on a real terminal
        QVERIFY(m_widget->screenBuffer()->isCursorVisible());
        // Typing is refused until Reset
        auto *screen = m_widget->screenBuffer();
        screen->setCursorPosition(4, 9);
        const uint8_t before = screen->cell(4, 9).character;
        m_widget->dispatchCharacter('x');
        QCOMPARE(screen->cell(4, 9).character, before);
    }

    void chainedWritesApplyFieldChangesBeforeUnlock() {
        tn5250::client::DecoderAdapter decoder;
        m_handler->connectDecoder(&decoder);

        m_widget->screenBuffer()->markFieldModified(4, 9);
        // The first WTD writes A into the input field. The next WTD has
        // no data and asks to null that field before unlocking the keyboard.
        decoder.parseData(QByteArray::fromHex("001612a0000004000002"
                                              "0411000011050ac1"
                                              "04118008"));
        QCOMPARE(m_widget->screenBuffer()->character(4, 9), uint8_t(0x00));
        QCOMPARE(m_widget->keyboardState(), KeyboardState::Unlocked);
    }

    void moveCursorPreservesWriteAndInsertCursorAddresses() {
        tn5250::client::DecoderAdapter decoder;
        m_handler->connectDecoder(&decoder);
        const auto writeDisplay = [&](const char *bytes) {
            QByteArray record = QByteArray::fromHex("000012a0000004000002");
            record.append(QByteArray::fromHex(bytes));
            record[0] = static_cast<char>(record.size() >> 8);
            record[1] = static_cast<char>(record.size());
            decoder.parseData(record);
        };
        auto *screen = m_widget->screenBuffer();
        writeDisplay("0411000013050a");
        QCOMPARE(screen->cursorPosition(), QPoint(9, 4));
        writeDisplay("04110008110202140304c1c2");
        QCOMPARE(screen->character(1, 1), uint8_t(0xC1));
        QCOMPARE(screen->character(1, 2), uint8_t(0xC2));
        QCOMPARE(screen->character(2, 3), uint8_t(0x40));
        QCOMPARE(screen->cursorPosition(), QPoint(3, 2));
        QCOMPARE(m_widget->icRow(), 4);
        QCOMPARE(m_widget->icCol(), 9);
        QCOMPARE(m_widget->keyboardState(), KeyboardState::Unlocked);

        writeDisplay("04110048140405130607");
        QCOMPARE(screen->cursorPosition(), QPoint(6, 5));
        writeDisplay("041100081306081404051400ff");
        QCOMPARE(screen->cursorPosition(), QPoint(4, 3));
        QCOMPARE(m_widget->icRow(), 5);
        QCOMPARE(m_widget->icCol(), 7);
    }

    void writeWithoutAddressContinuesWithinRecord() {
        tn5250::client::DecoderAdapter decoder;
        m_handler->connectDecoder(&decoder);
        decoder.parseData(QByteArray::fromHex("001712a0000004000002"
                                              "0411000011050ac1"
                                              "04110000c2"));
        const auto *screen = m_widget->screenBuffer();
        QCOMPARE(screen->character(4, 9), uint8_t(0xC1));
        QCOMPARE(screen->character(4, 10), uint8_t(0xC2));

        decoder.parseData(QByteArray::fromHex("000f12a000000400000204110000c3"));
        QCOMPARE(screen->character(0, 0), uint8_t(0xC3));
    }

    void recordsPublishOnlyTheirFinalScreens() {
        tn5250::client::DecoderAdapter decoder;
        m_handler->connectDecoder(&decoder);
        auto *history = m_widget->screenHistory();
        history->clear();

        // The first record replaces A with B. The next writes C, then clears.
        decoder.parseData(QByteArray::fromHex("001a12a0000004000002"
                                              "04110000110101c1"
                                              "04110000110101c2"
                                              "001412a0000004000002"
                                              "04110000110101c3"
                                              "0440"));
        QCOMPARE(history->count(), 2);
        QVERIFY(history->at(1).cellData.startsWith('B'));
        QVERIFY(history->at(0).cellData.startsWith(' '));
    }

    void scriptExpectIgnoresTextOverwrittenInTheSameRecord() {
        tn5250::client::DecoderAdapter decoder;
        m_handler->connectDecoder(&decoder);
        core::scripting::ScreenBufferAdapter screen(m_widget);
        core::scripting::ScriptExecutor executor;
        executor.setScreen(&screen);
        executor.setDefaults({500, 0, 0, 0});
        connect(m_widget, &Q5250ScreenWidget::screenContentsChanged,
                &executor, &core::scripting::ScriptExecutor::notifyScreenChanged);
        connect(m_widget, &Q5250ScreenWidget::terminalStateChanged,
                &executor, &core::scripting::ScriptExecutor::notifyTerminalStateChanged);
        QSignalSpy log(&executor, &core::scripting::ScriptExecutor::logMessage);
        core::scripting::ScriptParser parser;
        const auto script = parser.parse("EXPECT TEXT \"A\" AT 1 1\nLOG \"$EXPECT_RESULT\"\n");
        QVERIFY(!script.hasErrors());
        executor.execute(script);
        QTest::qWait(25);
        QVERIFY(executor.isRunning());

        decoder.parseData(QByteArray::fromHex("001a12a0000004000002"
                                              "04110000110101c1"
                                              "04110000110101c2"));
        QTRY_COMPARE_WITH_TIMEOUT(log.count(), 1, 2000);
        QCOMPARE(log.at(0).at(0).toString(), QStringLiteral("TIMEOUT"));
    }

    void trailingErrorDoesNotPublishTemporaryUnlock() {
        tn5250::client::DecoderAdapter decoder;
        m_handler->connectDecoder(&decoder);
        QList<KeyboardState> states;
        connect(m_widget, &Q5250ScreenWidget::terminalStateChanged, &decoder, [&] {
            states.append(m_widget->keyboardState());
        });
        decoder.parseData(QByteArray::fromHex("001912a0000004000002041100080421")
                          + ebcdic("Bad value"));
        QCOMPARE(m_widget->keyboardState(), KeyboardState::ErrorLocked);
        QCOMPARE(states, QList<KeyboardState>{KeyboardState::ErrorLocked});
    }

    void hidingLocalErrorOverlayOnlyRepaints() {
        m_widget->setKeyboardState(KeyboardState::Unlocked);
        m_widget->moveCursor(0, 0);
        m_widget->dispatchCharacter('A');
        QCOMPARE(m_widget->operatorErrorCode(), 5);
        QSignalSpy screenChanges(m_widget, &Q5250ScreenWidget::screenContentsChanged);

        m_widget->beginHostScreenUpdate();
        QCOMPARE(screenChanges.count(), 0);
        m_widget->endHostScreenUpdate();
    }

    void hostRefreshPreservesOperatorHelpAndNewMessageLine() {
        m_widget->setKeyboardState(KeyboardState::Unlocked);
        m_widget->moveCursor(0, 0);
        m_widget->dispatchCharacter('A');
        QCOMPARE(m_widget->operatorErrorCode(), 5);
        auto *screen = m_widget->screenBuffer();

        // Write a new host message at the bottom-left without unlocking.
        m_handler->onControlCharactersReceived(0x00, 0x00);
        m_handler->handleRawScreenData(QByteArray::fromHex("111801c2"));
        QCOMPARE(m_widget->keyboardState(), KeyboardState::ErrorLocked);
        QCOMPARE(m_widget->operatorErrorCode(), 5);
        QCOMPARE(screen->character(23, 3), uint8_t(0xF5));

        QSignalSpy help(m_widget, &Q5250ScreenWidget::operatorHelpRequested);
        m_widget->dispatchMappedAction(core::MappedAction::Help);
        QCOMPARE(help.count(), 1);
        QCOMPARE(help.at(0).at(0).toByteArray(), QByteArray::fromHex("0005"));
        m_widget->dispatchMappedAction(core::MappedAction::Reset);
        QCOMPARE(m_widget->keyboardState(), KeyboardState::Unlocked);
        QCOMPARE(m_widget->operatorErrorCode(), 0);
        QCOMPARE(screen->character(23, 0), uint8_t(0xC2));
    }

    void movingErrorLineRestoresTheOldAndNewRows() {
        m_widget->setKeyboardState(KeyboardState::Unlocked);
        auto *screen = m_widget->screenBuffer();
        screen->writeChar(22, 0, 0xC1);
        screen->writeChar(23, 0, 0xC2);
        m_widget->moveCursor(0, 0);
        m_widget->dispatchCharacter('A');
        QCOMPARE(m_widget->operatorErrorCode(), 5);
        m_widget->setErrorLineRow(22);
        QCOMPARE(screen->character(23, 0), uint8_t(0xC2));

        m_handler->onWriteErrorCode(ebcdic("Host error"));
        QCOMPARE(screen->character(22, 0), uint8_t(0xC8));
        m_widget->dispatchMappedAction(core::MappedAction::Reset);
        QCOMPARE(screen->character(22, 0), uint8_t(0xC1));
        QCOMPARE(screen->character(23, 0), uint8_t(0xC2));
    }

    void rollAndNullUseHostCellsWhileOperatorErrorIsUp() {
        m_widget->setKeyboardState(KeyboardState::Unlocked);
        auto *screen = m_widget->screenBuffer();
        screen->writeChar(23, 0, 0xC2);
        m_widget->moveCursor(0, 0);
        m_widget->dispatchCharacter('A');
        QCOMPARE(m_widget->operatorErrorCode(), 5);
        m_handler->onRollRequested(22, 23, 1, true);
        QCOMPARE(screen->character(22, 0), uint8_t(0xC2));
        QCOMPARE(screen->character(23, 3), uint8_t(0xF5));
        m_widget->dispatchMappedAction(core::MappedAction::Reset);
        QCOMPARE(screen->character(23, 0), uint8_t(0x40));

        screen->setField(23, 0, 5, false);
        screen->writeChar(23, 0, 0xC3);
        screen->markFieldModified(23, 0);
        m_widget->dispatchCharacter('A');
        QCOMPARE(m_widget->operatorErrorCode(), 5);
        m_handler->onControlCharactersReceived(0x80, 0x00);
        QCOMPARE(screen->character(23, 0), uint8_t(0x00));
        QCOMPARE(m_widget->keyboardState(), KeyboardState::Locked);
        QCOMPARE(m_widget->operatorErrorCode(), 0);
    }

    // The WTD's cursor placement still applies when the error data does
    // not place the cursor: the first input field
    void cursorGoesToFirstFieldWithoutErrorIc() {
        m_widget->screenBuffer()->setCursorPosition(0, 0);
        receiveWtdThenErrorCode(ebcdic("Bad value"));
        QCOMPARE(m_widget->screenBuffer()->cursorPosition(), QPoint(9, 4));
    }

    // An Insert Cursor in the error data wins over the WTD's placement
    void errorCodeInsertCursorIsKept() {
        QByteArray data;
        data.append(char(0x13)).append(char(11)).append(char(21)); // IC row 11, col 21
        data.append(ebcdic("Bad value"));
        receiveWtdThenErrorCode(data);
        QCOMPARE(m_widget->screenBuffer()->cursorPosition(), QPoint(20, 10));
        QCOMPARE(m_widget->keyboardState(), KeyboardState::ErrorLocked);
    }

    // Without a Write Error Code the WTD unlocks as before, and a later
    // record is not affected by the earlier error
    void unlockWithoutErrorCodeIsUnchanged() {
        receiveWtdThenErrorCode(ebcdic("Bad value"));
        m_handler->onControlCharactersReceived(0x00, 0x08);
        m_handler->handleRawScreenData(QByteArray());
        QCOMPARE(m_widget->keyboardState(), KeyboardState::Unlocked);
    }
};

QTEST_MAIN(TestWriteErrorCodeLock)
#include "test_write_error_code_lock.moc"
