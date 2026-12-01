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
#include <QLabel>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest/QtTest>

// Toggle items for per-session state (View > Hotspots, Tools > Show cursor
// rules, ...) must show the active tab's state, and be disabled without a
// session.
class TestMenuCheckState : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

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
        QTest::qWait(100); // Let first-tab visibility and focus events settle.
        {
            QWidget *fw = window.focusWidget();
            qInfo().noquote() << "DIAG focus after connect:" << (fw ? QString("%1/%2").arg(fw->metaObject()->className(), fw->objectName()) : "null")
                              << "appFocus:" << (QApplication::focusWidget() ? QApplication::focusWidget()->metaObject()->className() : "null")
                              << "activeWindow:" << (QApplication::activeWindow() == &window)
                              << "terminalVisible:" << terminal->isVisible()
                              << "terminalPolicy:" << int(terminal->focusPolicy());
            QWidget *w = &window; QStringList chain;
            for (int i = 0; i < 8; ++i) { w = w->nextInFocusChain(); chain << QString("%1/%2(%3)").arg(w->metaObject()->className(), w->objectName()).arg(int(w->focusPolicy())); }
            qInfo().noquote() << "DIAG focus chain:" << chain.join(" -> ");
        }
        QCOMPARE(window.focusWidget(), terminal);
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
        QCoreApplication::processEvents();
        QCOMPARE(window.focusWidget(), terminal);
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
        settings.setValue(key, blocker.serverPort());

        QString errorMessage;
        QTimer dismiss;
        connect(&dismiss, &QTimer::timeout, &dismiss, [&] {
            static int tick = 0;
            ++tick;
            QStringList tops;
            for (QWidget *w : QApplication::topLevelWidgets())
                if (w->isVisible())
                    tops << QString("%1[%2]modal=%3").arg(w->metaObject()->className(), w->windowTitle()).arg(w->isModal());
            auto *dialog = QApplication::activeModalWidget();
            if (tick % 25 == 1 || dialog)
                qInfo().noquote() << "DIAG tick" << tick << "activeModal="
                                  << (dialog ? QString("%1[%2]").arg(dialog->metaObject()->className(), dialog->windowTitle()) : QString("null"))
                                  << "visibleTops=" << tops.join(", ");
            if (!dialog || dialog->windowTitle() != "MCP Server")
                return;
            for (auto *label : dialog->findChildren<QLabel *>())
                errorMessage += label->text();
            dialog->close();
        });
        dismiss.start(20);

        cfg.setMcpServerEnabled(true); // As with --enable-mcp-server on startup.
        qInfo() << "DIAG before MainWindow, blocker port" << blocker.serverPort();
        MainWindow window;
        qInfo() << "DIAG after MainWindow checked" << action(window, "&Enabled")->isChecked();
        QAction *enabled = action(window, "&Enabled");
        QVERIFY(enabled);
        QVERIFY(!enabled->isChecked());
        QVERIFY(!cfg.mcpServerEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(errorMessage.contains("MCP server failed to start"), 20000);
        qInfo() << "DIAG first dialog seen";

        errorMessage.clear();
        enabled->trigger();
        QVERIFY(!enabled->isChecked());
        QVERIFY(!cfg.mcpServerEnabled());
        QTRY_VERIFY(errorMessage.contains("MCP server failed to start"));

        blocker.close();
        enabled->trigger();
        QVERIFY(enabled->isChecked());
        QVERIFY(cfg.mcpServerEnabled());
        enabled->trigger();
    }

  private:
    static QAction *action(MainWindow &window, const QString &text) {
        for (QAction *a : window.findChildren<QAction *>())
            if (a->text() == text)
                return a;
        return nullptr;
    }
};

QTEST_MAIN(TestMenuCheckState)
#include "test_menu_check_state.moc"
