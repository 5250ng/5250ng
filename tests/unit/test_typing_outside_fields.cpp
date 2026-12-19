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
#include <QScopeGuard>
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

    void ioFieldAllowsNavigationButRejectsKeyboardData() {
        Q5250ScreenWidget widget;
        auto *screen = widget.screenBuffer();
        screen->setField(3, 10, 3, false);
        screen->setFieldFFW(3, 10, 0x56, 0x00); // I/O, with Dup enabled.
        screen->writeChar(3, 10, 0xC2);
        widget.moveCursor(3, 10);
        QTest::keyClick(&widget, Qt::Key_A);
        QCOMPARE(widget.operatorErrorCode(), 4);
        QCOMPARE(screen->getFieldData(screen->getField(3, 10)), QByteArray::fromHex("C24040"));
        QVERIFY(!screen->getField(3, 10).modified);

        widget.dispatchMappedAction(core::MappedAction::Reset);
        widget.dispatchMappedAction(core::MappedAction::ArrowRight);
        QCOMPARE(screen->cursorPosition(), QPoint(11, 3));
        widget.dispatchMappedAction(core::MappedAction::Dup);
        QCOMPARE(widget.operatorErrorCode(), 4);
        QCOMPARE(screen->getFieldData(screen->getField(3, 10)), QByteArray::fromHex("C24040"));
        QVERIFY(!screen->getField(3, 10).modified);

        widget.dispatchMappedAction(core::MappedAction::Reset);
        widget.activateMenuOption(QStringLiteral("1"));
        QCOMPARE(widget.operatorErrorCode(), 4);
        QCOMPARE(screen->getFieldData(screen->getField(3, 10)), QByteArray::fromHex("C24040"));
        QVERIFY(!screen->getField(3, 10).modified);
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
    void alphabeticOnlyAcceptsLettersAndLimitedPunctuation() {
        Q5250ScreenWidget widget;
        auto *screen = widget.screenBuffer();
        screen->setField(3, 10, 8, false);
        screen->setFieldFFW(3, 10, 0x41, 0x00);
        widget.moveCursor(3, 10);

        for (const QChar invalid : QStringLiteral("$7!")) {
            widget.dispatchCharacter(invalid);
            QCOMPARE(widget.operatorErrorCode(), 8);
            QCOMPARE(screen->character(3, 10), uint8_t(0x40));
            QCOMPARE(screen->cursorPosition(), QPoint(10, 3));
            QVERIFY(!screen->getField(3, 10).modified);
            widget.dispatchMappedAction(core::MappedAction::Reset);
        }

        screen->writeChar(3, 10, 0xC2);
        widget.activateMenuOption(QStringLiteral("1"));
        QCOMPARE(widget.operatorErrorCode(), 8);
        QCOMPARE(screen->character(3, 10), uint8_t(0xC2));
        QVERIFY(!screen->getField(3, 10).modified);
        widget.dispatchMappedAction(core::MappedAction::Reset);

        const QString valid = QStringLiteral("Aé ,.-'");
        for (qsizetype i = 0; i < valid.size(); ++i) {
            widget.dispatchCharacter(valid[i]);
            QCOMPARE(widget.operatorErrorCode(), 0);
            QCOMPARE(screen->character(3, 10 + i), widget.codePage().fromUnicode(valid[i]));
        }
        QVERIFY(screen->getField(3, 10).modified);
    }

    void fieldMinusRequiresNumericUnits() {
        using core::MappedAction;
        Q5250ScreenWidget widget;
        auto *screen = widget.screenBuffer();
        screen->setField(3, 10, 3, false);
        screen->setFieldFFW(3, 10, 0x43, 0x40);
        screen->setField(3, 20, 3, false);
        widget.moveCursor(3, 10);
        for (const QChar ch : QStringLiteral("12."))
            widget.dispatchCharacter(ch);

        widget.dispatchMappedAction(MappedAction::FieldMinus);
        QCOMPARE(widget.operatorErrorCode(), 26);
        QCOMPARE(screen->cursorPosition(), QPoint(12, 3));
        QCOMPARE(screen->character(3, 12), uint8_t(0x4B));

        widget.dispatchMappedAction(MappedAction::Reset);
        widget.dispatchCharacter('3');
        widget.dispatchMappedAction(MappedAction::FieldMinus);
        QCOMPARE(widget.operatorErrorCode(), 0);
        QCOMPARE(screen->cursorPosition(), QPoint(20, 3));
        QCOMPARE(screen->character(3, 12), uint8_t(0xD3));
    }

    void fieldMarkAndHexUseNormalFieldRules() {
        using core::MappedAction;
        Q5250ScreenWidget widget;
        auto *buf = widget.screenBuffer();
        buf->setField(3, 10, 4, false);
        buf->setFieldFFW(3, 10, 0x50, 0x00);
        widget.moveCursor(3, 10);
        widget.dispatchMappedAction(MappedAction::FieldMark);
        QCOMPARE(buf->character(3, 10), uint8_t(0x1E));
        QCOMPARE(buf->displayedCharacter(3, 10), uint8_t(0x40));
        QCOMPARE(buf->cursorPosition(), QPoint(11, 3));

        widget.dispatchMappedAction(MappedAction::HexInput);
        widget.dispatchCharacter('c');
        QCOMPARE(buf->cursorPosition(), QPoint(11, 3));
        widget.dispatchCharacter('1');
        QCOMPARE(buf->character(3, 11), uint8_t(0xC1));
        widget.dispatchMappedAction(MappedAction::HexInput);
        widget.dispatchCharacter('1');
        QCOMPARE(widget.operatorErrorCode(), 23);
        QCOMPARE(buf->character(3, 12), uint8_t(0x40));
    }

    void hexRejectsRestrictedFieldsAndFF() {
        using core::MappedAction;
        Q5250ScreenWidget widget;
        auto *buf = widget.screenBuffer();
        buf->setField(3, 10, 4, false);
        widget.moveCursor(3, 10);
        for (const uint8_t shift : {1, 3, 5, 6, 7}) {
            buf->setFieldFFW(3, 10, uint8_t(0x40 | shift), 0x00);
            widget.dispatchMappedAction(MappedAction::HexInput);
            widget.dispatchCharacter('F');
            widget.dispatchCharacter('1');
            QCOMPARE(widget.operatorErrorCode(), 23);
            QCOMPARE(buf->character(3, 10), uint8_t(0x40));
            QCOMPARE(buf->cursorPosition(), QPoint(10, 3));
            widget.dispatchMappedAction(MappedAction::Reset);
        }
        buf->setFieldFFW(3, 10, 0x40, 0x00);
        widget.dispatchMappedAction(MappedAction::HexInput);
        widget.dispatchCharacter('F');
        widget.dispatchCharacter('F');
        QCOMPARE(widget.operatorErrorCode(), 23);
        QCOMPARE(buf->character(3, 10), uint8_t(0x40));
    }

    void eraseInputKeepsUnmodifiedDefaults() {
        using core::MappedAction;
        Q5250ScreenWidget widget;
        auto *screen = widget.screenBuffer();
        screen->setField(3, 10, 3, false);
        screen->setField(3, 20, 3, false);
        screen->writeString(3, 10, QByteArray::fromHex("C1C2C3"));
        screen->writeString(3, 20, QByteArray::fromHex("C4C5C6"));
        widget.setICAddress(3, 20);
        widget.moveCursor(3, 10);
        widget.dispatchCharacter('X');
        widget.dispatchMappedAction(MappedAction::EraseInput);

        QCOMPARE(screen->getFieldData(screen->getField(3, 10)), QByteArray(3, char(0)));
        QVERIFY(screen->getField(3, 10).modified);
        QCOMPARE(screen->getFieldData(screen->getField(3, 20)), QByteArray::fromHex("C4C5C6"));
        QVERIFY(!screen->getField(3, 20).modified);
        QCOMPARE(screen->cursorPosition(), QPoint(20, 3));
    }

    void cursorSelectNewLineAndRecordRequests() {
        using core::MappedAction;
        Q5250ScreenWidget widget;
        auto *buf = widget.screenBuffer();
        buf->setField(3, 10, 4, false);
        buf->setFieldFFW(3, 10, 0x40, 0x00, QByteArray::fromHex("8102"));
        buf->writeChar(3, 10, widget.codePage().fromUnicode(QLatin1Char('?')));
        buf->setField(3, 20, 4, false);
        buf->setField(6, 12, 4, false);
        widget.moveCursor(3, 11);
        widget.dispatchMappedAction(MappedAction::CursorSelect);
        QCOMPARE(buf->cursorPosition(), QPoint(11, 3));
        QCOMPARE(widget.codePage().toUnicode(buf->character(3, 10)), QChar('>'));
        QVERIFY(buf->getField(3, 10).modified);
        widget.dispatchMappedAction(MappedAction::CursorSelect);
        QCOMPARE(widget.codePage().toUnicode(buf->character(3, 10)), QChar('?'));

        widget.dispatchMappedAction(MappedAction::NewLine);
        QCOMPARE(buf->cursorPosition(), QPoint(12, 6));
        widget.dispatchMappedAction(MappedAction::CursorSelect);
        QCOMPARE(widget.operatorErrorCode(), 37);
        widget.dispatchMappedAction(MappedAction::Reset);

        QSignalSpy testRequest(&widget, &Q5250ScreenWidget::testRequestRequested);
        widget.dispatchMappedAction(MappedAction::TestRequest);
        QCOMPARE(testRequest.count(), 1);
        buf->setFieldFFW(3, 20, 0x40, 0x08);
        buf->markFieldModified(3, 10);
        QSignalSpy sent(&widget, &Q5250ScreenWidget::inputReady);
        widget.dispatchMappedAction(MappedAction::RecordBackspace);
        QCOMPARE(sent.count(), 1);
        QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray::fromHex("070df8"));
    }

    void physicalControlTapWaitsForRelease() {
        using core::KeyboardMapping;
        auto &mapping = KeyboardMapping::instance();
        const auto old = mapping.allBindings();
        const auto restore = qScopeGuard([&] { mapping.replaceAllBindings(old); });
        mapping.resetToDefaults(KeyboardMapping::Profile::Ibm122Key);
        Q5250ScreenWidget widget;
        widget.dispatchCharacter('A');
        QCOMPARE(widget.operatorErrorCode(), 5);
#if defined(Q_OS_MACOS)
        const int key = Qt::Key_Meta;
        const auto modifier = Qt::MetaModifier;
        const quint32 scan = 0;
        const quint32 native = 0x3B;
#elif defined(Q_OS_WIN)
        const int key = Qt::Key_Control;
        const auto modifier = Qt::ControlModifier;
        const quint32 scan = 0x1D;
        const quint32 native = 0xA2;
#else
        const int key = Qt::Key_Control;
        const auto modifier = Qt::ControlModifier;
        const quint32 scan = 0;
        const quint32 native = 0xFFE3;
#endif
        QKeyEvent press(QEvent::KeyPress, key, modifier, scan, native, 0);
        QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier, scan, native, 0);
        QCoreApplication::sendEvent(&widget, &press);
        QCOMPARE(widget.operatorErrorCode(), 5);
        QKeyEvent chord(QEvent::ShortcutOverride, Qt::Key_C, modifier);
        QCoreApplication::sendEvent(&widget, &chord);
        QCoreApplication::sendEvent(&widget, &release);
        QCOMPARE(widget.operatorErrorCode(), 5);
        QCoreApplication::sendEvent(&widget, &press);
        QCoreApplication::sendEvent(&widget, &release);
        QCOMPARE(widget.operatorErrorCode(), 0);

        widget.setReadOnly(true);
        mapping.setBinding(core::KeyChord::fromEvent(press), core::MappedAction::Print);
        int prints = 0;
        widget.setLocalPrintHandler([&](bool activate) {
            if (activate)
                ++prints;
            return true;
        });
        const auto notifyNative = [&](QKeyEvent &event) {
            QSpontaneKeyEvent::setSpontaneous(&event);
            qApp->notify(&widget, &event);
        };
        notifyNative(press);
        QCOMPARE(prints, 0);
        notifyNative(chord);
        notifyNative(release);
        QCOMPARE(prints, 0);
        notifyNative(press);
        QCOMPARE(prints, 0);
        notifyNative(release);
        QCOMPARE(prints, 1);
    }

    void localPrintClaimsKeypadAndWindowShortcuts() {
        using core::MappedAction;
        auto &mapping = core::KeyboardMapping::instance();
        const auto old = mapping.allBindings();
        const auto restore = qScopeGuard([&] { mapping.replaceAllBindings(old); });
        mapping.setBinding({Qt::Key_5, Qt::KeypadModifier}, MappedAction::Print);
        mapping.setBinding({Qt::Key_F6, Qt::ControlModifier}, MappedAction::Print);
        mapping.setBinding({Qt::Key_Tab, Qt::NoModifier}, MappedAction::Print);

        class FocusTraversingScreen : public Q5250ScreenWidget {
          protected:
            bool focusNextPrevChild(bool) override { return true; }
        } widget;
        widget.setReadOnly(true);
        int prints = 0;
        bool local = true;
        widget.setLocalPrintHandler([&](bool activate) {
            if (local && activate)
                ++prints;
            return local;
        });
        QSignalSpy sent(&widget, &Q5250ScreenWidget::inputReady);
        QKeyEvent shortcut(QEvent::ShortcutOverride, Qt::Key_F6, Qt::ControlModifier);
        shortcut.ignore();
        QSpontaneKeyEvent::setSpontaneous(&shortcut);
        qApp->notify(&widget, &shortcut);
        QVERIFY(shortcut.isAccepted());
        QCOMPARE(prints, 0);

        QTest::keyPress(&widget, Qt::Key_5, Qt::KeypadModifier);
        QCOMPARE(prints, 1);
        QKeyEvent repeated(QEvent::KeyPress, Qt::Key_5, Qt::KeypadModifier, {}, true);
        QSpontaneKeyEvent::setSpontaneous(&repeated);
        qApp->notify(&widget, &repeated);
        QCOMPARE(prints, 1);
        QTest::keyPress(&widget, Qt::Key_Tab);
        QCOMPARE(prints, 2);
        QCOMPARE(sent.count(), 0);

        widget.setReadOnly(false);
        local = false;
        QTest::keyPress(&widget, Qt::Key_5, Qt::KeypadModifier);
        QCOMPARE(prints, 2);
        QCOMPARE(sent.count(), 1);
        QCOMPARE(sent.at(0).at(0).toByteArray(), QByteArray::fromHex("0101f6"));
    }

};

QTEST_MAIN(TestTypingOutsideFields)
#include "test_typing_outside_fields.moc"
