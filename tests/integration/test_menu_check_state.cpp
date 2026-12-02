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

#include "agent/config.h"
#include "session/config.h"
#include "ui/main_window.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/QAgentPanelWidget/QAgentPanelWidget.h"

#include <QAction>
#include <QDialog>
#include <QEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

class McpWarningObserver : public QObject {
  public:
    QStringList messages;

  protected:
    bool eventFilter(QObject *object, QEvent *event) override {
        if (event->type() != QEvent::Show)
            return false;
        auto *dialog = qobject_cast<QDialog *>(object);
        if (!dialog || dialog->windowTitle() != "MCP Server")
            return false;

        QString message;
        for (auto *label : dialog->findChildren<QLabel *>())
            message += label->text();
        messages.append(message);
        // Reject after Show returns, when the dialog's nested loop is running.
        QMetaObject::invokeMethod(dialog, &QDialog::reject, Qt::QueuedConnection);
        return false;
    }
};

} // namespace

// Toggle items for per-session state (View > Hotspots, Tools > Show cursor
// rules, ...) must show the active tab's state, and be disabled without a
// session.
class TestMenuCheckState : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(m_settingsDir.isValid());
        QCoreApplication::setOrganizationName("5250ng Tests");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                           m_settingsDir.filePath("user"));
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope,
                           m_settingsDir.filePath("system"));
    }

    void togglesFollowTheActiveTab() {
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
        config.setName(QStringLiteral("menu-sync"));
        config.setHostname(QStringLiteral("127.0.0.1"));
        config.setPort(host.serverPort());

        QSettings settings;
        const QString panelSetting = QStringLiteral("AI/showPanelForNewSessions");
        const auto previousPanelSetting = settings.value(panelSetting);
        const auto restorePanelSetting = qScopeGuard([&] {
            if (previousPanelSetting.isValid())
                settings.setValue(panelSetting, previousPanelSetting);
            else
                settings.remove(panelSetting);
            agent::AgentConfig::instance().load();
        });

        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QAction *rules = action(window, "Show &cursor rules");
        QVERIFY(rules);
        QVERIFY(!rules->isEnabled()); // no session yet
        auto *exportHistory = action(window, "Export History...");
        auto *importHistory = action(window, "Import History...");
        QVERIFY(exportHistory && importHistory);
        QVERIFY(!exportHistory->isEnabled());
        QVERIFY(!importHistory->isEnabled());

        settings.setValue(panelSetting, true);
        window.autoConnect(config);
        QTRY_COMPARE_WITH_TIMEOUT(connections, 1, 15000);
        auto *terminal = window.findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(terminal);
        QTRY_COMPARE_WITH_TIMEOUT(window.focusWidget(), terminal, 5000);
        settings.setValue(panelSetting, false);
        window.autoConnect(config);
        QTRY_COMPARE_WITH_TIMEOUT(connections, 2, 15000);
        auto *tabs = window.findChild<QTabWidget *>();
        QTRY_COMPARE_WITH_TIMEOUT(tabs->count(), 2, 5000);
        QVERIFY(exportHistory->isEnabled());
        QVERIFY(importHistory->isEnabled());

        auto *agentPanel = action(window, "&Agent Panel");
        QVERIFY(agentPanel);
        auto *firstPanel = tabs->widget(0)->findChild<ui::widgets::QAgentPanelWidget *>();
        auto *secondPanel = tabs->widget(1)->findChild<ui::widgets::QAgentPanelWidget *>();
        QVERIFY(firstPanel && secondPanel);
        QVERIFY(!firstPanel->isHidden());
        QVERIFY(secondPanel->isHidden());

        tabs->setCurrentIndex(0);
        QVERIFY(agentPanel->isChecked());
        QVERIFY(rules->isEnabled());
        QVERIFY(action(window, "&Hotspots")->isEnabled());
        QVERIFY(!rules->isChecked());
        rules->trigger(); // turn cursor rules on in tab 1 only
        QVERIFY(rules->isChecked());

        tabs->setCurrentIndex(1);
        QVERIFY(!agentPanel->isChecked());
        agentPanel->trigger();
        QVERIFY(!secondPanel->isHidden());
        auto *chat = secondPanel->findChild<QPlainTextEdit *>();
        QVERIFY(chat);
        QCOMPARE(window.focusWidget(), chat);
        QVERIFY2(!rules->isChecked(), "tab 2 shows tab 1's state");
        tabs->setCurrentIndex(0);
        QTRY_COMPARE_WITH_TIMEOUT(window.focusWidget(), terminal, 5000);
        QVERIFY(agentPanel->isChecked());
        QVERIFY(rules->isChecked());

        // With every tab closed, the items cannot act on anything
        while (tabs->count() > 0)
            QMetaObject::invokeMethod(&window, "onCloseTabRequested", Q_ARG(int, 0));
        QVERIFY(!rules->isEnabled());
        QVERIFY(!rules->isChecked());
        QVERIFY(!exportHistory->isEnabled());
        QVERIFY(!importHistory->isEnabled());
        QAction *hotspots = action(window, "&Hotspots");
        QVERIFY(hotspots && !hotspots->isEnabled());
    }

    void operatorInformationReflectsLiveSessionState() {
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));

        MainWindow window;
        session::SessionConfig config;
        config.setHostname(QStringLiteral("127.0.0.1"));
        config.setPort(host.serverPort());
        config.setCodePage(core::CodePage::ID::CP273);
        config.setDeviceName(QStringLiteral("REQUESTED"));
        window.autoConnect(config);
        QTRY_VERIFY(host.hasPendingConnections());
        auto *peer = host.nextPendingConnection();
        peer->write(QByteArray::fromHex("fffa2701fff0fffb19fffb00fffa1801fff0"));

        auto *state = window.findChild<QLabel *>("oiaState");
        auto *codePage = window.findChild<QLabel *>("oiaCodePage");
        auto *device = window.findChild<QLabel *>("oiaDevice");
        auto *system = window.findChild<QLabel *>("oiaSystemName");
        auto *cursor = window.findChild<QLabel *>("oiaCursor");
        auto *tls = window.findChild<QToolButton *>("oiaTls");
        auto *screen = window.findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(state && codePage && device && system && cursor && tls && screen);
        QCOMPARE(codePage->text(), QStringLiteral("CP 273"));
        QTRY_COMPARE(device->text(), QStringLiteral("Device REQUESTED (requested)"));
        QCOMPARE(state->text(), QStringLiteral("X CLOCK"));
        QVERIFY(system->isHidden());
        QVERIFY(tls->isHidden());

        const QByteArray confirmation = QByteArray::fromHex(
            "004912a090000560060020c0003d0000c9f9f0f2e3c1d9c7c5e34040"
            "d8d7c1c4c5e5f0f0f0f1") + QByteArray(35, '\0');
        peer->write(confirmation + QByteArray::fromHex("ffef"));
        QTRY_COMPARE(device->text(), QStringLiteral("Device QPADEV0001"));
        QCOMPARE(state->text(), QStringLiteral("SA"));
        QCOMPARE(system->text(), QStringLiteral("TARGET"));

        screen->moveCursor(4, 19);
        QCOMPARE(cursor->text(), QStringLiteral("05/020"));
        screen->setMessageWaiting(true);
        screen->setInsertMode(true);
        QVERIFY(state->text().contains("MW") && state->text().contains("INS"));
        screen->dispatchMappedAction(core::MappedAction::Enter);
        QVERIFY(state->text().contains("X CLOCK") && !state->text().contains("INS"));
        screen->setKeyboardState(ui::widgets::KeyboardState::Locked);
        QVERIFY(state->text().contains("X SYSTEM") && !state->text().contains("X CLOCK"));

        screen->setKeyboardState(ui::widgets::KeyboardState::Unlocked);
        screen->dispatchCharacter('a'); // A display with no editable fields is protected.
        QVERIFY(state->text().contains("X ERR 0005"));
        QVERIFY(QMetaObject::invokeMethod(&window, "onDisconnect"));
        QTRY_VERIFY(!state->text().contains("SA") && !state->text().contains("X"));
        QVERIFY(device->isHidden() && system->isHidden() && tls->isHidden());
    }

    void operatorInformationUsesOnlyTheCurrentHostPresentation() {
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));

        MainWindow window;
        session::SessionConfig config;
        config.setHostname(QStringLiteral("127.0.0.1"));
        config.setPort(host.serverPort());
        config.setAutoReconnect(true);
        config.setAutoReconnectDelaySeconds(1);
        window.autoConnect(config);
        QTRY_VERIFY(host.hasPendingConnections());
        auto *firstPeer = host.nextPendingConnection();
        const auto negotiation = QByteArray::fromHex("fffb19fffb00fffa1801fff0");
        firstPeer->write(negotiation);

        auto *state = window.findChild<QLabel *>("oiaState");
        auto *system = window.findChild<QLabel *>("oiaSystemName");
        auto *screen = window.findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(state && system && screen);
        QTRY_COMPARE(state->text(), QStringLiteral("X CLOCK"));
        QVERIFY(system->isHidden());

        auto writeScreen = [screen](QTcpSocket *peer, int row, const QString &text) {
            // Output Only, followed by WTD with ordinary display data.
            QByteArray record = QByteArray::fromHex("000012a000000400000204110000110101");
            record[15] = static_cast<char>(row);
            record.append(screen->codePage().fromUnicode(text));
            record[1] = static_cast<char>(record.size());
            peer->write(record + QByteArray::fromHex("ffef"));
        };
        writeScreen(firstPeer, 2, QStringLiteral("System . . . . : FIRST"));
        QTRY_COMPARE(system->text(), QStringLiteral("FIRST"));
        QCOMPARE(state->text(), QStringLiteral("SA"));

        screen->setKeyboardState(ui::widgets::KeyboardState::Locked);
        QVERIFY(state->text().contains("X SYSTEM"));
        screen->setKeyboardState(ui::widgets::KeyboardState::Unlocked);
        screen->setErrorLineRow(1);
        screen->dispatchCharacter('a');
        QVERIFY(state->text().contains("X ERR 0005"));
        firstPeer->disconnectFromHost();
        QTRY_COMPARE(state->text(), QString());
        QVERIFY(system->isHidden());

        QTRY_VERIFY(host.hasPendingConnections());
        auto *nextPeer = host.nextPendingConnection();
        nextPeer->write(negotiation);
        QTRY_COMPARE(state->text(), QStringLiteral("X CLOCK"));
        QVERIFY(system->isHidden());

        writeScreen(nextPeer, 1, QStringLiteral("Welcome"));
        QTRY_COMPARE(state->text(), QStringLiteral("SA"));
        QVERIFY(system->isHidden());
        writeScreen(nextPeer, 2, QStringLiteral("System . . . . : SECOND"));
        QTRY_COMPARE(system->text(), QStringLiteral("SECOND"));
        QVERIFY(QMetaObject::invokeMethod(&window, "onDisconnect"));
    }

    void mcpListenFailureClearsCheckedState() {
        QTcpServer blocker;
        QVERIFY(blocker.listen(QHostAddress::LocalHost, 0));
        auto &cfg = agent::AgentConfig::instance();
        QSettings settings;
        const QString key = QStringLiteral("AI/mcpServerPort");
        const auto previousPort = settings.value(key);
        const auto reset = qScopeGuard([&] {
            if (previousPort.isValid())
                settings.setValue(key, previousPort);
            else
                settings.remove(key);
            cfg.setMcpServerEnabled(false);
            cfg.load();
        });
        settings.setValue(key, int(blocker.serverPort()));
        settings.sync();
        QCOMPARE(settings.status(), QSettings::NoError);
        cfg.load();
        QCOMPARE(cfg.mcpServerPort(), blocker.serverPort());

        McpWarningObserver warnings;
        qApp->installEventFilter(&warnings);
        const auto removeObserver = qScopeGuard([&] { qApp->removeEventFilter(&warnings); });

        cfg.setMcpServerEnabled(true); // As with --enable-mcp-server on startup.
        MainWindow window;
        window.show();
        QAction *enabled = action(window, "&Enabled");
        QVERIFY(enabled);
        QVERIFY(!enabled->isChecked());
        QVERIFY(!cfg.mcpServerEnabled());
        QTRY_COMPARE_WITH_TIMEOUT(warnings.messages.size(), 1, 5000);
        QVERIFY(warnings.messages.at(0).contains("MCP server failed to start"));

        enabled->trigger();
        QVERIFY(!enabled->isChecked());
        QVERIFY(!cfg.mcpServerEnabled());
        QTRY_COMPARE_WITH_TIMEOUT(warnings.messages.size(), 2, 5000);
        QVERIFY(warnings.messages.at(1).contains("MCP server failed to start"));

        blocker.close();
        enabled->trigger();
        QVERIFY(enabled->isChecked());
        QVERIFY(cfg.mcpServerEnabled());
        enabled->trigger();
    }

  private:
    QTemporaryDir m_settingsDir;

    static QAction *action(MainWindow &window, const QString &text) {
        for (QAction *a : window.findChildren<QAction *>())
            if (a->text() == text)
                return a;
        return nullptr;
    }
};

QTEST_MAIN(TestMenuCheckState)
#include "test_menu_check_state.moc"
