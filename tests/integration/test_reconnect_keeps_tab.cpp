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
#include "core/keyboard_mapping.h"
#include "mcp/McpHttpParser.h"
#include "mcp/McpServer.h"
#include "session/config.h"
#include "session/manager.h"
#include "ui/main_window.h"
#include "ui/widgets/QAgentPanelWidget/QAgentPanelWidget.h"
#include "../unit/mcp_test_transport.h"

#include <QApplication>
#include <QFile>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QtUiStyle/TitleBar.h>
#include <QScopeGuard>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabBar>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

// Keep the real provider's conversation state while capturing tool results locally.
class ReconnectProvider : public agent::OpenAiProvider {
  public:
    using agent::OpenAiProvider::OpenAiProvider;
    QList<agent::ToolResult> results;
    void sendToolResult(const agent::ToolResult &result) override { results.append(result); }
    void sendMessage(const QString &, const QString &) override {}
    void seedHistory() { m_conversationHistory.append(QStringLiteral("One prior turn")); }
    qsizetype historySize() const { return m_conversationHistory.size(); }
};

// Issue #470: Reconnect closed the tab and opened a new one at the end of
// the tab bar, under the profile's name instead of the tab's label.
class TestReconnectKeepsTab : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(m_settingsDirectory.isValid());
        QCoreApplication::setOrganizationName("5250ng Tests");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDirectory.filePath("user"));
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, m_settingsDirectory.filePath("system"));
    }

    void scriptKeysIgnorePhysicalRemaps_data() {
        QTest::addColumn<bool>("startup");
        QTest::newRow("desktop") << false;
        QTest::newRow("startup") << true;
    }

    void scriptKeysIgnorePhysicalRemaps() {
        QFETCH(bool, startup);
        MainWindow window;
        auto &mapping = core::KeyboardMapping::instance();
        const auto originalBindings = mapping.allBindings();
        const auto restore = qScopeGuard([&] { mapping.replaceAllBindings(originalBindings); });
        mapping.resetToDefaults();
        mapping.setBinding({Qt::Key_Tab, Qt::NoModifier}, core::MappedAction::Home);
        mapping.setBinding({Qt::Key_F5, Qt::NoModifier}, core::MappedAction::PF3);

        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        connect(&host, &QTcpServer::newConnection, &host, [&] {
            auto *socket = host.nextPendingConnection();
            socket->write(QByteArray::fromHex("FFFB00FFFD00FFFB19FFFD19FFFD18FFFA1801FFF0"));
            QByteArray record = QByteArray::fromHex(
                "000012A0000004000003041100081101011D40002000041102011D4000200004130102");
            record[1] = static_cast<char>(record.size());
            socket->write(record + QByteArray::fromHex("FFEF"));
        });
        const QString script = QStringLiteral("PRESS TAB\nPRESS F5\n");
        session::SessionConfig config;
        config.setHostname("127.0.0.1");
        config.setPort(host.serverPort());
        if (startup)
            config.setStartupScriptSource(script);

        window.autoConnect(config);
        ui::widgets::Q5250ScreenWidget *display = nullptr;
        QTRY_VERIFY((display = window.findChild<ui::widgets::Q5250ScreenWidget *>()));
        QSignalSpy response(display, &ui::widgets::Q5250ScreenWidget::inputReady);
        QTRY_COMPARE(display->screenBuffer()->fields().size(), 2);

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        if (!startup) {
            QFile file(directory.filePath("local-keys.5250script"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(script.toUtf8()), script.toUtf8().size());
            file.close();
            QVERIFY(QMetaObject::invokeMethod(&window, "onRunScript", Q_ARG(QString, file.fileName())));
        }
        QTRY_COMPARE(response.size(), 1);
        QCOMPARE(response.takeFirst().first().toByteArray(), QByteArray::fromHex("020235"));
    }

    void printerTabSwitchesAndClosesAlongsideTerminalTabs() {
        MainWindow window;
        auto *tabs = window.findChild<QTabWidget *>();
        QVERIFY(tabs);
        QVERIFY(QMetaObject::invokeMethod(&window, "onNewPrinterSession"));
        QCOMPARE(tabs->count(), 1);
        auto *printer = tabs->currentWidget();
        QVERIFY(printer->findChild<QWidget *>("printerJobs"));

        QAction *printScreen = nullptr;
        for (auto *action : window.findChildren<QAction *>()) {
            if (action->text().contains("Print Screen"))
                printScreen = action;
        }
        QVERIFY(printScreen);
        QVERIFY(!printScreen->isEnabled());

        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        session::SessionConfig config;
        config.setHostname(QStringLiteral("127.0.0.1"));
        config.setPort(host.serverPort());
        auto *mcp = window.findChild<mcp::McpServer *>();
        QVERIFY(mcp);
        emit mcp->createSessionRequested(QStringLiteral("printer-background-test"), config);
        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->currentWidget(), printer);
        QVERIFY(!printScreen->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(&window, "onCloseTabRequested", Q_ARG(int, 1)));
        QCOMPARE(tabs->count(), 1);

        window.autoConnect(config);
        QTRY_COMPARE(tabs->count(), 2);
        auto *terminal = tabs->currentWidget();
        QVERIFY(terminal != printer);
        QVERIFY(printScreen->isEnabled());

        tabs->tabBar()->moveTab(0, 1);
        QCOMPARE(tabs->currentWidget(), terminal);
        tabs->setCurrentWidget(printer);
        QVERIFY(!printScreen->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(&window, "onCloseTabRequested", Q_ARG(int, 0)));
        QCOMPARE(tabs->currentWidget(), printer);
        QCOMPARE(tabs->count(), 1);
        QVERIFY(!printScreen->isEnabled());
        QTcpServer printerHost;
        QVERIFY(printerHost.listen(QHostAddress::LocalHost, 0));
        auto *hostname = printer->findChild<QLineEdit *>("printerHost");
        auto *port = printer->findChild<QSpinBox *>("printerPort");
        auto *connectPrinter = printer->findChild<QPushButton *>("printerConnect");
        QVERIFY(hostname && port && connectPrinter);
        hostname->setText(QStringLiteral("127.0.0.1"));
        port->setValue(printerHost.serverPort());
        connectPrinter->click();
        QTRY_VERIFY(printerHost.hasPendingConnections());
        auto *peer = printerHost.nextPendingConnection();
        auto *close = qobject_cast<QPushButton *>(tabs->tabBar()->tabButton(0, QTabBar::RightSide));
        QVERIFY(close);
        close->click();
        QCOMPARE(tabs->count(), 0);
        QTRY_COMPARE(peer->state(), QAbstractSocket::UnconnectedState);
    }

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
        const QString tabLabel = QStringLiteral("reconnect-first-visual-label");
        QString renameTitle;
        QTimer::singleShot(0, window, [&] {
            auto *dialog = window->findChild<QInputDialog *>();
            if (!dialog) return;
            renameTitle = dialog->windowTitle();
            dialog->setTextValue(tabLabel);
            dialog->accept();
        });
        QVERIFY(QMetaObject::invokeMethod(window, "onRenameTabRequested", Q_ARG(int, 0)));
        QCOMPARE(renameTitle, QStringLiteral("Rename Tab"));
        QCOMPARE(tabs->tabText(0), tabLabel);
        QWidget *second = tabs->widget(1);
        tabs->setCurrentIndex(0);
        auto *display = tabs->widget(0)->findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(display);
        display->setReadOnly(true);
        display->setShowCursorRules(true);
        display->setShowFieldProtection(true);
        display->setShowInputFields(true);
        display->setShowCellGrid(true);
        display->setHotspotsEnabled(false);
        core::ScreenSnapshot archived;
        archived.cellData = "pre-reconnect screen";
        archived.rows = 24;
        archived.cols = 80;
        display->screenHistory()->push(archived);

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
        QCOMPARE(tabs->tabText(0), tabLabel);
        QCOMPARE(tabs->widget(1), second); // the other tab did not move
        QCOMPARE(tabs->currentIndex(), 0);
        auto *reopenedDisplay = tabs->widget(0)->findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(reopenedDisplay);
        QVERIFY(reopenedDisplay->isReadOnly());
        QVERIFY(reopenedDisplay->showCursorRules());
        QVERIFY(reopenedDisplay->showFieldProtection());
        QVERIFY(reopenedDisplay->showInputFields());
        QVERIFY(reopenedDisplay->showCellGrid());
        QVERIFY(!reopenedDisplay->hotspotsEnabled());
        QVERIFY(!reopenedDisplay->screenHistory()->search(QStringLiteral("pre-reconnect screen")).isEmpty());
        QVERIFY(!reopenedDisplay->isViewingHistory());
        auto *reopenedPanel = tabs->widget(0)->findChild<ui::widgets::QAgentPanelWidget *>();
        QCOMPARE(reopenedPanel, panel);
        QVERIFY(!reopenedPanel->isHidden());
        QVERIFY(reopenedPanel->findChild<QTextBrowser *>()->toPlainText().contains("A previous reply"));
        QCOMPARE(provider->historySize(), qsizetype(1));
        QCOMPARE(provider->results.size(), 1);
        QCOMPARE(provider->results.first().toolCallId, call.id);
        QVERIFY(!provider->results.first().success);
        QVERIFY(provider->results.first().output.contains("reconnected"));

        session::SessionManager sessions;
        session::SessionConfig saved;
        QVERIFY(sessions.loadSession(QStringLiteral("reconnect-first"), saved));
        QVERIFY(!sessions.loadSession(tabLabel, saved));

        QTest::qWait(200); // let the closed tab finish its deferred teardown
        delete window;
        session::SessionManager().deleteSession(QStringLiteral("reconnect-first"));
        session::SessionManager().deleteSession(QStringLiteral("reconnect-second"));
    }

    void detachedAgentKeepsItsTabAndConversationOnReconnect() {
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        int connections = 0;
        connect(&host, &QTcpServer::newConnection, this, [&] {
            while (auto *socket = host.nextPendingConnection()) {
                ++connections;
                socket->write(QByteArray::fromHex("fffb00fffd00fffa1801fff0"));
            }
        });
        MainWindow window;
        window.resize(850, 620);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *tabs = window.findChild<QTabWidget *>();
        QVERIFY(tabs);
        session::SessionConfig config;
        config.setHostname("127.0.0.1");
        config.setPort(host.serverPort());
        config.setName("Panel session");
        window.autoConnect(config);
        QTRY_COMPARE_WITH_TIMEOUT(connections, 1, 15000);
        auto *page = tabs->widget(0);
        const auto recordScreen = [](QWidget *page, const QString &text) {
            auto *display = page->findChild<ui::widgets::Q5250ScreenWidget *>();
            QVERIFY(display);
            display->beginHostScreenUpdate();
            const auto bytes = display->codePage().fromUnicode(text);
            for (qsizetype col = 0; col < bytes.size(); ++col)
                display->screenBuffer()->writeChar(0, col, uint8_t(bytes.at(col)), {});
            display->endHostScreenUpdate();
        };
        recordScreen(page, "Original recorded screen");
        using Panel = ui::widgets::QAgentPanelWidget;
        QPointer<Panel> panel = page->findChild<Panel *>();
        QVERIFY(panel);
        if (panel->isHidden())
            QVERIFY(QMetaObject::invokeMethod(&window, "onToggleAgentPanel"));

        auto *input = panel->findChild<QPlainTextEdit *>();
        auto *transcript = panel->findChild<QTextBrowser *>();
        auto *provider = new ReconnectProvider(panel);
        panel->setProvider(provider);
        input->setPlainText("Draft text");
        panel->appendAssistantMessage("Previous reply");
        QPushButton *detach = nullptr;
        for (auto *button : panel->findChildren<QPushButton *>()) {
            if (button->accessibleName() == "Detach Agent Panel")
                detach = button;
        }
        QVERIFY(detach);
        provider->setModel("busy-test-model");
        provider->setApiKey("synthetic-test-key");
        QTest::keyClick(input, Qt::Key_Return);
        QVERIFY(!input->isEnabled());
        detach->click();
        QPointer<qt_ui_style::BaseFramelessWindow> detached =
            qobject_cast<qt_ui_style::BaseFramelessWindow *>(panel->window());
        QVERIFY(detached && panel->window() != &window);
        QVERIFY(detached->isWindow() && detached->windowFlags().testFlag(Qt::FramelessWindowHint));
        QCOMPARE(detached->minimumSize(), QSize(360, 480));
        QVERIFY(panel->isVisible());
        auto *title = detached->titleBar()->findChild<QLabel *>("qtUiStyleTitleLabel");
        QVERIFY(title);
        QCOMPARE(title->textFormat(), Qt::PlainText);
        QCOMPARE(title->text(), QString("Agent: %1").arg(tabs->tabText(0)));
        auto *minimize = detached->titleBar()->findChild<QPushButton *>("qtUiStyleMinimizeButton");
        auto *maximize = detached->titleBar()->findChild<QPushButton *>("qtUiStyleMaximizeButton");
        auto *close = detached->titleBar()->findChild<QPushButton *>("qtUiStyleCloseButton");
        QVERIFY(minimize && maximize && close);
        QVERIFY(!page->findChild<Panel *>());
        auto *stop = qobject_cast<QPushButton *>(panel->focusWidget());
        QVERIFY(stop && stop->text() == "Stop");
        stop->click();
        input->setPlainText("Draft text");

        config.setName("Other session");
        window.autoConnect(config);
        QTRY_COMPARE_WITH_TIMEOUT(connections, 2, 15000);
        QCOMPARE(tabs->currentIndex(), 1);
        recordScreen(tabs->widget(1), "Other recorded screen");
        emit provider->toolCallReceived({"history", agent::kToolReadScreenHistory, R"({"index":0})", {}});
        QCOMPARE(provider->results.size(), 1);
        QVERIFY(provider->results.constLast().success);
        QVERIFY(provider->results.constLast().output.contains("Original recorded screen"));
        QVERIFY(!provider->results.constLast().output.contains("Other recorded screen"));
        QCOMPARE(tabs->currentIndex(), 1);
        emit provider->responseReceived("Historical reply");

        QPushButton *showSession = nullptr;
        for (auto *button : panel->findChildren<QPushButton *>()) {
            if (button->text() == "Show session")
                showSession = button;
        }
        QVERIFY(showSession && showSession->isVisible());
        showSession->click();
        QVERIFY(tabs->tabBar()->tabData(0).toMap().value("agentBlink").toBool());
        QCOMPARE(tabs->currentIndex(), 0);
        QTRY_VERIFY(!tabs->tabBar()->tabData(0).toMap().contains("agentBlink"));

        QTimer::singleShot(0, [] {
            if (auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
                dialog->setTextValue("<b>Renamed panel session</b>");
                dialog->accept();
            }
        });
        QVERIFY(QMetaObject::invokeMethod(&window, "onRenameTabRequested", Q_ARG(int, 0)));
        QCOMPARE(title->text(), QString("Agent: <b>Renamed panel session</b>"));
        QVERIFY(QMetaObject::invokeMethod(&window, "onReconnect"));
        QTRY_COMPARE_WITH_TIMEOUT(connections, 3, 15000);
        QVERIFY(detached && panel && panel->isVisible());
        QCOMPARE(panel->window(), detached.data());
        QCOMPARE(input->toPlainText(), QString("Draft text"));
        QVERIFY(transcript->toPlainText().contains("Previous reply"));
        QCOMPARE(title->text(), QString("Agent: <b>Renamed panel session</b>"));
        emit provider->toolCallReceived(
            {"retained", agent::kToolListScreenHistory, R"({"search":"Original recorded screen"})", {}});
        QCOMPARE(provider->results.size(), 2);
        QVERIFY(provider->results.constLast().success);
        QVERIFY(provider->results.constLast().output.contains("Original recorded screen"));
        emit provider->responseReceived("Retained history reply");

        close->click();
        QTRY_VERIFY(!detached);
        QCOMPARE(tabs->widget(0)->findChild<Panel *>(), panel.data());
        detach->click();
        detached = qobject_cast<qt_ui_style::BaseFramelessWindow *>(panel->window());
        QVERIFY(detached && panel->window() != &window);
        input->setFocus();
        QTRY_VERIFY(input->hasFocus());
        QTest::keySequence(detached->windowHandle(), QKeySequence(QKeySequence::Close));
        QTRY_VERIFY(!detached);
        QCOMPARE(tabs->widget(0)->findChild<Panel *>(), panel.data());

        detach->click();
        detached = qobject_cast<qt_ui_style::BaseFramelessWindow *>(panel->window());
        QVERIFY(detached && panel->window() != &window);
        QVERIFY(QMetaObject::invokeMethod(&window, "onCloseTabRequested", Q_ARG(int, 0)));
        QTRY_VERIFY(!detached && !panel);
        QCOMPARE(tabs->count(), 1);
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
        auto *display = tabs->widget(1)->findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(display && display->isReadOnly());
        display->setReadOnly(false);

        QVERIFY(QMetaObject::invokeMethod(window, "onReconnect"));
        QTRY_COMPARE_WITH_TIMEOUT(connections, 3, 15000);

        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->currentIndex(), 1);
        QVERIFY(tabs->tabToolTip(1).contains(QStringLiteral("mcp-reconnect-id")));
        auto *reopenedDisplay = tabs->widget(1)->findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(reopenedDisplay && !reopenedDisplay->isReadOnly());

        QTest::qWait(200);
        delete window;
    }

    void mcpCreateWaitsForNegotiationIndependentlyAndPreservesRequestOrder() {
        MainWindow window;
        auto *mcp = window.findChild<mcp::McpServer *>();
        QVERIFY(mcp);
        mcp->stop();
        QVERIFY(mcp->start(0));
        const auto firstClient = mcp_test::initialize(*mcp);
        const auto secondClient = mcp_test::initialize(*mcp);
        QVERIFY(!firstClient.isEmpty() && !secondClient.isEmpty());

        auto create = [](int id, quint16 port, int seconds) {
            return QJsonDocument(QJsonObject{
                {"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"},
                {"params", QJsonObject{
                    {"name", "create_session"},
                    {"arguments", QJsonObject{{"hostname", "127.0.0.1"}, {"port", port},
                                               {"await_ready_seconds", seconds}}},
                }},
            }).toJson(QJsonDocument::Compact);
        };
        auto outcome = [](const QJsonObject &rpc) {
            return rpc.value("result").toObject().value("_meta").toObject()
                       .value("5250ng/connection").toObject();
        };
        auto post = [mcp](const QByteArray &client, const QByteArray &body) {
            return "POST /mcp HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\n"
                + mcp_test::requestHeaders(*mcp, client)
                + "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body;
        };
        auto body = [](QByteArray &message) {
            const auto headerEnd = message.indexOf("\r\n\r\n");
            if (headerEnd < 0)
                return QJsonDocument();
            const auto bodySize = mcp_test::headerValue(message.left(headerEnd), "Content-Length").toInt();
            const auto responseSize = headerEnd + 4 + bodySize;
            if (message.size() < responseSize)
                return QJsonDocument();
            const auto doc = QJsonDocument::fromJson(message.mid(headerEnd + 4, bodySize));
            message.remove(0, responseSize);
            return doc;
        };
        const QByteArray ping = R"({"jsonrpc":"2.0","id":4,"method":"ping"})";
        const QByteArray notify = R"({"jsonrpc":"2.0","method":"notifications/ignored"})";
        const QString padding(2 * mcp::McpHttpParser::kMaxHeaderSize, QLatin1Char('x'));
        const QByteArray pipelinedPing = QJsonDocument(QJsonObject{
            {"jsonrpc", "2.0"}, {"id", 5}, {"method", "ping"},
            {"params", QJsonObject{{"padding", padding}}},
        }).toJson(QJsonDocument::Compact);
        QTcpServer stalledHost;
        QVERIFY(stalledHost.listen(QHostAddress::LocalHost, 0));
        QTcpSocket slowClient;
        slowClient.connectToHost(QHostAddress::LocalHost, mcp->port());
        QVERIFY(slowClient.waitForConnected(5000));
        slowClient.write(post(firstClient, "[" + create(1, stalledHost.serverPort(), 2)
                                          + "," + notify + "," + ping + "]")
                         + post(firstClient, pipelinedPing));
        QTRY_VERIFY(stalledHost.hasPendingConnections());
        auto *stalled = stalledHost.nextPendingConnection();
        QVERIFY(stalled);
        QTcpSocket *acceptedPeer = nullptr;
        for (auto *peer : mcp->findChildren<QTcpSocket *>()) {
            if (peer->peerPort() == slowClient.localPort())
                acceptedPeer = peer;
        }
        QVERIFY(acceptedPeer);
        QCOMPARE(acceptedPeer->readBufferSize(), mcp::McpHttpParser::kMaxHeaderSize);

        QTcpServer readyHost;
        QVERIFY(readyHost.listen(QHostAddress::LocalHost, 0));
        connect(&readyHost, &QTcpServer::newConnection, this, [&readyHost] {
            readyHost.nextPendingConnection()->write(
                QByteArray::fromHex("fffb00fffd00fffa1801fff0"));
        });
        QByteArray fastMessage = mcp_test::post(*mcp, create(2, readyHost.serverPort(), 5), secondClient);
        const auto ready = outcome(body(fastMessage).object());
        QCOMPARE(ready.value("status").toString(), QStringLiteral("ready"));
        QVERIFY(ready.value("ready").toBool());
        QCOMPARE(ready.value("port").toInt(), readyHost.serverPort());
        QCOMPARE(slowClient.bytesAvailable(), qint64(0));

        QTRY_VERIFY_WITH_TIMEOUT(slowClient.bytesAvailable() > 0, 4000);
        QByteArray slowMessage;
        auto readReply = [&](QJsonDocument &reply) {
            if (reply.isNull()) {
                slowMessage += slowClient.readAll();
                reply = body(slowMessage);
            }
            return !reply.isNull();
        };
        QJsonDocument batch;
        QTRY_VERIFY(readReply(batch));
        QCOMPARE(batch.array().size(), 2);
        const auto timeout = outcome(batch.array().at(0).toObject());
        QCOMPARE(timeout.value("status").toString(), QStringLiteral("timeout"));
        QCOMPARE(timeout.value("state").toString(), QStringLiteral("negotiating"));
        QVERIFY(!timeout.value("ready").toBool());
        QVERIFY(!timeout.value("session_id").toString().isEmpty());
        QVERIFY(timeout.value("session_id") != ready.value("session_id"));
        QCOMPARE(batch.array().at(1).toObject().value("id").toInt(), 4);
        QJsonDocument pipelinedReply;
        QTRY_VERIFY(readReply(pipelinedReply));
        QCOMPARE(pipelinedReply.object().value("id").toInt(), 5);

        QTcpServer failingHost;
        QVERIFY(failingHost.listen(QHostAddress::LocalHost, 0));
        connect(&failingHost, &QTcpServer::newConnection, this, [&failingHost] {
            failingHost.nextPendingConnection()->abort();
        });
        QByteArray failureMessage = mcp_test::post(*mcp, create(3, failingHost.serverPort(), 5), secondClient);
        const auto failedRpc = body(failureMessage).object();
        const auto failure = outcome(failedRpc);
        QVERIFY(failedRpc.value("result").toObject().value("isError").toBool());
        QCOMPARE(failure.value("status").toString(), QStringLiteral("failed"));
        QVERIFY(!failure.value("error").toString().isEmpty());
        QVERIFY(failure.value("session_id") != ready.value("session_id"));

        const QByteArray list = R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"list_sessions"}})";
        QByteArray listMessage = mcp_test::post(*mcp, list, firstClient);
        const auto sessions = body(listMessage).object().value("result").toObject()
                                  .value("_meta").toObject().value("5250ng/connections").toArray();
        QHash<QString, QJsonObject> byId;
        for (const auto &session : sessions)
            byId.insert(session.toObject().value("session_id").toString(), session.toObject());
        QCOMPARE(byId.size(), 3);
        QCOMPARE(byId.value(timeout.value("session_id").toString()).value("state"), timeout.value("state"));
        QCOMPARE(byId.value(failure.value("session_id").toString()).value("error"), failure.value("error"));

        QTcpServer disconnectHost;
        QVERIFY(disconnectHost.listen(QHostAddress::LocalHost, 0));
        auto *tabs = window.findChild<QTabWidget *>();
        QVERIFY(tabs);
        connect(&disconnectHost, &QTcpServer::newConnection, &window, [&] {
            disconnectHost.nextPendingConnection();
            tabs->setCurrentIndex(tabs->count() - 1);
            QVERIFY(QMetaObject::invokeMethod(&window, "onDisconnect"));
        });
        QByteArray stoppedMessage = mcp_test::post(*mcp, create(6, disconnectHost.serverPort(), 15), firstClient);
        const auto stoppedRpc = body(stoppedMessage).object();
        const auto stopped = outcome(stoppedRpc);
        QVERIFY(stoppedRpc.value("result").toObject().value("isError").toBool());
        QCOMPARE(stopped.value("status").toString(), QStringLiteral("disconnected"));
        QCOMPARE(stopped.value("state").toString(), QStringLiteral("disconnected"));
        QCOMPARE(stopped.value("error").toString(), QStringLiteral("Disconnected by user."));
    }

  private:
    QTemporaryDir m_settingsDirectory;
};

QTEST_MAIN(TestReconnectKeepsTab)
#include "test_reconnect_keeps_tab.moc"
