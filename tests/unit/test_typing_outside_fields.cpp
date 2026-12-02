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

#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include <QtTest/QtTest>

using ui::widgets::KeyboardState;
using ui::widgets::Q5250ScreenWidget;

// Regression test for issue #373: a character typed with the cursor on
// host text outside every input field overwrote that text.
class TestTypingOutsideFields : public QObject {
    Q_OBJECT

  private slots:
    void testCharacterOutsideFieldsIsRefused() {
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        widget.setKeyboardState(KeyboardState::Unlocked);
        auto *buf = widget.screenBuffer();
        // Menu text "6." at row 9 and one input field on the command line
        buf->writeChar(8, 6, 0xF6);
        buf->writeChar(8, 7, 0x4B);
        buf->setField(19, 6, 20, false);
        widget.setErrorLineRow(22);
        buf->writeChar(22, 0, 0xC1);
        widget.moveCursor(8, 6);
        widget.dispatchCharacter('Z');
        widget.dispatchCharacter('Z');
        QCOMPARE(int(buf->character(8, 6)), 0xF6);
        QCOMPARE(int(buf->character(8, 7)), 0x4B);

        QCOMPARE(widget.keyboardState(), KeyboardState::ErrorLocked);
        QCOMPARE(widget.operatorErrorCode(), 5);
        QCOMPARE(buf->character(22, 0), uint8_t(0xF0));
        QCOMPARE(buf->character(22, 3), uint8_t(0xF5));

        // Error Reset restores the existing host message and allows typing.
        widget.setErrorLineRow(23);
        QTest::keyClick(&widget, Qt::Key_Escape);
        QCOMPARE(widget.keyboardState(), KeyboardState::Unlocked);
        QCOMPARE(widget.operatorErrorCode(), 0);
        QCOMPARE(buf->character(22, 0), uint8_t(0xC1));
        widget.moveCursor(19, 6);
        widget.dispatchCharacter('A');
        QCOMPARE(int(buf->character(19, 6)), 0xC1);
    }
    void fieldExitRequiredPreservesLastCharacterUntilExplicitExit() {
        Q5250ScreenWidget widget;
        auto *buf = widget.screenBuffer();
        buf->setField(3, 10, 3, false);
        buf->setFieldFFW(3, 10, 0x40, 0x40);
        buf->setField(5, 10, 3, false);
        widget.moveCursor(3, 10);
        for (const QChar ch : QStringLiteral("123"))
            widget.dispatchCharacter(ch);
        QCOMPARE(buf->cursorPosition(), QPoint(12, 3));
        widget.dispatchCharacter('4');
        QCOMPARE(widget.operatorErrorCode(), 18);
        QCOMPARE(buf->character(3, 12), uint8_t(0xF3));

        QSignalSpy aide(&widget, &Q5250ScreenWidget::inputReady);
        QSignalSpy help(&widget, &Q5250ScreenWidget::operatorHelpRequested);
        widget.dispatchMappedAction(core::MappedAction::Help);
        widget.dispatchMappedAction(core::MappedAction::Help);
        QCOMPARE(help.count(), 1);
        QCOMPARE(help.at(0).at(0).toByteArray(), QByteArray::fromHex("0018"));
        QCOMPARE(aide.count(), 0);

        widget.dispatchMappedAction(core::MappedAction::FieldExit);
        QCOMPARE(buf->cursorPosition(), QPoint(12, 3));
        widget.dispatchMappedAction(core::MappedAction::Reset);
        widget.dispatchCharacter('5');
        QCOMPARE(widget.operatorErrorCode(), 18);
        widget.dispatchMappedAction(core::MappedAction::Reset);
        widget.dispatchMappedAction(core::MappedAction::FieldExit);
        QCOMPARE(buf->cursorPosition(), QPoint(10, 5));
        QCOMPARE(buf->character(3, 12), uint8_t(0xF3));
    }

    void unfilledMandatoryFieldRequiresResetAndCompletion() {
        Q5250ScreenWidget widget;
        auto *buf = widget.screenBuffer();
        buf->setField(3, 10, 3, false);
        buf->setFieldFFW(3, 10, 0x40, 0x47);
        buf->setField(5, 10, 3, false);
        widget.moveCursor(3, 10);
        widget.dispatchCharacter('1');
        widget.dispatchMappedAction(core::MappedAction::FieldExit);
        QCOMPARE(widget.operatorErrorCode(), 17);
        QCOMPARE(buf->cursorPosition(), QPoint(11, 3));
        widget.dispatchMappedAction(core::MappedAction::Reset);
        widget.dispatchCharacter('2');
        widget.dispatchCharacter('3');
        widget.moveCursor(3, 11);
        widget.dispatchMappedAction(core::MappedAction::FieldExit);
        QCOMPARE(widget.operatorErrorCode(), 0);
        QCOMPARE(buf->cursorPosition(), QPoint(10, 5));
        QCOMPARE(buf->character(3, 11), uint8_t(0xF2));
        QCOMPARE(buf->character(3, 12), uint8_t(0xF3));
    }

    void digitsOnlyReportsItsOperatorCode() {
        Q5250ScreenWidget widget;
        auto *buf = widget.screenBuffer();
        buf->setField(3, 10, 3, false);
        buf->setFieldFFW(3, 10, 0x45, 0x00);
        widget.moveCursor(3, 10);
        widget.dispatchCharacter('A');
        QCOMPARE(widget.operatorErrorCode(), 24);
        QCOMPARE(buf->character(3, 10), uint8_t(0x40));
    }
};

QTEST_MAIN(TestTypingOutsideFields)
#include "test_typing_outside_fields.moc"
