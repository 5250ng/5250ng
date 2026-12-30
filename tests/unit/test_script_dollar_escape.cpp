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
#include "core/macro_recorder.h"
#include "core/macro_to_script.h"
#include "mcp/McpSessionRegistry.h"
#include "mcp/McpToolHandler.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer.h"
#include <QApplication>
#include <QJsonArray>
#include <QStandardPaths>
#include <QTimer>
#include <QtTest/QtTest>

using ui::widgets::KeyboardState;
using ui::widgets::Q5250ScreenWidget;

// "$" in text from MCP clients and in recorded keystrokes must reach the
// host literally; the script engine would otherwise expand "$NAME" (an
// unknown name becomes "0", so "Pa$word1" was typed as "Pa0").
class TestScriptDollarEscape : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }
    void init();
    void cleanup();
    void typeTextKeepsDollar();
    void typeTextIgnoresEmbeddedControlCharacters();
    void typeTextRejectsUnrepresentableInputBeforeWriting();
    void typeTextWithinFieldTypesTextThatFits();
    void typeTextWithinFieldRefusesTextThatDoesNotFit();
    void typeTextWithinFieldRefusesACursorOutsideAnInputField();
    void typeTextWithinFieldRefusesFillingAnAutoEnterField();
    void typeTextRejectsANonBooleanWithinField();
    void sendKeysKeepsDollar();
    void loginKeepsDollarInPassword();
    void waitForTextMatchesDollarLiterally();
    void expectCursorWakesOnCursorMovementAlone();
    void waitForTextMatchesNullScreenCellsAsSpaces();
    void waitForTextTimeoutMessageKeepsDollar();
    void recordedMacroKeepsDollar();

  private:
    QJsonObject call(const QString &tool, QJsonObject args);
    static QString resultText(const QJsonObject &result);
    QString fieldText(int row, int col) const;

    Q5250ScreenWidget *m_widget = nullptr;
    mcp::McpSessionRegistry *m_registry = nullptr;
    mcp::McpToolHandler *m_handler = nullptr;
    QByteArray m_sentToHost;
};

static const QString kSessionId = QStringLiteral("dollar-session");

void TestScriptDollarEscape::init() {
    m_widget = new Q5250ScreenWidget();
    m_widget->setScreenSize(24, 80);
    auto *screen = m_widget->screenBuffer();
    const QString title = QStringLiteral("Sign On");
    for (int i = 0; i < title.size(); ++i)
        screen->writeChar(0, 35 + i, core::EBCDIC::charToEBCDIC(title[i]));
    screen->setField(5, 52, 10, false);
    screen->setFieldFFW(5, 52, 0x40, 0x00);
    screen->setField(6, 52, 10, false);
    screen->setFieldFFW(6, 52, 0x40, 0x00);
    screen->setCursorPosition(5, 52);
    m_widget->setKeyboardState(KeyboardState::Unlocked);

    m_registry = new mcp::McpSessionRegistry();
    m_handler = new mcp::McpToolHandler(m_registry);
    mcp::McpSessionInfo info;
    info.sessionId = kSessionId;
    info.hostname = QStringLiteral("ibmi.example");
    m_registry->addSession(info);
    m_registry->setDisplayWidget(kSessionId, m_widget);
    m_sentToHost.clear();
    // Stand in for the host: record the AID and display the next screen.
    connect(m_widget, &Q5250ScreenWidget::inputReady, this, [this](const QByteArray &data) {
        m_sentToHost += data;
        QTimer::singleShot(0, m_widget, [this] {
            auto *screen = m_widget->screenBuffer();
            screen->clear();
            const QString title = QStringLiteral("Previous Sign On");
            for (int i = 0; i < title.size(); ++i)
                screen->writeChar(0, 35 + i, core::EBCDIC::charToEBCDIC(title[i]));
            m_widget->setKeyboardState(KeyboardState::Unlocked);
        });
    });
}

void TestScriptDollarEscape::cleanup() {
    delete m_handler;
    delete m_registry;
    delete m_widget;
}

