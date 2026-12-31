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
#include <QElapsedTimer>
#include <QJsonArray>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTimer>
#include <memory>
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

    // The host can answer before the client starts to wait.
    void waitForDisplayReturnsAtOnceForADisplayAlreadyReceived() {
        Session session;
        session.registry.noteHostDisplay(QStringLiteral("s"));
        const auto result = session.wait({{"after_sequence", 0}});
        QVERIFY2(!result.value("isError").toBool(), qPrintable(text(result)));
        QCOMPARE(sequence(result), 1);
        QCOMPARE(text(result), text(session.call(QStringLiteral("read_screen"))));
    }

    void waitForDisplayWaitsForTheNextDisplayAndBlocksNoOtherTool() {
        Session session;
        QJsonObject during;
        QTimer::singleShot(20, &session.widget, [&] { during = session.call(QStringLiteral("read_screen")); });
        QTimer::singleShot(60, &session.widget, [&] { session.registry.noteHostDisplay(QStringLiteral("s")); });
        const auto result = session.wait({{"after_sequence", 0}});
        QVERIFY2(!result.value("isError").toBool(), qPrintable(text(result)));
        QCOMPARE(sequence(result), 1);
        QCOMPARE(sequence(during), 0);
        QVERIFY2(!during.value("isError").toBool(), qPrintable(text(during)));
    }

    void waitForDisplayWithoutANumberIgnoresEarlierDisplays() {
        Session session;
        session.registry.noteHostDisplay(QStringLiteral("s"));
        QTimer::singleShot(20, &session.widget, [&] { session.registry.noteHostDisplay(QStringLiteral("s")); });
        const auto result = session.wait({});
        QVERIFY2(!result.value("isError").toBool(), qPrintable(text(result)));
        QCOMPARE(sequence(result), 2);
    }

    // The host can write the display before it unlocks the keyboard.
    void waitForDisplayWaitsForTheKeyboardUnlessToldOtherwise() {
        Session session;
        session.widget.setKeyboardState(ui::widgets::KeyboardState::Locked);
        session.registry.noteHostDisplay(QStringLiteral("s"));
        const auto locked = session.wait({{"after_sequence", 0}, {"require_unlocked", false}});
        QVERIFY2(!locked.value("isError").toBool(), qPrintable(text(locked)));
        QCOMPARE(session.widget.keyboardState(), ui::widgets::KeyboardState::Locked);

        QTimer::singleShot(20, &session.widget, [&] {
            session.widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);
        });
        const auto unlocked = session.wait({{"after_sequence", 0}});
        QVERIFY2(!unlocked.value("isError").toBool(), qPrintable(text(unlocked)));
        QCOMPARE(session.widget.keyboardState(), ui::widgets::KeyboardState::Unlocked);
    }

    void waitForDisplayTimesOut() {
        Session session;
        session.registry.noteHostDisplay(QStringLiteral("s"));
        const auto result = session.wait({{"after_sequence", 1}, {"timeout", 50}});
        QVERIFY(result.value("isError").toBool());
        QVERIFY2(text(result).contains("Timed out waiting for a host display"), qPrintable(text(result)));
        QCOMPARE(sequence(result), 1);
    }

    // No display follows any more: the wait ends without using up its timeout.
    void waitForDisplayFailsWhenNoDisplayCanFollow_data() {
        QTest::addColumn<QString>("event");
        QTest::addColumn<QString>("message");
        QTest::newRow("connection ended") << "disconnect" << "host connection ended";
        QTest::newRow("session closed") << "close" << "session was closed";
        QTest::newRow("key refused") << "error lock" << "error-locked";
    }

    void waitForDisplayFailsWhenNoDisplayCanFollow() {
        QFETCH(QString, event);
        QFETCH(QString, message);
        Session session;
        QTimer::singleShot(20, &session.widget, [&] {
            if (event == "disconnect")
                session.registry.setConnectionState(QStringLiteral("s"), mcp::McpConnectionState::Disconnected);
            else if (event == "close")
                session.registry.removeSession(QStringLiteral("s"));
            else
                session.widget.setKeyboardState(ui::widgets::KeyboardState::ErrorLocked);
        });
        QElapsedTimer clock;
        clock.start();
        const auto result = session.wait({{"after_sequence", 0}, {"timeout", 20000}});
        QVERIFY(result.value("isError").toBool());
        QVERIFY2(text(result).contains(message), qPrintable(text(result)));
        QVERIFY(clock.elapsed() < 10000);
    }

    void waitForDisplayRejectsInvalidArguments_data() {
        QTest::addColumn<QJsonObject>("args");
        QTest::addColumn<QString>("message");
        QTest::newRow("negative number") << QJsonObject{{"after_sequence", -1}} << "after_sequence";
        QTest::newRow("fractional number") << QJsonObject{{"after_sequence", 1.5}} << "after_sequence";
        QTest::newRow("number as string") << QJsonObject{{"after_sequence", "1"}} << "after_sequence";
        QTest::newRow("no boolean") << QJsonObject{{"require_unlocked", "yes"}} << "require_unlocked";
        QTest::newRow("timeout") << QJsonObject{{"timeout", 0}} << "Timeout must be";
    }

    void waitForDisplayRejectsInvalidArguments() {
        QFETCH(QJsonObject, args);
        QFETCH(QString, message);
        Session session;
        const auto result = session.wait(args);
        QVERIFY(result.value("isError").toBool());
        QVERIFY2(text(result).contains(message), qPrintable(text(result)));
    }

    void waitForDisplayCanBeCancelledAndEndsWithItsRequest() {
        Session session;
        mcp::McpRequestCancellation cancelled, open;
        auto lifetime = std::make_unique<QObject>();
        QList<QJsonObject> results;
        const QJsonObject args{{"session_id", "s"}, {"after_sequence", 0}};
        const auto start = [&](mcp::McpRequestCancellation *cancellation) {
            return session.handler.callTool(QStringLiteral("wait_for_display"), args,
                                            {lifetime.get(), cancellation,
                                             [&](const QJsonObject &result) { results.append(result); }});
        };
        QVERIFY(start(&cancelled).isEmpty());
        cancelled.cancel();
        QTRY_COMPARE(results.size(), 1);
        QVERIFY(results.first().value("isError").toBool());
        QVERIFY2(text(results.first()).contains("cancelled"), qPrintable(text(results.first())));

        QVERIFY(start(&open).isEmpty());
        lifetime.reset(); // the client has gone
        session.registry.noteHostDisplay(QStringLiteral("s"));
        QTest::qWait(20);
        QCOMPARE(results.size(), 1);
    }

  private:
    struct Session {
        Session() : handler(&registry) {
            widget.setScreenSize(24, 80);
            widget.setKeyboardState(ui::widgets::KeyboardState::Unlocked);
            mcp::McpSessionInfo info;
            info.sessionId = QStringLiteral("s");
            info.state = mcp::McpConnectionState::Ready;
            registry.addSession(info);
            registry.setDisplayWidget(QStringLiteral("s"), &widget);
        }
        QJsonObject call(const QString &tool, QJsonObject args = {}) {
            args["session_id"] = "s";
            return handler.callTool(tool, args);
        }
        QJsonObject wait(const QJsonObject &args) { return call(QStringLiteral("wait_for_display"), args); }

        ui::widgets::Q5250ScreenWidget widget;
        mcp::McpSessionRegistry registry;
        mcp::McpToolHandler handler;
    };

    static QString text(const QJsonObject &result) {
        return result.value("content").toArray().first().toObject().value("text").toString();
    }

    static int sequence(const QJsonObject &result) {
        return result.value("_meta").toObject().value("5250ng/display").toObject()
            .value("sequence").toInt(-1);
    }
};

QTEST_MAIN(TestMcpDisplaySequence)
#include "test_mcp_display_sequence.moc"
