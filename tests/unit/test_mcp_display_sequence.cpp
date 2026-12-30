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
#include <QSignalSpy>
#include <QStandardPaths>
#include <QtTest/QtTest>

// A client could not tell whether the host had sent a display since its last
// read: an unlocked keyboard or an unchanged screen text does not show it.
class TestMcpDisplaySequence : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

    void readScreenAndListSessionsReportTheHostDisplayCount() {
        ui::widgets::Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler(&registry);
        mcp::McpSessionInfo info;
        info.sessionId = QStringLiteral("s");
        registry.addSession(info);
        registry.setDisplayWidget(QStringLiteral("s"), &widget);

        QCOMPARE(sequence(handler.callTool(QStringLiteral("read_screen"), {{"session_id", "s"}})), 0);
        registry.noteHostDisplay(QStringLiteral("s"));
        registry.noteHostDisplay(QStringLiteral("s"));
        QCOMPARE(sequence(handler.callTool(QStringLiteral("read_screen"), {{"session_id", "s"}})), 2);

        const auto sessions = handler.callTool(QStringLiteral("list_sessions"), {});
        const auto connection = sessions.value("_meta").toObject().value("5250ng/connections")
                                    .toArray().first().toObject();
        QCOMPARE(connection.value("display_sequence").toInt(-1), 2);
    }

    // Waits on a session follow sessionChanged; a display is not a state change.
    void countingADisplaySignalsNoSessionChange() {
        mcp::McpSessionRegistry registry;
        mcp::McpSessionInfo info;
        info.sessionId = QStringLiteral("s");
        registry.addSession(info);
        QSignalSpy changed(&registry, &mcp::McpSessionRegistry::sessionChanged);
        registry.noteHostDisplay(QStringLiteral("s"));
        registry.noteHostDisplay(QStringLiteral("closed"));
        QCOMPARE(changed.size(), 0);
        QCOMPARE(registry.session(QStringLiteral("s")).displaySequence, 1);
        QVERIFY(!registry.hasSession(QStringLiteral("closed")));
    }

  private:
    static int sequence(const QJsonObject &result) {
        return result.value("_meta").toObject().value("5250ng/display").toObject()
            .value("sequence").toInt(-1);
    }
};

QTEST_MAIN(TestMcpDisplaySequence)
#include "test_mcp_display_sequence.moc"
