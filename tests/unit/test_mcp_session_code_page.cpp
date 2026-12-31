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

#include "agent/tool_definitions.h"
#include "agent/send_key_items.h"
#include "core/ebcdic.h"
#include "core/keyboard_mapping.h"
#include "mcp/McpSessionRegistry.h"
#include "mcp/McpToolHandler.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer_adapter.h"
#include <QJsonArray>
#include <QScopeGuard>
#include <QTimer>
#include <QtTest/QtTest>

using ui::widgets::Q5250ScreenWidget;

// Issue #481: MCP read tools decoded every session with the process-wide
// code page, which is the active tab's. A background session on another
// code page must be read with its own.
class TestMcpSessionCodePage : public QObject {
    Q_OBJECT

    static QString text(const QJsonObject &result) {
        return result.value("content").toArray().at(0).toObject().value("text").toString();
    }

  private slots:
    void sendKeysValidatesTheEntireSequenceBeforeSending() {
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        widget.screenBuffer()->setField(0, 0, 8, false);
        widget.screenBuffer()->setCursorPosition(0, 0);
        widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler(&registry);
        mcp::McpSessionInfo info;
        info.sessionId = "test-session";
        registry.addSession(info);
        handler.onSessionCreated(info.sessionId, &widget);

        const auto bad = handler.callTool(agent::kToolSendKeys, {
            {"session_id", info.sessionId}, {"keys", "\"A\" NOT-A-KEY"},
        });
        QVERIFY(bad.value("isError").toBool());
        QVERIFY(text(bad).contains("Unknown key: NOT-A-KEY"));
        QCOMPARE(widget.screenBuffer()->character(0, 0), uint8_t(0x40));

        const auto ok = handler.callTool(agent::kToolSendKeys, {
            {"session_id", info.sessionId}, {"keys", "right \"A\""},
        });
        QVERIFY2(!ok.value("isError").toBool(), qPrintable(text(ok)));
        QCOMPARE(widget.screenBuffer()->character(0, 1), uint8_t(0xC1));
    }

