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
#include <QtTest/QtTest>
#include <climits>

// Regression tests for issue #406: read_region checked row + numRows and
// col + numCols, which overflow for huge arguments and can let the check
// pass.
class TestReadRegionBounds : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

    void hugeArgumentsAreRefused_data() {
        QTest::addColumn<int>("row");
        QTest::addColumn<int>("col");
        QTest::addColumn<int>("numRows");
        QTest::addColumn<int>("numCols");
        QTest::newRow("row INT_MAX") << INT_MAX << 0 << 1 << 1;
        QTest::newRow("numRows INT_MAX") << 1 << 0 << INT_MAX << 1;
        QTest::newRow("col INT_MAX") << 0 << INT_MAX << 1 << 1;
        QTest::newRow("numCols INT_MAX") << 0 << 1 << 1 << INT_MAX;
        QTest::newRow("just past the edge") << 20 << 0 << 5 << 10;
    }

    void hugeArgumentsAreRefused() {
        QFETCH(int, row);
        QFETCH(int, col);
        QFETCH(int, numRows);
        QFETCH(int, numCols);
        QVERIFY(call(row, col, numRows, numCols).value("isError").toBool());
    }

    void validRegionIsRead() {
        QVERIFY(!call(0, 0, 24, 80).value("isError").toBool());
        QVERIFY(!call(23, 79, 1, 1).value("isError").toBool());
    }

    // get_field_at reported position, length and text only, so a client could
    // not tell that filling the field sends the screen to the host.
    void fieldAttributesAreReported() {
        // Signed numeric; auto enter, field exit required, monocase, mandatory entry
        const auto result = fieldAt(0x47, 0xE8);
        QVERIFY(!result.value("isError").toBool());
        const auto text = result.value("content").toArray().first().toObject().value("text").toString();
        QVERIFY2(text.startsWith("startRow: 5, startCol: 10, length: 4, protected: false, modified: false"),
                 qPrintable(text));
        const auto field = result.value("_meta").toObject().value("5250ng/field").toObject();
        QCOMPARE(field.value("start_row").toInt(-1), 5);
        QCOMPARE(field.value("start_col").toInt(-1), 10);
        QCOMPARE(field.value("length").toInt(-1), 4);
        QCOMPARE(field.value("input_length").toInt(-1), 3);
        QCOMPARE(field.value("protected"), QJsonValue(false));
        QCOMPARE(field.value("modified"), QJsonValue(false));
        QCOMPARE(field.value("bypass"), QJsonValue(false));
        QCOMPARE(field.value("signed_numeric"), QJsonValue(true));
        QCOMPARE(field.value("auto_enter"), QJsonValue(true));
        QCOMPARE(field.value("field_exit_required"), QJsonValue(true));
        QCOMPARE(field.value("monocase"), QJsonValue(true));
        QCOMPARE(field.value("mandatory_enter"), QJsonValue(true));
    }

    void plainFieldReportsNoSpecialAttributes() {
        const auto field = fieldAt(0x40, 0x00).value("_meta").toObject().value("5250ng/field").toObject();
        QCOMPARE(field.value("input_length").toInt(-1), 4);
        QCOMPARE(field.value("signed_numeric"), QJsonValue(false));
        QCOMPARE(field.value("auto_enter"), QJsonValue(false));
        QCOMPARE(field.value("field_exit_required"), QJsonValue(false));
        QCOMPARE(field.value("monocase"), QJsonValue(false));
        QCOMPARE(field.value("mandatory_enter"), QJsonValue(false));
    }

    // A client needed four calls for the screen, the cursor, the field at the
    // cursor and the keyboard, and the host could write in between.
    void readScreenReportsCursorKeyboardAndField() {
        Session session;
        auto *screen = session.widget.screenBuffer();
        screen->setField(5, 10, 4, false);
        screen->setFieldFFW(5, 10, 0x47, 0xE8);
        screen->setCursorPosition(5, 11);
        session.registry.setConnectionState(QStringLiteral("s"), mcp::McpConnectionState::Ready);

        const auto state = session.state();
        QCOMPARE(state.value("rows").toInt(-1), 24);
        QCOMPARE(state.value("cols").toInt(-1), 80);
        QCOMPARE(state.value("cursor_row").toInt(-1), 5);
        QCOMPARE(state.value("cursor_col").toInt(-1), 11);
        QCOMPARE(state.value("keyboard").toString(), QStringLiteral("unlocked"));
        QCOMPARE(state.value("insert_mode"), QJsonValue(false));
        QCOMPARE(state.value("connection").toString(), QStringLiteral("ready"));
        const auto field = session.call(QStringLiteral("get_field_at"), {{"row", 5}, {"col", 11}})
                               .value("_meta").toObject().value("5250ng/field").toObject();
        QCOMPARE(field.value("auto_enter"), QJsonValue(true));
        QCOMPARE(state.value("field").toObject(), field);
    }

    void readScreenReportsNoFieldOutsideOfOne() {
        Session session;
        session.widget.screenBuffer()->setField(5, 10, 4, false);
        session.widget.screenBuffer()->setCursorPosition(0, 0);
        const auto state = session.state();
        QCOMPARE(state.value("cursor_row").toInt(-1), 0);
        QCOMPARE(state.value("cursor_col").toInt(-1), 0);
        QVERIFY(!state.contains("field"));
    }

    void readScreenReportsTheKeyboardState_data() {
        using ui::widgets::KeyboardState;
        QTest::addColumn<int>("keyboard");
        QTest::addColumn<QString>("name");
        QTest::newRow("unlocked") << int(KeyboardState::Unlocked) << "unlocked";
        QTest::newRow("locked") << int(KeyboardState::Locked) << "locked";
        QTest::newRow("error-locked") << int(KeyboardState::ErrorLocked) << "error_locked";
        QTest::newRow("system request") << int(KeyboardState::SystemRequest) << "system_request";
    }

    void readScreenReportsTheKeyboardState() {
        QFETCH(int, keyboard);
        QFETCH(QString, name);
        Session session;
        session.widget.setKeyboardState(static_cast<ui::widgets::KeyboardState>(keyboard));
        QCOMPARE(session.state().value("keyboard").toString(), name);
    }

  private:
    struct Session {
        Session() : handler(&registry) {
            widget.setScreenSize(24, 80);
            widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);
            mcp::McpSessionInfo info;
            info.sessionId = QStringLiteral("s");
            registry.addSession(info);
            registry.setDisplayWidget(QStringLiteral("s"), &widget);
        }
        QJsonObject call(const QString &tool, QJsonObject args = {}) {
            args["session_id"] = "s";
            return handler.callTool(tool, args);
        }
        QJsonObject state() {
            return call(QStringLiteral("read_screen")).value("_meta").toObject().value("5250ng/screen").toObject();
        }

        ui::widgets::Q5250ScreenWidget widget;
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler;
    };

    QJsonObject fieldAt(uint8_t ffw1, uint8_t ffw2) {
        ui::widgets::Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        widget.screenBuffer()->setField(5, 10, 4, false);
        widget.screenBuffer()->setFieldFFW(5, 10, ffw1, ffw2);
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler(&registry);
        mcp::McpSessionInfo info;
        info.sessionId = QStringLiteral("s");
        registry.addSession(info);
        registry.setDisplayWidget(QStringLiteral("s"), &widget);
        return handler.callTool(QStringLiteral("get_field_at"),
                                {{"session_id", "s"}, {"row", 5}, {"col", 11}});
    }

    QJsonObject call(int row, int col, int numRows, int numCols) {
        ui::widgets::Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler(&registry);
        mcp::McpSessionInfo info;
        info.sessionId = QStringLiteral("s");
        registry.addSession(info);
        registry.setDisplayWidget(QStringLiteral("s"), &widget);
        return handler.callTool(QStringLiteral("read_region"),
                                {{"session_id", "s"}, {"row", row}, {"col", col},
                                 {"numRows", numRows}, {"numCols", numCols}});
    }
};

QTEST_MAIN(TestReadRegionBounds)
#include "test_read_region_bounds.moc"