QJsonObject TestScriptDollarEscape::call(const QString &tool, QJsonObject args) {
    args["session_id"] = kSessionId;
    return m_handler->callTool(tool, args);
}

QString TestScriptDollarEscape::resultText(const QJsonObject &result) {
    return result.value("content").toArray().at(0).toObject().value("text").toString();
}

QString TestScriptDollarEscape::fieldText(int row, int col) const {
    auto *screen = m_widget->screenBuffer();
    return core::EBCDIC::ebcdicToString(screen->getFieldData(screen->getField(row, col)))
        .remove(QChar(0)).trimmed();
}

void TestScriptDollarEscape::typeTextKeepsDollar() {
    const QJsonObject result = call("type_text", {{"text", "Pa$word1"}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QCOMPARE(fieldText(5, 52), QString("Pa$word1"));
}

void TestScriptDollarEscape::typeTextIgnoresEmbeddedControlCharacters() {
    const auto result = call("type_text", {{"text", "A\nB\tC"}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QCOMPARE(fieldText(5, 52), QString("ABC"));
    QVERIFY(m_sentToHost.isEmpty());
}

void TestScriptDollarEscape::typeTextRejectsUnrepresentableInputBeforeWriting() {
    auto *screen = m_widget->screenBuffer();
    screen->writeChar(5, 52, 0xC1); // A
    const QPoint cursor = screen->cursorPosition();
    const auto result = call("type_text", {{"text", QStringLiteral("B中")}});
    QVERIFY(result.value("isError").toBool());
    QVERIFY(resultText(result).contains("cannot be represented"));
    QCOMPARE(fieldText(5, 52), QString("A"));
    QCOMPARE(screen->cursorPosition(), cursor);
}

void TestScriptDollarEscape::typeTextWithinFieldTypesTextThatFits() {
    const auto result = call("type_text", {{"text", "ABCDEFGHIJ"}, {"within_field", true}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QCOMPARE(fieldText(5, 52), QString("ABCDEFGHIJ"));
    QVERIFY(m_sentToHost.isEmpty());
}

// Without within_field the eleventh character runs on into the next field.
void TestScriptDollarEscape::typeTextWithinFieldRefusesTextThatDoesNotFit() {
    auto *screen = m_widget->screenBuffer();
    screen->setCursorPosition(5, 54);
    const auto result = call("type_text", {{"text", "ABCDEFGHI"}, {"within_field", true}});
    QVERIFY(result.value("isError").toBool());
    QVERIFY2(resultText(result).contains("Nothing was typed"), qPrintable(resultText(result)));
    QCOMPARE(fieldText(5, 52), QString());
    QCOMPARE(fieldText(6, 52), QString());
    QCOMPARE(screen->cursorPosition(), QPoint(54, 5));
}

void TestScriptDollarEscape::typeTextWithinFieldRefusesACursorOutsideAnInputField() {
    auto *screen = m_widget->screenBuffer();
    screen->setCursorPosition(10, 10);
    const auto result = call("type_text", {{"text", "A"}, {"within_field", true}});
    QVERIFY(result.value("isError").toBool());
    QVERIFY2(resultText(result).contains("not in an input field"), qPrintable(resultText(result)));
    QCOMPARE(m_widget->keyboardState(), KeyboardState::Unlocked);
    QCOMPARE(screen->cursorPosition(), QPoint(10, 10));
}

// Filling an auto-enter field sends the screen to the host.
void TestScriptDollarEscape::typeTextWithinFieldRefusesFillingAnAutoEnterField() {
    auto *screen = m_widget->screenBuffer();
    screen->setFieldFFW(5, 52, 0x40, 0x80);
    const auto full = call("type_text", {{"text", "ABCDEFGHIJ"}, {"within_field", true}});
    QVERIFY(full.value("isError").toBool());
    QVERIFY2(resultText(full).contains("auto-enter"), qPrintable(resultText(full)));
    QCOMPARE(fieldText(5, 52), QString());
    QVERIFY(m_sentToHost.isEmpty());

    const auto partial = call("type_text", {{"text", "ABCDEFGHI"}, {"within_field", true}});
    QVERIFY2(!partial.value("isError").toBool(), qPrintable(resultText(partial)));
    QCOMPARE(fieldText(5, 52), QString("ABCDEFGHI"));
    QVERIFY(m_sentToHost.isEmpty());
}

void TestScriptDollarEscape::typeTextRejectsANonBooleanWithinField() {
    const auto result = call("type_text", {{"text", "A"}, {"within_field", "yes"}});
    QVERIFY(result.value("isError").toBool());
    QVERIFY2(resultText(result).contains("within_field"), qPrintable(resultText(result)));
    QCOMPARE(fieldText(5, 52), QString());
}

void TestScriptDollarEscape::sendKeysKeepsDollar() {
    const QJsonObject result = call("send_keys", {{"keys", "\"A$B$$C\""}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QCOMPARE(fieldText(5, 52), QString("A$B$$C"));
}

void TestScriptDollarEscape::loginKeepsDollarInPassword() {
    const QJsonObject result =
        call("login", {{"username", "Q$USER"}, {"password", "Pa$$w$rd"}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QVERIFY(m_sentToHost.contains(core::EBCDIC::stringToEBCDIC("Q$USER")));
    // Interpolated once into $password, then typed unchanged: "$$" stays.
    QVERIFY(m_sentToHost.contains(core::EBCDIC::stringToEBCDIC("Pa$$w$rd")));
}

void TestScriptDollarEscape::waitForTextMatchesDollarLiterally() {
    auto *screen = m_widget->screenBuffer();
    const QString text = QStringLiteral("COST $5");
    for (int i = 0; i < text.size(); ++i)
        screen->writeChar(10, 2 + i, core::EBCDIC::charToEBCDIC(text[i]));
    const QJsonObject result = call("wait_for_text", {{"text", text}, {"timeout", 1000}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
}

void TestScriptDollarEscape::expectCursorWakesOnCursorMovementAlone() {
    m_widget->moveCursor(0, 0);
    QTimer::singleShot(50, this, [this] { m_widget->moveCursor(5, 19); });
    const auto result = call("run_5250script", {{"script",
        "GLOBAL EXPECT_TIMEOUT 500\n"
        "EXPECT CURSOR AT 6 20\n"
        "IF $EXPECT_RESULT == \"TIMEOUT\" THEN\n"
        "    ABORT \"No cursor notification\"\n"
        "ENDIF\n"}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
}

void TestScriptDollarEscape::waitForTextMatchesNullScreenCellsAsSpaces() {
    auto *screen = m_widget->screenBuffer();
    screen->writeChar(0, 0, 0xC1); // A
    screen->writeChar(0, 1, 0x00);
    screen->writeChar(0, 2, 0xC2); // B
    const auto result = call("wait_for_text", {{"text", "A B"}, {"timeout", 100}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
}

void TestScriptDollarEscape::waitForTextTimeoutMessageKeepsDollar() {
    const QJsonObject result = call("wait_for_text", {{"text", "Pa$word1"}, {"timeout", 1}});
    QVERIFY(result.value("isError").toBool());
    QVERIFY2(resultText(result).contains("Pa$word1"), qPrintable(resultText(result)));
}

void TestScriptDollarEscape::recordedMacroKeepsDollar() {
    core::Macro macro;
    macro.name = QStringLiteral("dollar");
    for (QChar ch : QString("P$5")) {
        core::MacroStep step;
        step.type = core::MacroStep::KeyPress;
        step.text = QString(ch);
        macro.steps.append(step);
    }
    const QString script = core::macroToScript(macro);
    const QJsonObject result = m_handler->callTool(
        "run_5250script", {{"session_id", kSessionId}, {"script", script}});
    QVERIFY2(!result.value("isError").toBool(), qPrintable(resultText(result)));
    QCOMPARE(fieldText(5, 52), QString("P$5"));
}

QTEST_MAIN(TestScriptDollarEscape)
#include "test_script_dollar_escape.moc"