    void pressKeyIgnoresDesktopRemapping() {
        auto &mapping = core::KeyboardMapping::instance();
        const auto original = mapping.allBindings();
        const auto restore = qScopeGuard([&] { mapping.replaceAllBindings(original); });
        mapping.setBinding({Qt::Key_F5, Qt::NoModifier}, core::MappedAction::PF3);
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler(&registry);
        mcp::McpSessionInfo info;
        info.sessionId = "test-session";
        registry.addSession(info);
        handler.onSessionCreated(info.sessionId, &widget);
        QSignalSpy aids(&widget, &Q5250ScreenWidget::aidKeyRecorded);
        connect(&widget, &Q5250ScreenWidget::inputReady, &widget, [&widget] {
            QTimer::singleShot(0, &widget, [&widget] { widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked); });
        });
        const auto result = handler.callTool("press_key", {{"session_id", info.sessionId}, {"key", "F5"}});
        QVERIFY2(!result.value("isError").toBool(), qPrintable(text(result)));
        QCOMPARE(aids.size(), 1);
        QCOMPARE(aids.first().first().toUInt(), 0x35u);
    }

    // An empty mandatory-entry field refuses a data key with operator error
    // 0007. Nothing reaches the host, so the key must not report success.
    void pressKeyFailsWhenMandatoryEntryRefusesTheKey() {
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        auto *screen = widget.screenBuffer();
        screen->setField(2, 19, 3, false);
        screen->setField(4, 19, 3, false);
        screen->setFieldFFW(4, 19, 0x40, 0x08); // mandatory entry
        screen->setCursorPosition(2, 19);
        widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler(&registry);
        mcp::McpSessionInfo info;
        info.sessionId = "test-session";
        registry.addSession(info);
        handler.onSessionCreated(info.sessionId, &widget);
        QSignalSpy sent(&widget, &Q5250ScreenWidget::inputReady);
        const auto result = handler.callTool("press_key", {{"session_id", info.sessionId}, {"key", "ENTER"}});
        QCOMPARE(sent.size(), 0);
        QCOMPARE(widget.operatorErrorCode(), 7);
        QCOMPARE(screen->cursorPosition(), QPoint(19, 4));
        QVERIFY2(result.value("isError").toBool(), qPrintable(text(result)));
        QVERIFY2(text(result).contains("Operator error 0007"), qPrintable(text(result)));
    }

    void waitForTextTimeoutDefaultsOnlyWhenOmitted() {
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        widget.screenBuffer()->writeChar(0, 0, core::EBCDIC::charToEBCDIC(QChar('A')));
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler(&registry);
        mcp::McpSessionInfo info;
        info.sessionId = "test-session";
        registry.addSession(info);
        handler.onSessionCreated(info.sessionId, &widget);
        const auto call = [&](const QJsonValue &timeout) {
            QJsonObject args{{"session_id", info.sessionId}, {"text", "A"}};
            if (!timeout.isUndefined())
                args.insert("timeout", timeout);
            return handler.callTool(agent::kToolWaitForText, args);
        };
        for (const auto &timeout : {QJsonValue(), QJsonValue("invalid"), QJsonValue(true),
                                    QJsonValue(0.5), QJsonValue(0), QJsonValue(-1), QJsonValue(120001)}) {
            const auto rejected = call(timeout);
            QVERIFY(rejected.value("isError").toBool());
            QVERIFY(text(rejected).contains("integer from 1 to 120000"));
        }
        for (const auto &timeout : {QJsonValue(QJsonValue::Undefined), QJsonValue(1), QJsonValue(120000)}) {
            const auto accepted = call(timeout);
            QVERIFY2(!accepted.value("isError").toBool(), qPrintable(text(accepted)));
        }
        const auto property = agent::toolWaitForTextSchema().value("properties").toObject().value("timeout").toObject();
        QCOMPARE(property.value("minimum").toInt(), 1);
        QCOMPARE(property.value("maximum").toInt(), 120000);
        QCOMPARE(property.value("default").toInt(), 30000);
    }

    void runScriptRequiresAStatement() {
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler(&registry);
        mcp::McpSessionInfo info;
        info.sessionId = "test-session";
        registry.addSession(info);
        handler.onSessionCreated(info.sessionId, &widget);
        const auto call = [&](const QString &script) {
            return handler.callTool(agent::kToolRunScript, {{"session_id", info.sessionId}, {"script", script}});
        };
        const auto rejected = call("# comment only\n  ");
        QVERIFY(rejected.value("isError").toBool());
        QVERIFY(text(rejected).contains("at least one statement"));
        const auto accepted = call("# comment\nWAIT 1");
        QVERIFY2(!accepted.value("isError").toBool(), qPrintable(text(accepted)));
    }

    void findTextReturnsOverlappingMatches() {
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        const auto cells = widget.codePage().fromUnicode(QStringLiteral("ABABA"));
        for (qsizetype column = 0; column < cells.size(); ++column)
            widget.screenBuffer()->writeChar(0, column, uint8_t(cells.at(column)), {});
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler(&registry);
        mcp::McpSessionInfo info;
        info.sessionId = "test-session";
        registry.addSession(info);
        handler.onSessionCreated(info.sessionId, &widget);
        const auto result = handler.callTool(agent::kToolFindText, {{"session_id", info.sessionId}, {"text", "aba"}});
        QVERIFY(!result.value("isError").toBool());
        QVERIFY(text(result).contains("row: 0, col: 0\nrow: 0, col: 2"));
    }

    void sendKeysPreservesLegacyTrailingBackslashes() {
        const auto legacy = agent::sendKeyItems(QStringLiteral(R"keys("a\" TAB "b" ENTER)keys"));
        QVERIFY(legacy);
        QCOMPARE(legacy->size(), 4);
        QCOMPARE(legacy->at(0).value, QStringLiteral("a\\"));
        QCOMPARE(legacy->at(1).value, QStringLiteral("TAB"));
        QCOMPARE(legacy->at(2).value, QStringLiteral("b"));
        const auto doubleBackslash = QStringLiteral(R"keys("path\\" TAB)keys");
        const auto original = agent::sendKeyItems(doubleBackslash);
        const auto escaped = agent::sendKeyItems(doubleBackslash, true);
        QVERIFY(original && escaped);
        QCOMPARE(original->first().value, QStringLiteral("path\\\\"));
        QCOMPARE(escaped->first().value, QStringLiteral("path\\"));
    }

    void sendKeysTextCanContainQuotes() {
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        widget.screenBuffer()->setField(0, 0, 8, false);
        widget.screenBuffer()->setField(2, 2, 8, false);
        widget.moveCursor(0, 0);
        widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler(&registry);
        mcp::McpSessionInfo info;
        info.sessionId = "test-session";
        registry.addSession(info);
        handler.onSessionCreated(info.sessionId, &widget);
        const auto call = [&](const QString &keys) {
            return handler.callTool(agent::kToolSendKeys, {{"session_id", info.sessionId}, {"keys", keys}});
        };
        const auto bad = call(QStringLiteral(R"keys(TAB "never closed)keys"));
        QVERIFY(bad.value("isError").toBool());
        QVERIFY(text(bad).contains("Unterminated"));
        QCOMPARE(widget.screenBuffer()->cursorPosition(), QPoint(0, 0));
        const auto result = call(QStringLiteral(R"keys("a\"b\\" TAB)keys"));
        QVERIFY2(!result.value("isError").toBool(), qPrintable(text(result)));
        const QString typed = QStringLiteral("a\"b\\");
        for (qsizetype i = 0; i < typed.size(); ++i)
            QCOMPARE(widget.codePage().toUnicode(widget.screenBuffer()->character(0, i)), typed.at(i));
        QCOMPARE(widget.screenBuffer()->cursorPosition(), QPoint(2, 2));
    }

    void scriptedInputReportsHostLockAtDispatch() {
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        widget.screenBuffer()->setField(0, 0, 8, false);
        widget.moveCursor(0, 0);
        widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler(&registry);
        mcp::McpSessionInfo info;
        info.sessionId = "test-session";
        registry.addSession(info);
        handler.onSessionCreated(info.sessionId, &widget);
        QTimer::singleShot(10, &widget, [&widget] { widget.setKeyboardState(ui::widgets::KeyboardState::Locked); });
        const auto result = handler.callTool(agent::kToolRunScript,
            {{"session_id", info.sessionId}, {"script", QStringLiteral("WAIT 50\nTYPE \"READY\"")}});
        QVERIFY(result.value("isError").toBool());
        QVERIFY(text(result).contains("locked by the host"));
        QCOMPARE(widget.screenBuffer()->character(0, 0), uint8_t(0x40));
    }

    void readsUseTheSessionsCodePage() {
        // The active tab is on CP037; this session is on CP273, where bytes
        // 4A 5A C0 are A, U and a with umlaut (CP037: cent, !, left brace;
        // Python's cp037/cp273 codecs agree)
        core::EBCDIC::setCodePage(core::CodePage::ID::CP037);
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        widget.setCodePage(core::CodePage::ID::CP273);
        auto *buf = widget.screenBuffer();
        buf->writeChar(3, 10, 0x4A);
        buf->writeChar(3, 11, 0x5A);
        buf->writeChar(3, 12, 0xC0);
        const QString expected = QString(QChar(0x00C4)) + QChar(0x00DC) + QChar(0x00E4);

        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler(&registry);
        mcp::McpSessionInfo info;
        info.sessionId = QStringLiteral("cp273-session");
        registry.addSession(info);
        handler.onSessionCreated(info.sessionId, &widget);
        const QJsonObject session{{"session_id", info.sessionId}};

        const QString screen = text(handler.callTool(agent::kToolReadScreen, session));
        QVERIFY2(screen.contains(expected), qPrintable(screen));

        QJsonObject line = session;
        line["row"] = 3;
        const QString row = text(handler.callTool(agent::kToolReadLine, line));
        QVERIFY2(row.contains(expected), qPrintable(row));

        QJsonObject region = session;
        region["row"] = 3;
        region["col"] = 10;
        region["numRows"] = 1;
        region["numCols"] = 3;
        const QString area = text(handler.callTool(agent::kToolReadRegion, region));
        QVERIFY2(area.contains(expected), qPrintable(area));

        buf->setField(3, 10, 3, false);
        QJsonObject at = session;
        at["row"] = 3;
        at["col"] = 10;
        const QString field = text(handler.callTool(agent::kToolGetFieldAt, at));
        QVERIFY2(field.contains(expected), qPrintable(field));

        // Scripts (wait_for_text, login, run_script) read through the adapter
        core::scripting::ScreenBufferAdapter adapter(&widget);
        QCOMPARE(adapter.readText(3, 10, 3), expected);
        QCOMPARE(adapter.readFieldText(3, 10), expected);

        QJsonObject find = session;
        find["text"] = expected;
        const QString found = text(handler.callTool(agent::kToolFindText, find));
        QVERIFY2(found.contains("3") && !found.contains("not found", Qt::CaseInsensitive),
                 qPrintable(found));
    }
};

QTEST_MAIN(TestMcpSessionCodePage)
#include "test_mcp_session_code_page.moc"
