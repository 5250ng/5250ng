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

#include "mcp/McpSessionRegistry.h"
#include "mcp/McpToolHandler.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include <QJsonArray>
#include <QStandardPaths>
#include <QTimer>
#include <QtTest/QtTest>

using ui::widgets::KeyboardState;

// A refused tool call was only told apart from a failed one by its English
// text. A client that must never repeat an input needs to know that the call
// did not start.
class TestMcpErrorCodes : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }
    void init();
    void cleanup();

    void busySessionIsReportedAsNotStarted();
    void unknownSessionIsReportedAsNotStarted_data();
    void unknownSessionIsReportedAsNotStarted();
    void lockedKeyboardIsReportedAsNotStarted_data();
    void lockedKeyboardIsReportedAsNotStarted();
    void otherResultsCarryNoErrorCode();

  private:
    static QJsonObject error(const QJsonObject &result) {
        return result.value("_meta").toObject().value("5250ng/error").toObject();
    }
    static QString text(const QJsonObject &result) {
        return result.value("content").toArray().first().toObject().value("text").toString();
    }

    ui::widgets::Q5250ScreenWidget *m_widget = nullptr;
    mcp::McpSessionRegistry *m_registry = nullptr;
    mcp::McpToolHandler *m_handler = nullptr;
};

void TestMcpErrorCodes::init() {
    m_widget = new ui::widgets::Q5250ScreenWidget();
    m_widget->setScreenSize(24, 80);
    m_widget->screenBuffer()->setField(5, 10, 4, false);
    m_widget->screenBuffer()->setCursorPosition(5, 10);
    m_widget->setKeyboardState(KeyboardState::Unlocked);
    m_registry = new mcp::McpSessionRegistry();
    m_handler = new mcp::McpToolHandler(m_registry);
    mcp::McpSessionInfo info;
    info.sessionId = QStringLiteral("s");
    m_registry->addSession(info);
    m_registry->setDisplayWidget(QStringLiteral("s"), m_widget);
}

void TestMcpErrorCodes::cleanup() {
    delete m_handler;
    delete m_registry;
    delete m_widget;
}

void TestMcpErrorCodes::busySessionIsReportedAsNotStarted() {
    QJsonObject refused;
    QTimer::singleShot(0, this, [&] {
        refused = m_handler->callTool(QStringLiteral("type_text"), {{"session_id", "s"}, {"text", "A"}});
    });
    const auto script = m_handler->callTool(QStringLiteral("run_5250script"),
                                            {{"session_id", "s"}, {"script", "WAIT 200"}});
    QVERIFY2(!script.value("isError").toBool(), qPrintable(text(script)));
    QVERIFY(refused.value("isError").toBool());
    QVERIFY2(text(refused).contains("Session is busy"), qPrintable(text(refused)));
    QCOMPARE(error(refused).value("code").toString(), QStringLiteral("session_busy"));
    QCOMPARE(error(refused).value("execution").toString(), QStringLiteral("not_started"));
}

void TestMcpErrorCodes::unknownSessionIsReportedAsNotStarted_data() {
    QTest::addColumn<QString>("tool");
    QTest::newRow("read_screen") << QStringLiteral("read_screen");
    QTest::newRow("press_key") << QStringLiteral("press_key");
    QTest::newRow("close_session") << QStringLiteral("close_session");
}

void TestMcpErrorCodes::unknownSessionIsReportedAsNotStarted() {
    QFETCH(QString, tool);
    const auto result = m_handler->callTool(tool, {{"session_id", "gone"}, {"key", "ENTER"}});
    QVERIFY(result.value("isError").toBool());
    QVERIFY2(text(result).contains("Session not found"), qPrintable(text(result)));
    QCOMPARE(error(result).value("code").toString(), QStringLiteral("session_not_found"));
    QCOMPARE(error(result).value("execution").toString(), QStringLiteral("not_started"));
}

void TestMcpErrorCodes::lockedKeyboardIsReportedAsNotStarted_data() {
    QTest::addColumn<bool>("errorLocked");
    QTest::addColumn<QString>("tool");
    QTest::newRow("type_text, locked") << false << QStringLiteral("type_text");
    QTest::newRow("press_key, locked") << false << QStringLiteral("press_key");
    QTest::newRow("send_keys, locked") << false << QStringLiteral("send_keys");
    QTest::newRow("clear_inputs, locked") << false << QStringLiteral("clear_inputs");
    QTest::newRow("type_text, error-locked") << true << QStringLiteral("type_text");
    QTest::newRow("press_key, error-locked") << true << QStringLiteral("press_key");
}

void TestMcpErrorCodes::lockedKeyboardIsReportedAsNotStarted() {
    QFETCH(bool, errorLocked);
    QFETCH(QString, tool);
    m_widget->setKeyboardState(errorLocked ? KeyboardState::ErrorLocked : KeyboardState::Locked);
    const QString code = errorLocked ? QStringLiteral("keyboard_error_locked") : QStringLiteral("keyboard_locked");
    const auto result = m_handler->callTool(
        tool, {{"session_id", "s"}, {"text", "A"}, {"key", "ENTER"}, {"keys", "ENTER"}});
    QVERIFY(result.value("isError").toBool());
    QVERIFY2(text(result).contains("the input was not sent"), qPrintable(text(result)));
    QCOMPARE(error(result).value("code").toString(), code);
    QCOMPARE(error(result).value("execution").toString(), QStringLiteral("not_started"));
}

// Only a refusal carries the code: any other error leaves open what happened.
void TestMcpErrorCodes::otherResultsCarryNoErrorCode() {
    const auto typed = m_handler->callTool(QStringLiteral("type_text"), {{"session_id", "s"}, {"text", "A"}});
    QVERIFY2(!typed.value("isError").toBool(), qPrintable(text(typed)));
    QVERIFY(error(typed).isEmpty());
    const auto missing = m_handler->callTool(QStringLiteral("type_text"), {{"session_id", "s"}});
    QVERIFY(missing.value("isError").toBool());
    QVERIFY(error(missing).isEmpty());
}

QTEST_MAIN(TestMcpErrorCodes)
#include "test_mcp_error_codes.moc"
