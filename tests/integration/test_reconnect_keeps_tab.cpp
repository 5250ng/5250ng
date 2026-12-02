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

#include "agent/providers/openai_provider.h"
#include "agent/tool_definitions.h"
#include "mcp/McpServer.h"
#include "session/config.h"
#include "session/manager.h"
#include "ui/main_window.h"
#include "ui/widgets/QAgentPanelWidget/QAgentPanelWidget.h"

#include <QApplication>
#include <QFile>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest/QtTest>

// Keep the real provider's conversation state while capturing tool results locally.
class ReconnectProvider : public agent::OpenAiProvider {
  public:
    using agent::OpenAiProvider::OpenAiProvider;
    QList<agent::ToolResult> results;
    void sendToolResult(const agent::ToolResult &result) override { results.append(result); }
    void seedHistory() { m_conversationHistory.append(QStringLiteral("One prior turn")); }
    qsizetype historySize() const { return m_conversationHistory.size(); }
};

// Issue #470: Reconnect closed the tab and opened a new one at the end of
// the tab bar, under the profile's name instead of the tab's label.
class TestReconnectKeepsTab : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

    void logsRenderedScreensAndProtocolWithoutNonDisplayData() {
        QSettings settings;
        using Log = core::SessionLogger;
        const QString key = QString::fromLatin1(Log::kVerbositySetting);
        const QVariant previous = settings.value(key);
        const auto restoreSetting = qScopeGuard([&]() {
            if (previous.isValid())
                settings.setValue(key, previous);
            else
                settings.remove(key);
        });
        settings.setValue(key, int(Log::FullProtocol));

        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        QTcpSocket *peer = nullptr;
        connect(&host, &QTcpServer::newConnection, this, [&]() {
            peer = host.nextPendingConnection();
            if (peer)
                peer->write(QByteArray::fromHex("fffb00fffd00fffa1801fff0"));
        });
        session::SessionConfig config;
        config.setHostname(QStringLiteral("127.0.0.1"));
        config.setPort(host.serverPort());
        MainWindow window;
        window.autoConnect(config);
        QTRY_VERIFY(peer);

        auto *log = window.findChild<Log *>();
        QVERIFY(log);
        QVERIFY(QMetaObject::invokeMethod(&window, "onToggleSessionLogging"));
        QVERIFY(log->isActive());
        QCOMPARE(log->verbosity(), Log::FullProtocol);
        const QString logPath = log->filePath();
        auto *screen = window.findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(screen);
        const auto readLog = [&]() {
            QFile file(logPath);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };

        // Host display contains a visible label and an input field with the
        // non-display attribute. Its host-provided value is invisible.
        QByteArray payload = QByteArray::fromHex("0411000811010120");
        payload += core::EBCDIC::stringToEBCDIC("Logged display");
        payload += QByteArray::fromHex("11050a1d4000270008");
        payload += core::EBCDIC::stringToEBCDIC("HOSTHIDE");
        QByteArray record = QByteArray::fromHex("000012a0000004000003");
        record += payload;
        record[0] = char(record.size() >> 8);
        record[1] = char(record.size());
        record += QByteArray::fromHex("ffef");
        peer->write(record);
        QTRY_VERIFY(readLog().contains("Logged display"));

        screen->moveCursor(4, 10);
        QVERIFY(screen->screenBuffer()->attributes(4, 10).nonDisplay);
        screen->dispatchCharacter(QChar('Z'));
        screen->dispatchMappedAction(core::MappedAction::Enter);
        QTRY_VERIFY(readLog().contains("[SEND]"));
        QByteArray result = readLog();
        QVERIFY(result.contains("--- Screen #"));
        QVERIFY(result.contains("[KEY] [redacted]"));
        QVERIFY(result.contains("[AID] 0xf1"));
        QVERIFY(result.contains(QByteArray("[RECV] ") + QByteArray::number(record.size() - 2) + " bytes"));
        QVERIFY(!result.contains("HOSTHIDE"));
        QVERIFY(!result.contains("[KEY] Z"));
        QVERIFY(!result.contains("e9 d6 e2 e3 c8 c9 c4 c5"));

        log->stop();
        QVERIFY(log->start(logPath, Log::ScreensOnly));
        const int offset = readLog().size();
        screen->setKeyboardState(ui::widgets::KeyboardState::Unlocked);
        screen->moveCursor(4, 10);
        screen->dispatchCharacter(QChar('Z'));
        screen->dispatchMappedAction(core::MappedAction::Enter);
        log->stop();
        result = readLog().mid(offset);
        QVERIFY(!result.contains("[KEY]"));
        QVERIFY(!result.contains("[AID]"));
        QVERIFY(!result.contains("[SEND]"));
        QVERIFY(QFile::remove(logPath));
    }

    void reconnectKeepsPositionAndLabel() {
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        int connections = 0;
        connect(&host, &QTcpServer::newConnection, this, [&]() {
            while (QTcpSocket *socket = host.nextPendingConnection()) {
                ++connections;
                socket->write(QByteArray::fromHex("fffb00fffd00fffa1801fff0"));
            }
        });

        auto config = [&](const QString &name) {
            session::SessionConfig c;
            c.setName(name);
            c.setHostname(QStringLiteral("127.0.0.1"));
            c.setPort(host.serverPort());
            session::SessionManager().saveSession(c);
            return c;
        };
        MainWindow *window = new MainWindow();
        window->autoConnect(config(QStringLiteral("reconnect-first")));
        QTRY_COMPARE_WITH_TIMEOUT(connections, 1, 15000);
        window->autoConnect(config(QStringLiteral("reconnect-second")));
        QTRY_COMPARE_WITH_TIMEOUT(connections, 2, 15000);

        auto *tabs = window->findChild<QTabWidget *>();
        QVERIFY(tabs);
        QCOMPARE(tabs->count(), 2);
        tabs->setTabText(0, QStringLiteral("Renamed")); // as Rename does
        QWidget *second = tabs->widget(1);
        tabs->setCurrentIndex(0);
        auto *panel = tabs->widget(0)->findChild<ui::widgets::QAgentPanelWidget *>();
        QVERIFY(panel);
        panel->show();
        auto *provider = new ReconnectProvider(panel);
        provider->seedHistory();
        panel->setProvider(provider);
        panel->appendAssistantMessage("A previous reply");
        agent::ToolCall call;
        call.id = "pending-approval";
        call.name = agent::kToolRunScript;
        call.arguments = R"({"script":"WAIT 100"})";
        emit provider->toolCallReceived(call);

        QVERIFY(QMetaObject::invokeMethod(window, "onReconnect"));
        QTRY_COMPARE_WITH_TIMEOUT(connections, 3, 15000);

        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->tabText(0), QStringLiteral("Renamed"));
        QCOMPARE(tabs->widget(1), second); // the other tab did not move
        QCOMPARE(tabs->currentIndex(), 0);
        auto *reopenedPanel = tabs->widget(0)->findChild<ui::widgets::QAgentPanelWidget *>();
        QCOMPARE(reopenedPanel, panel);
        QVERIFY(!reopenedPanel->isHidden());
        QVERIFY(reopenedPanel->findChild<QTextBrowser *>()->toPlainText().contains("A previous reply"));
        QCOMPARE(provider->historySize(), qsizetype(1));
        QCOMPARE(provider->results.size(), 1);
        QCOMPARE(provider->results.first().toolCallId, call.id);
        QVERIFY(!provider->results.first().success);
        QVERIFY(provider->results.first().output.contains("reconnected"));

        QTest::qWait(200); // let the closed tab finish its deferred teardown
        delete window;
        session::SessionManager().deleteSession(QStringLiteral("reconnect-first"));
        session::SessionManager().deleteSession(QStringLiteral("reconnect-second"));
    }

    // An MCP client's tab keeps its session id and stays current when it is
    // reconnected as the last tab: the rule that opens MCP tabs in the
    // background (#413) must not apply to it
    void reconnectedMcpTabStaysCurrent() {
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        int connections = 0;
        connect(&host, &QTcpServer::newConnection, this, [&]() {
            while (QTcpSocket *socket = host.nextPendingConnection()) {
                ++connections;
                socket->write(QByteArray::fromHex("fffb00fffd00fffa1801fff0"));
            }
        });
        session::SessionConfig config;
        config.setName(QStringLiteral("reconnect-user"));
        config.setHostname(QStringLiteral("127.0.0.1"));
        config.setPort(host.serverPort());

        MainWindow *window = new MainWindow();
        window->autoConnect(config);
        QTRY_COMPARE_WITH_TIMEOUT(connections, 1, 15000);
        auto *mcp = window->findChild<mcp::McpServer *>();
        QVERIFY(mcp);
        config.setName(QStringLiteral("reconnect-mcp"));
        emit mcp->createSessionRequested(QStringLiteral("mcp-reconnect-id"), config);
        QTRY_COMPARE_WITH_TIMEOUT(connections, 2, 15000);

        auto *tabs = window->findChild<QTabWidget *>();
        QCOMPARE(tabs->count(), 2);
        QVERIFY(tabs->tabToolTip(1).contains(QStringLiteral("mcp-reconnect-id")));
        tabs->setCurrentIndex(1);

        QVERIFY(QMetaObject::invokeMethod(window, "onReconnect"));
        QTRY_COMPARE_WITH_TIMEOUT(connections, 3, 15000);

        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->currentIndex(), 1);
        QVERIFY(tabs->tabToolTip(1).contains(QStringLiteral("mcp-reconnect-id")));

        QTest::qWait(200);
        delete window;
    }
};

QTEST_MAIN(TestReconnectKeepsTab)
#include "test_reconnect_keeps_tab.moc"
