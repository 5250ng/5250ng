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
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include <QApplication>
#include <QClipboard>
#include <QSignalSpy>
#include <QtTest/QtTest>

using ui::widgets::KeyboardState;
using ui::widgets::Q5250ScreenWidget;

// Regression tests for issue #281: paste wrote the clipboard straight into
// the screen buffer, ignoring read-only mode, the keyboard lock and the
// field rules that typed input goes through.
class TestPasteInputRules : public QObject {
    Q_OBJECT

  private slots:
    void init();
    void cleanup();

    void testRefusedWhileLocked();
    void testRefusedWhileErrorLocked();
    void testRefusedInReadOnlyMode();
    void testMonocaseFieldUppercases();
    void testNumericOnlyFieldRejectsLetters();
    void testTabMovesToNextField();
    void testStopsAfterAutoEnter();
    void testNoFieldMoveAfterAutoEnter();
    void testStartsInNextFieldFromProtectedPosition();
    void shiftInsertDuplicatesThroughEndOfField();
    void duplicatingInDisallowedFieldRaisesError();
    void dupHonorsFieldExitRequiredAndAutoEnter();
    void dupKeepsSignedFieldSign();
    void dupZeroFillsLeadingBlanks();

  private:
    // Input fields at row 3 col 10 and row 5 col 10, 5 characters each,
    // with the cursor at the start of the first one.
    void setUpFields(uint8_t ffw1, uint8_t ffw2);
    QString fieldText(int row) const;
    void paste(const QString &text);

    Q5250ScreenWidget *m_widget = nullptr;
};

void TestPasteInputRules::init() {
    m_widget = new Q5250ScreenWidget();
    m_widget->setScreenSize(24, 80);
    m_widget->setKeyboardState(KeyboardState::Unlocked);
}

void TestPasteInputRules::cleanup() {
    delete m_widget;
    m_widget = nullptr;
}

void TestPasteInputRules::setUpFields(uint8_t ffw1, uint8_t ffw2) {
    auto *buf = m_widget->screenBuffer();
    for (int row : {3, 5}) {
        buf->setField(row, 10, 5, false);
        buf->setFieldFFW(row, 10, ffw1, ffw2);
    }
    m_widget->moveCursor(3, 10);
}

QString TestPasteInputRules::fieldText(int row) const {
    QString text;
    for (int c = 10; c < 15; ++c) {
        uint8_t ch = m_widget->screenBuffer()->character(row, c);
        text += (ch == 0x00 || ch == 0x40) ? QChar('.') : core::EBCDIC::ebcdicToChar(ch);
    }
    return text;
}

void TestPasteInputRules::paste(const QString &text) {
    QApplication::clipboard()->setText(text);
    m_widget->handlePaste();
}

void TestPasteInputRules::testRefusedWhileLocked() {
    setUpFields(0x40, 0x00);
    m_widget->setKeyboardState(KeyboardState::Locked);
    paste("abc");
    QCOMPARE(fieldText(3), QStringLiteral("....."));
}

void TestPasteInputRules::testRefusedWhileErrorLocked() {
    setUpFields(0x40, 0x00);
    m_widget->setKeyboardState(KeyboardState::ErrorLocked);
    paste("abc");
    QCOMPARE(fieldText(3), QStringLiteral("....."));
}

void TestPasteInputRules::testRefusedInReadOnlyMode() {
    setUpFields(0x40, 0x00);
    m_widget->setReadOnly(true);
    paste("abc");
    QCOMPARE(fieldText(3), QStringLiteral("....."));
}

void TestPasteInputRules::testMonocaseFieldUppercases() {
    setUpFields(0x40, 0x20);
    paste("abc");
    QCOMPARE(fieldText(3), QStringLiteral("ABC.."));
}

void TestPasteInputRules::testNumericOnlyFieldRejectsLetters() {
    setUpFields(0x43, 0x00);
    paste("1a2");
    QCOMPARE(fieldText(3), QStringLiteral("1...."));
    QCOMPARE(m_widget->keyboardState(), KeyboardState::ErrorLocked);
    QCOMPARE(m_widget->operatorErrorCode(), 9);
}

void TestPasteInputRules::testTabMovesToNextField() {
    setUpFields(0x40, 0x00);
    paste("ab\tcd");
    QCOMPARE(fieldText(3), QStringLiteral("ab..."));
    QCOMPARE(fieldText(5), QStringLiteral("cd..."));
}

void TestPasteInputRules::testStopsAfterAutoEnter() {
    // Filling the first (auto-enter) field sends the screen and locks the
    // keyboard; the rest of the clipboard must not reach the next field.
    setUpFields(0x40, 0x80);
    paste("abcdefgh");
    QCOMPARE(fieldText(3), QStringLiteral("abcde"));
    QCOMPARE(m_widget->keyboardState(), KeyboardState::Locked);
    QCOMPARE(fieldText(5), QStringLiteral("....."));
}

