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

#include "core/keyboard_mapping.h"
#include "ui/dialogs/keyboard_remap_dialog.h"
#include "ui/widgets/QVirtualKeyboardWidget/QVirtualKeyboardWidget.h"
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QtTest/QtTest>

using core::KeyboardMapping;
using core::MappedAction;
using ui::dialogs::KeyChordCaptureEdit;

// Regression tests for issue #299: Tab could not be captured in Remap
// Keyboard, and the virtual keyboard's Ctrl/Alt never reached a key.
class TestRemapEdgeCases : public QObject {
    Q_OBJECT

  private slots:
    void init() { KeyboardMapping::instance().resetToDefaults(); }

    void testCaptureEditTakesTab() {
        QWidget window;
        auto *layout = new QHBoxLayout(&window);
        auto *edit = new KeyChordCaptureEdit(&window);
        auto *other = new QLineEdit(&window);
        layout->addWidget(edit);
        layout->addWidget(other);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        // Some platforms report exposure from qWaitForWindowActive.
        // Wait for actual activation before checking focus retention.
        window.activateWindow();
        const bool active = QTest::qWaitFor([&] { return window.isActiveWindow(); }, 2000);
        edit->setFocus();
        if (active)
            QTRY_VERIFY(edit->hasFocus());
        QSignalSpy captured(edit, &KeyChordCaptureEdit::chordCaptured);
        QTest::keyClick(edit, Qt::Key_Tab);
        QCOMPARE(captured.count(), 1);
        QCOMPARE(edit->chord().key, int(Qt::Key_Tab));
        if (active)
            QVERIFY(edit->hasFocus());
        QTest::keyClick(edit, Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(captured.count(), 2);
        QCOMPARE(edit->chord().key, int(Qt::Key_Backtab));
        if (active)
            QVERIFY(edit->hasFocus());
    }

    void testActionKeyReleasesLatch() {
        ui::widgets::QVirtualKeyboardWidget keyboard;
        QPushButton *ctrl = findButton(keyboard, QStringLiteral("Ctrl"));
        QPushButton *pf3 = findButton(keyboard, QStringLiteral("PF3"));
        QPushButton *a = findButton(keyboard, QStringLiteral("a"));
        QVERIFY(ctrl && pf3 && a);
        QSignalSpy chars(&keyboard, &ui::widgets::QVirtualKeyboardWidget::characterTriggered);
        ctrl->click();
        pf3->click();
        QVERIFY(!ctrl->isChecked());
        a->click();
        QCOMPARE(chars.count(), 1);
    }

    void testVirtualAltLatchesIntoNextKey() {
        // Alt then "-" is the Field- chord (Alt+Minus) on the physical keyboard
        ui::widgets::QVirtualKeyboardWidget keyboard;
        QPushButton *alt = findButton(keyboard, QStringLiteral("Alt"));
        QPushButton *minus = findButton(keyboard, QStringLiteral("-"));
        QVERIFY(alt && minus);
        QSignalSpy actions(&keyboard, &ui::widgets::QVirtualKeyboardWidget::actionTriggered);
        QSignalSpy chars(&keyboard, &ui::widgets::QVirtualKeyboardWidget::characterTriggered);
        alt->click();
        minus->click();
        QCOMPARE(chars.count(), 0);
        QCOMPARE(actions.count(), 1);
        QCOMPARE(actions.at(0).at(0).value<MappedAction>(), MappedAction::FieldMinus);
        // The latch is released after one key
        QVERIFY(!alt->isChecked());
        minus->click();
        QCOMPARE(chars.count(), 1);
        QCOMPARE(chars.at(0).at(0).value<QChar>(), QChar('-'));
    }

    void virtualKeyboardUsesKeyboardBlocksAndKeypad() {
        using ui::widgets::QVirtualKeyboardWidget;
        QVirtualKeyboardWidget keyboard;
        keyboard.resize(keyboard.sizeHint());
        keyboard.show();
        QApplication::processEvents();

        auto *attn = findButton(keyboard, QStringLiteral("Attn"));
        auto *sysReq = findButton(keyboard, QStringLiteral("SysReq"));
        auto *letter = findButton(keyboard, QStringLiteral("a"));
        auto *function = findButton(keyboard, QStringLiteral("PF13"));
        auto *home = findButton(keyboard, QStringLiteral("Home"));
        auto *left = findButton(keyboard, QStringLiteral("←"));
        auto *up = findButton(keyboard, QStringLiteral("↑"));
        auto *down = findButton(keyboard, QStringLiteral("↓"));
        auto *right = findButton(keyboard, QStringLiteral("→"));
        auto *keypadEnter = keyboard.findChild<QPushButton *>(QStringLiteral("keypadEnter"));
        QVERIFY(attn && sysReq && letter && function && home && left && up && down && right && keypadEnter);
        QVERIFY(attn->geometry().right() < letter->x());
        QVERIFY(sysReq->geometry().right() < letter->x());
        QVERIFY(function->geometry().bottom() < letter->y());
        QVERIFY(letter->geometry().right() < home->x());
        QVERIFY(home->geometry().right() < keypadEnter->x());
        QVERIFY(left->x() < down->x() && down->x() < right->x());
        QCOMPARE(up->x(), down->x());
        QVERIFY(up->y() < down->y());

        QSignalSpy characters(&keyboard, &QVirtualKeyboardWidget::characterTriggered);
        for (const QChar character : QStringLiteral("0123456789.")) {
            auto *key = keyboard.findChild<QPushButton *>(QStringLiteral("keypadCharacter%1").arg(character));
            QVERIFY(key);
            key->click();
            QCOMPARE(characters.takeFirst().at(0).value<QChar>(), character);
        }
        QSignalSpy actions(&keyboard, &QVirtualKeyboardWidget::actionTriggered);
        auto *keypadPlus = keyboard.findChild<QPushButton *>(QStringLiteral("keypadFieldPlus"));
        auto *keypadMinus = keyboard.findChild<QPushButton *>(QStringLiteral("keypadFieldMinus"));
        QVERIFY(keypadPlus && keypadMinus);
        keypadPlus->click();
        keypadMinus->click();
        keypadEnter->click();
        QCOMPARE(actions.size(), 3);
        QCOMPARE(actions.at(0).at(0).value<MappedAction>(), MappedAction::FieldPlus);
        QCOMPARE(actions.at(1).at(0).value<MappedAction>(), MappedAction::FieldMinus);
        QCOMPARE(actions.at(2).at(0).value<MappedAction>(), MappedAction::Enter);
        QVERIFY(keypadEnter->toolTip().contains(QStringLiteral("Host chord")));

        auto *mainEnter = findButton(keyboard, QStringLiteral("Enter"));
        QVERIFY(mainEnter && mainEnter != keypadEnter);
        keyboard.pulseForChord(Qt::Key_Return, Qt::KeypadModifier);
        QVERIFY(keypadEnter->property("pulsing").toBool());
        QVERIFY(!mainEnter->property("pulsing").toBool());
        keyboard.pulseForChord(Qt::Key_Return, Qt::NoModifier);
        QVERIFY(mainEnter->property("pulsing").toBool());
    }

    void testVirtualCtrlUnboundChordTypesNothing() {
        ui::widgets::QVirtualKeyboardWidget keyboard;
        QPushButton *ctrl = findButton(keyboard, QStringLiteral("Ctrl"));
        QPushButton *q = findButton(keyboard, QStringLiteral("q"));
        QVERIFY(ctrl && q);
        QSignalSpy actions(&keyboard, &ui::widgets::QVirtualKeyboardWidget::actionTriggered);
        QSignalSpy chars(&keyboard, &ui::widgets::QVirtualKeyboardWidget::characterTriggered);
        ctrl->click();
        q->click();
        QCOMPARE(chars.count(), 0);
        QCOMPARE(actions.count(), 0);
        QVERIFY(!ctrl->isChecked());
    }

  private:
    static QPushButton *findButton(QWidget &parent, const QString &text) {
        for (QPushButton *b : parent.findChildren<QPushButton *>()) {
            if (b->text() == text) return b;
        }
        return nullptr;
    }
};

QTEST_MAIN(TestRemapEdgeCases)
#include "test_remap_edge_cases.moc"