void TestPasteInputRules::testNoFieldMoveAfterAutoEnter() {
    // A Tab after the character that auto-entered must not move the cursor
    // while the host owns the screen, and only one AID goes to the host.
    setUpFields(0x40, 0x80);
    QSignalSpy sent(m_widget, &Q5250ScreenWidget::inputReady);
    paste("abcde\tfg");
    QCOMPARE(sent.count(), 1);
    const QPoint cursor = m_widget->screenBuffer()->cursorPosition();
    QCOMPARE(cursor.y(), 3);
    QCOMPARE(fieldText(5), QStringLiteral("....."));
}

void TestPasteInputRules::testStartsInNextFieldFromProtectedPosition() {
    // Cursor in a protected (output) field before the input fields
    setUpFields(0x40, 0x00);
    m_widget->screenBuffer()->setField(1, 10, 5, true);
    m_widget->moveCursor(1, 10);
    paste("abc");
    QCOMPARE(fieldText(3), QStringLiteral("abc.."));
}

void TestPasteInputRules::shiftInsertDuplicatesThroughEndOfField() {
    setUpFields(0x50, 0x00);
    auto *buf = m_widget->screenBuffer();
    m_widget->dispatchCharacter('A');
    QApplication::clipboard()->setText(QStringLiteral("paste text"));
    QTest::keyClick(m_widget, Qt::Key_Insert, Qt::ShiftModifier);
    QCOMPARE(buf->getFieldData(buf->getField(3, 10)).toHex(), QByteArray("c11c1c1c1c"));
    QCOMPARE(buf->displayedCharacter(3, 11), uint8_t(0x5C));
    QVERIFY(buf->getField(3, 10).modified);
    QCOMPARE(buf->cursorPosition(), QPoint(10, 5));
    QTest::keyClick(m_widget, Qt::Key_V, Qt::ControlModifier);
    QCOMPARE(buf->character(5, 10), uint8_t(0x97)); // 'p'
}

void TestPasteInputRules::duplicatingInDisallowedFieldRaisesError() {
    setUpFields(0x40, 0x00);
    auto *buf = m_widget->screenBuffer();
    QTest::keyClick(m_widget, Qt::Key_Insert, Qt::ShiftModifier);
    QCOMPARE(m_widget->operatorErrorCode(), 19);
    QCOMPARE(m_widget->keyboardState(), KeyboardState::ErrorLocked);
    QCOMPARE(buf->cursorPosition(), QPoint(10, 3));
    QVERIFY(!buf->getField(3, 10).modified);
    QCOMPARE(fieldText(3), QStringLiteral("....."));
}

void TestPasteInputRules::dupHonorsFieldExitRequiredAndAutoEnter() {
    setUpFields(0x50, 0x40);
    auto *buf = m_widget->screenBuffer();
    buf->setFieldFFW(5, 10, 0x50, 0x80);
    QSignalSpy sent(m_widget, &Q5250ScreenWidget::inputReady);
    m_widget->dispatchMappedAction(core::MappedAction::Dup);
    QCOMPARE(sent.count(), 0);
    QCOMPARE(buf->cursorPosition(), QPoint(14, 3));
    m_widget->dispatchMappedAction(core::MappedAction::FieldExit);
    QCOMPARE(buf->getFieldData(buf->getField(3, 10)).toHex(), QByteArray("1c1c1c1c1c"));
    QCOMPARE(buf->cursorPosition(), QPoint(10, 5));
    m_widget->dispatchMappedAction(core::MappedAction::Dup);
    QCOMPARE(sent.count(), 1);
    const QByteArray response = sent.at(0).at(0).toByteArray();
    QCOMPARE(quint8(response.at(2)), quint8(0xF1));
    QCOMPARE(response.right(5).toHex(), QByteArray("1c1c1c1c1c"));
}

void TestPasteInputRules::dupKeepsSignedFieldSign() {
    setUpFields(0x57, 0x00);
    auto *buf = m_widget->screenBuffer();
    buf->writeChar(3, 14, 0x60);
    m_widget->moveCursor(3, 14);
    m_widget->dispatchMappedAction(core::MappedAction::Dup);
    QCOMPARE(m_widget->operatorErrorCode(), 11);
    QCOMPARE(buf->character(3, 14), uint8_t(0x60));

    m_widget->dispatchMappedAction(core::MappedAction::Reset);
    m_widget->moveCursor(3, 11);
    m_widget->dispatchMappedAction(core::MappedAction::Dup);
    QCOMPARE(buf->getFieldData(buf->getField(3, 10)).toHex(), QByteArray("401c1c1c60"));
    QCOMPARE(buf->cursorPosition(), QPoint(10, 5));
}

void TestPasteInputRules::dupZeroFillsLeadingBlanks() {
    setUpFields(0x55, 0x05);
    auto *buf = m_widget->screenBuffer();
    m_widget->moveCursor(3, 12);
    m_widget->dispatchMappedAction(core::MappedAction::Dup);
    QCOMPARE(buf->getFieldData(buf->getField(3, 10)).toHex(), QByteArray("f0f01c1c1c"));
    QCOMPARE(buf->cursorPosition(), QPoint(10, 5));
}

QTEST_MAIN(TestPasteInputRules)
#include "test_paste_input_rules.moc"
