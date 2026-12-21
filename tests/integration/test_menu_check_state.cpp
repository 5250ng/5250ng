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
#include "core/keyboard_mapping.h"
#include "session/config.h"
#include "session/manager.h"
#include "ui/main_window.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/QAgentPanelWidget/QAgentPanelWidget.h"
#include "ui/widgets/QCRTOverlayWidget/QCRTOverlayWidget.h"

#include <QAction>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolBar>
#include <QUuid>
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
        QCOMPARE(cursor->text(), QStringLiteral("05/20"));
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

    void cursorCoordinatesFollowSessionScreenWidth() {
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        MainWindow window;
        session::SessionConfig config;
        config.setHostname(QStringLiteral("127.0.0.1"));
        config.setPort(host.serverPort());
        config.setScreenRows(24);
        config.setScreenCols(80);
        window.autoConnect(config);
        auto *tabs = window.findChild<QTabWidget *>();
        QVERIFY(tabs);
        QTRY_COMPARE(tabs->count(), 1);

        config.setScreenRows(27);
        config.setScreenCols(132);
        window.autoConnect(config);

        QTRY_COMPARE(tabs->count(), 2);
        tabs->setCurrentIndex(1);
        auto *first = tabs->widget(0);
        auto *second = tabs->widget(1);
        auto *standardCursor = first->findChild<QLabel *>("oiaCursor");
        auto *wideCursor = second->findChild<QLabel *>("oiaCursor");
        auto *screen = first->findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(standardCursor && wideCursor && screen);
        QCOMPARE(standardCursor->text(), QStringLiteral("01/01"));
        QCOMPARE(wideCursor->text(), QStringLiteral("001/001"));

        // Resize the background session while its cursor stays at the origin.
        screen->setScreenSize(27, 132);
        QCOMPARE(standardCursor->text(), QStringLiteral("001/001"));
        screen->moveCursor(4, 6);
        QCOMPARE(standardCursor->text(), QStringLiteral("005/007"));
        screen->moveCursor(26, 131);
        QCOMPARE(standardCursor->text(), QStringLiteral("027/132"));
        screen->moveCursor(0, 0);
        screen->setScreenSize(24, 80);
        QCOMPARE(standardCursor->text(), QStringLiteral("01/01"));

        tabs->setCurrentIndex(0);
        screen->moveCursor(23, 79);
        QCOMPARE(standardCursor->text(), QStringLiteral("24/80"));
        QCOMPARE(wideCursor->text(), QStringLiteral("001/001"));

        // Removing the page can change the active tab while the old screen
        // still exists and can emit cursorMoved.
        const QPointer closingDisplay(screen);
        bool movedDuringClose = false;
        const auto moveOnTabChange = connect(tabs, &QTabWidget::currentChanged, &window, [&] {
            if (closingDisplay) {
                movedDuringClose = true;
                closingDisplay->moveCursor(0, 0);
            }
        });
        const bool closed = QMetaObject::invokeMethod(&window, "onCloseTabRequested", Q_ARG(int, 0));
        disconnect(moveOnTabChange);
        QVERIFY(closed);
        QVERIFY(movedDuringClose);
        QCOMPARE(tabs->count(), 1);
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

    void savedDisplayTogglesSurviveReopeningTheProfile() {
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        int connections = 0;
        connect(&host, &QTcpServer::newConnection, this, [&] {
            while (QTcpSocket *socket = host.nextPendingConnection()) {
                ++connections;
                socket->write(QByteArray::fromHex("fffb00fffd00fffa1801fff0"));
            }
        });

        const QString name = QStringLiteral("view-options-") +
            QUuid::createUuid().toString(QUuid::WithoutBraces);
        session::SessionConfig config;
        config.setName(name);
        config.setHostname(QStringLiteral("127.0.0.1"));
        config.setPort(host.serverPort());
        session::SessionManager manager;
        QVERIFY(manager.saveSession(config));
        const auto removeProfile = qScopeGuard([&] { manager.deleteSession(name); });

        const QStringList firstTabToggles{
            "&Hotspots", "Show &cursor rules", "Highlight &links", "Show &field protection",
            "Show cell &grid", "&Agent Panel", "&Read-Only Screen",
        };
        QHash<QString, bool> expected;
        {
            MainWindow window;
            window.autoConnect(config);
            QTRY_COMPARE_WITH_TIMEOUT(connections, 1, 15000);
            window.autoConnect(config);
            QTRY_COMPARE_WITH_TIMEOUT(connections, 2, 15000);
            auto *tabs = window.findChild<QTabWidget *>();
            QVERIFY(tabs);
            QCOMPARE(tabs->count(), 2);

            // Simulate an edit from another dialog after both tabs opened.
            auto edited = config;
            edited.setUsername(QStringLiteral("PROFILEEDIT"));
            QVERIFY(manager.saveSession(edited));

            tabs->setCurrentIndex(0);
            for (const QString &label : firstTabToggles) {
                auto *toggle = action(window, label);
                QVERIFY(toggle && toggle->isEnabled());
                expected[label] = !toggle->isChecked();
                toggle->trigger();
                QCOMPARE(toggle->isChecked(), expected.value(label));
            }

            // The second tab's live state is independent. Saving one of
            // its toggles must also leave the first tab's saved toggles alone.
            tabs->setCurrentIndex(1);
            QVERIFY(!action(window, "Show &cursor rules")->isChecked());
            QVERIFY(!action(window, "Highlight &links")->isChecked());
            QVERIFY(!action(window, "&Read-Only Screen")->isChecked());
            auto *inputFields = action(window, "Show &input fields");
            QVERIFY(inputFields && !inputFields->isChecked());
            inputFields->trigger();
            expected[inputFields->text()] = true;
            while (tabs->count() > 0)
                QVERIFY(QMetaObject::invokeMethod(&window, "onCloseTabRequested", Q_ARG(int, 0)));
        }

        session::SessionConfig loaded;
        QVERIFY(manager.loadSession(name, loaded));
        QCOMPARE(loaded.username(), QStringLiteral("PROFILEEDIT"));
        MainWindow reopened;
        reopened.autoConnect(loaded);
        QTRY_COMPARE_WITH_TIMEOUT(connections, 3, 15000);
        for (auto it = expected.cbegin(); it != expected.cend(); ++it) {
            auto *toggle = action(reopened, it.key());
            QVERIFY2(toggle && toggle->isEnabled(), qPrintable(it.key()));
            QCOMPARE(toggle->isChecked(), it.value());
        }
    }

    void consoleLaunchUsesTheAcsSystemAndBundle() {
#ifdef Q_OS_WIN
        QSKIP("The mock Java executable in this test is a POSIX script");
#else
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(QDir(directory.path()).mkdir("bin"));
        QFile java(directory.filePath("bin/java"));
        QVERIFY(java.open(QIODevice::WriteOnly));
        QVERIFY(java.write("#!/bin/sh\n"
                           "if [ \"$3\" = /PLUGIN=checkversion ]; then\n"
                           "    if [ -f reject-version ]; then echo 'Java startup failed' >&2; exit 1; fi\n"
                           "    if [ -f slow-version ]; then echo 'running' > started.txt; exec sleep 5; fi\n"
                           "    echo 1.1.9.12\n"
                           "else\n"
                           "    printf '%s\\n' \"$@\" > console-args.txt\n"
                           "fi\n") > 0);
        QVERIFY(java.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        java.close();
        QFile jar(directory.filePath("My ACS Bundle.jar"));
        QVERIFY(jar.open(QIODevice::WriteOnly));
        jar.close();
        QFile rejectVersion(directory.filePath("reject-version"));
        QVERIFY(rejectVersion.open(QIODevice::WriteOnly));
        rejectVersion.close();

        const auto oldJavaHome = qgetenv("JAVA_HOME");
        qputenv("JAVA_HOME", directory.path().toLocal8Bit());
        QSettings settings;
        const auto oldJar = settings.value("Console/acsJar");
        const auto oldSystem = settings.value("Console/acsSystem");
        const auto restore = qScopeGuard([&] {
            if (oldJavaHome.isNull())
                qunsetenv("JAVA_HOME");
            else
                qputenv("JAVA_HOME", oldJavaHome);
            settings.remove("Console/acsJar");
            settings.remove("Console/acsSystem");
            if (oldJar.isValid())
                settings.setValue("Console/acsJar", oldJar);
            if (oldSystem.isValid())
                settings.setValue("Console/acsSystem", oldSystem);
        });

        MainWindow window;
        auto *console = action(window, "IBM i &Console…");
        QVERIFY(console && console->isEnabled());
        bool failureReported = false;
        QTimer poll;
        connect(&poll, &QTimer::timeout, &window, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            auto *status = dialog->findChild<QLabel *>("acsConsoleStatus");
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            if (status && buttons && status->text().contains("Java startup failed")) {
                failureReported = settings.value("Console/acsJar") == oldJar && rejectVersion.remove();
                poll.stop();
                if (failureReported)
                    buttons->button(QDialogButtonBox::Open)->click();
                else
                    dialog->reject();
            }
        });
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            auto *bundle = dialog->findChild<QLineEdit *>("acsConsoleJar");
            auto *system = dialog->findChild<QLineEdit *>("acsConsoleSystem");
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            if (!bundle || !system || !buttons) {
                dialog->reject();
                return;
            }
            bundle->setText(jar.fileName());
            system->setText("Test HMC Partition");
            buttons->button(QDialogButtonBox::Open)->click();
            poll.start(10);
        });
        QTimer deadline;
        deadline.setSingleShot(true);
        connect(&deadline, &QTimer::timeout, &window, [] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
                dialog->reject();
        });
        deadline.start(3000);
        console->trigger();
        QVERIFY(failureReported);

        QFile args(directory.filePath("console-args.txt"));
        QTRY_VERIFY(args.size() > 0);
        QVERIFY(args.open(QIODevice::ReadOnly));
        QCOMPARE(args.readAll(), QByteArray("-jar\n") + jar.fileName().toLocal8Bit()
            + "\n/PLUGIN=console\n/SYSTEM=Test HMC Partition\n");
        QCOMPARE(settings.value("Console/acsJar").toString(), jar.fileName());
        QCOMPARE(settings.value("Console/acsSystem").toString(), QStringLiteral("Test HMC Partition"));

        QFile slowVersion(directory.filePath("slow-version"));
        QVERIFY(slowVersion.open(QIODevice::WriteOnly));
        slowVersion.close();
        bool cancelledDuringCheck = false;
        QTimer waitToCancel;
        connect(&waitToCancel, &QTimer::timeout, &window, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (dialog && QFile::exists(directory.filePath("started.txt"))) {
                cancelledDuringCheck = true;
                waitToCancel.stop();
                dialog->reject();
            }
        });
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            auto *system = dialog ? dialog->findChild<QLineEdit *>("acsConsoleSystem") : nullptr;
            auto *buttons = dialog ? dialog->findChild<QDialogButtonBox *>() : nullptr;
            if (system && buttons) {
                system->setText("Cancelled Partition");
                buttons->button(QDialogButtonBox::Open)->click();
                waitToCancel.start(10);
            }
        });
        deadline.start(3000);
        console->trigger();
        QVERIFY(cancelledDuringCheck);
        QCOMPARE(settings.value("Console/acsSystem").toString(), QStringLiteral("Test HMC Partition"));
#endif
    }

    void terminalScreenshotOmitsLinksFromCrtBloom() {
        QWidget container;
        container.resize(640, 384);
        ui::widgets::Q5250ScreenWidget display(&container);
        display.setGeometry(container.rect());
        display.setGridMode(ui::themes::TerminalTheme::Wide);
        display.setCursorEnabled(false);
        ui::widgets::QCRTOverlayWidget crt(&container, &display);
        crt.setGeometry(container.rect());
        crt.setPhosphorBloom(0.9);
        crt.setEnabled(true);

        const QString url = QStringLiteral("https://example.test/terminal");
        for (int col = 0; col < url.size(); ++col)
            display.screenBuffer()->writeChar(0, col, core::EBCDIC::charToEBCDIC(url[col]));
        container.show();
        QVERIFY(QTest::qWaitForWindowExposed(&container));

        const auto plain = container.grab().toImage();
        display.setLinksEnabled(true);
        crt.invalidateBloom();
        QVERIFY(container.grab().toImage() != plain);
        QCOMPARE(display.grabSessionImage(container).toImage(), plain);
        display.setLinksEnabled(false);
        QCOMPARE(container.grab().toImage(), plain);
    }

    void spoolBrowserValidatesTheDataSourceBeforeConnecting() {
        MainWindow window;
        auto *browse = action(window, "Browse IBM i S&pooled Files…");
        QVERIFY(browse && browse->isEnabled());
        bool rejected = false;
        QTimer poll;
        connect(&poll, &QTimer::timeout, &window, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            const auto *label = dialog->findChild<QLabel *>("spoolStatus");
            if (label && label->text().contains("configured IBM i ODBC data source")) {
                rejected = true;
                dialog->reject();
            }
        });
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            auto *source = dialog->findChild<QLineEdit *>("spoolDataSource");
            auto *queue = dialog->findChild<QLineEdit *>("spoolQueue");
            auto *list = dialog->findChild<QPushButton *>("listSpooledFiles");
            if (!source || !queue || !list || list->isEnabled()) {
                dialog->reject();
                return;
            }
            source->setText("sample;SYSTEM=unwanted");
            queue->setText("QPRINT");
            list->click();
            poll.start(10);
        });
        QTimer deadline;
        deadline.setSingleShot(true);
        connect(&deadline, &QTimer::timeout, &window, [] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
                dialog->reject();
        });
        deadline.start(2000);
        browse->trigger();
        QVERIFY(rejected);
    }

    void sessionMenuGroupsConnectionActionsAndKeepsBothShortcuts() {
        MainWindow window;
        QMenu *sessionMenu = nullptr;
        QMenu *fileMenu = nullptr;
        for (auto *menu : window.findChildren<QMenu *>()) {
            if (menu->title() == "&Session") sessionMenu = menu;
            if (menu->title() == "&File") fileMenu = menu;
        }
        QVERIFY(sessionMenu && fileMenu);
        auto *connectAction = action(window, "&Connect...");
        QVERIFY(connectAction);
        QVERIFY(sessionMenu->actions().contains(connectAction));
        QVERIFY(!fileMenu->actions().contains(connectAction));
        QVERIFY(!sessionMenu->actions().contains(action(window, "&New")));
        for (auto binding : QKeySequence::keyBindings(QKeySequence::New))
            QVERIFY(connectAction->shortcuts().contains(binding));
        for (auto binding : QKeySequence::keyBindings(QKeySequence::AddTab))
            QVERIFY(connectAction->shortcuts().contains(binding));
        for (const QString &label : {QStringLiteral("&Disconnect"), QStringLiteral("&Reconnect"),
                                     QStringLiteral("&Duplicate Session"), QStringLiteral("&Read-Only Screen"),
                                     QStringLiteral("Edit Saved &Sessions...")}) {
            auto *item = action(window, label);
            QVERIFY2(item && sessionMenu->actions().contains(item), qPrintable(label));
        }

        bool editing = false;
        QTimer::singleShot(0, &window, [&editing] {
            auto *dialog = qobject_cast<ConnectDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            editing = dialog->windowTitle() == "Edit Saved Sessions";
            for (auto *button : dialog->findChildren<QPushButton *>()) {
                if (button->text() == "Connect")
                    editing &= button->isHidden();
            }
            dialog->reject();
        });
        QTimer::singleShot(2000, &window, [] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
                dialog->reject();
        });
        action(window, "Edit Saved &Sessions...")->trigger();
        QVERIFY(editing);
        QCOMPARE(window.findChild<QTabWidget *>()->count(), 0);
    }

    void historyActionsFollowTheActiveTabAndAvailablePositions() {
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        int connections = 0;
        connect(&host, &QTcpServer::newConnection, this, [&] {
            while (QTcpSocket *socket = host.nextPendingConnection()) {
                ++connections;
                socket->write(QByteArray::fromHex("fffb00fffd00fffa1801fff0"));
            }
        });

        MainWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *back = action(window, "History &Back");
        auto *forward = action(window, "History &Forward");
        auto *exit = action(window, "&Exit History");
        QVERIFY(back && forward && exit);
        QVERIFY(!back->isEnabled() && !forward->isEnabled() && !exit->isEnabled());

        auto &mapping = core::KeyboardMapping::instance();
        for (auto *action : {back, forward, exit}) {
            QCOMPARE(action->shortcut().count(), 1);
            const auto shortcut = action->shortcut()[0];
            QCOMPARE(mapping.lookup(shortcut.key(), shortcut.keyboardModifiers()),
                     core::MappedAction::None);
        }

        session::SessionConfig config;
        config.setHostname(QStringLiteral("127.0.0.1"));
        config.setPort(host.serverPort());
        window.autoConnect(config);
        QTRY_COMPARE_WITH_TIMEOUT(connections, 1, 15000);
        window.autoConnect(config);
        QTRY_COMPARE_WITH_TIMEOUT(connections, 2, 15000);

        auto *tabs = window.findChild<QTabWidget *>();
        QVERIFY(tabs);
        QCOMPARE(tabs->count(), 2);
        auto *terminal = tabs->widget(0)->findChild<ui::widgets::Q5250ScreenWidget *>();
        QVERIFY(terminal);
        tabs->setCurrentIndex(0);
        auto render = [terminal](uint8_t value) {
            terminal->beginHostScreenUpdate();
            terminal->screenBuffer()->writeChar(0, 0, value);
            terminal->endHostScreenUpdate();
        };
        render(0xC1);
        QVERIFY(!back->isEnabled()); // The only snapshot represents the live screen.
        render(0xC2);
        QVERIFY(back->isEnabled());
        QVERIFY(!forward->isEnabled() && !exit->isEnabled());

        tabs->setCurrentIndex(1);
        QVERIFY(!back->isEnabled() && !forward->isEnabled() && !exit->isEnabled());
        tabs->setCurrentIndex(0);
        window.activateWindow();
        terminal->setFocus();
        QTRY_VERIFY(terminal->hasFocus());
        const auto backShortcut = back->shortcut()[0];
        QTest::keyClick(terminal, backShortcut.key(), backShortcut.keyboardModifiers());
        QTRY_VERIFY(terminal->isViewingHistory());
        QVERIFY(!back->isEnabled()); // Oldest snapshot.
        QVERIFY(forward->isEnabled() && exit->isEnabled());
        forward->trigger();
        QVERIFY(!terminal->isViewingHistory());
        QVERIFY(back->isEnabled() && !forward->isEnabled() && !exit->isEnabled());

        back->trigger();
        exit->trigger();
        QVERIFY(!terminal->isViewingHistory());
        QVERIFY(back->isEnabled() && !forward->isEnabled() && !exit->isEnabled());
        while (tabs->count() > 0)
            QVERIFY(QMetaObject::invokeMethod(&window, "onCloseTabRequested", Q_ARG(int, 0)));
        QVERIFY(!back->isEnabled() && !forward->isEnabled() && !exit->isEnabled());
    }

    void keypadBarRoutesActionsAndRestoresConfiguration() {
        using Keyboard = ui::widgets::KeyboardState;
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        {
            MainWindow window;
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            auto *bar = window.findChild<QToolBar *>("keypadBar");
            auto *toggle = window.findChild<QAction *>("showKeypadBar");
            auto *showPF24 = window.findChild<QAction *>("showKeypadPF24");
            QVERIFY(bar && toggle && showPF24);
            QVERIFY(bar->isMovable() && bar->isFloatable());
            QVERIFY(bar->isHidden() && !toggle->isChecked());
            QCOMPARE(bar->actions().size(), 34);
            toggle->trigger();
            QTRY_VERIFY(!bar->isHidden() && toggle->isChecked());
            QCOMPARE(window.toolBarArea(bar), Qt::BottomToolBarArea);

            auto *enter = bar->findChild<QAction *>("keypadEnter");
            auto *print = bar->findChild<QAction *>("keypadPrint");
            auto *pf24 = bar->findChild<QAction *>("keypadPF24");
            auto *attn = bar->findChild<QAction *>("keypadAttn");
            auto *sysReq = bar->findChild<QAction *>("keypadSysReq");
            auto *reset = bar->findChild<QAction *>("keypadReset");
            auto *help = bar->findChild<QAction *>("keypadHelp");
            QVERIFY(enter && print && pf24 && attn && sysReq && reset && help);
            QVERIFY(!enter->isEnabled());

            session::SessionConfig config;
            config.setHostname(QStringLiteral("127.0.0.1"));
            config.setPort(host.serverPort());
            window.autoConnect(config);
            QTRY_VERIFY(host.hasPendingConnections());
            auto *peer = host.nextPendingConnection();
            QVERIFY(!enter->isEnabled());
            peer->write(QByteArray::fromHex("fffb00fffd00fffa1801fff0"));
            QTRY_VERIFY(enter->isEnabled());
            auto *screen = window.findChild<ui::widgets::Q5250ScreenWidget *>();
            QVERIFY(screen);
            QSignalSpy sent(screen, &ui::widgets::Q5250ScreenWidget::inputReady);
            QVERIFY(print->isEnabled());
            print->trigger();
            QCOMPARE(sent.size(), 1);
            QCOMPARE(sent.takeFirst().at(0).toByteArray(), QByteArray::fromHex("0101f6"));
            screen->setKeyboardState(Keyboard::Unlocked);
            QVERIFY(pf24->isEnabled());
            pf24->trigger();
            QCOMPARE(sent.size(), 1);
            QCOMPARE(sent.takeFirst().at(0).toByteArray(), QByteArray::fromHex("0101bc"));
            QVERIFY(!enter->isEnabled() && !pf24->isEnabled());
            QVERIFY(attn->isEnabled() && sysReq->isEnabled() && !reset->isEnabled());

            screen->setKeyboardState(Keyboard::ErrorLocked);
            QVERIFY(help->isEnabled() && reset->isEnabled() && !sysReq->isEnabled());
            reset->trigger();
            QCOMPARE(screen->keyboardState(), Keyboard::Unlocked);
            QVERIFY(enter->isEnabled());
            screen->setReadOnly(true);
            QVERIFY(!enter->isEnabled() && !attn->isEnabled());
            screen->setReadOnly(false);
            QVERIFY(enter->isEnabled());

            const auto updateHostScreen = [screen](uint8_t character) {
                screen->beginHostScreenUpdate();
                screen->screenBuffer()->writeChar(0, 0, character);
                screen->endHostScreenUpdate();
            };
            updateHostScreen(0xc1);
            updateHostScreen(0xc2);
            screen->historyBack();
            QVERIFY(screen->isViewingHistory() && !enter->isEnabled());
            screen->exitHistoryView();
            QVERIFY(enter->isEnabled());

            auto *enterButton = bar->widgetForAction(enter);
            QVERIFY(enterButton && enterButton->isVisible());
            QTest::mouseClick(enterButton, Qt::LeftButton);
            QCOMPARE(sent.size(), 1);
            QCOMPARE(sent.takeFirst().at(0).toByteArray(), QByteArray::fromHex("0101f1"));

            QVERIFY(showPF24->isChecked() && pf24->isVisible());
            showPF24->trigger();
            QVERIFY(!pf24->isVisible() && !showPF24->isChecked());
            window.addToolBar(Qt::LeftToolBarArea, bar);
            QCOMPARE(window.toolBarArea(bar), Qt::LeftToolBarArea);
            auto *disconnect = action(window, "&Disconnect");
            QVERIFY(disconnect && disconnect->isEnabled());
            int localPrints = 0;
            screen->setLocalPrintHandler([&localPrints](bool activate) {
                if (activate)
                    ++localPrints;
                return true;
            });
            QVERIFY(QMetaObject::invokeMethod(&window, "onDisconnect"));
            QTRY_VERIFY(!disconnect->isEnabled());
            QVERIFY(!enter->isEnabled());
            QVERIFY(print->isEnabled());
            print->trigger();
            QCOMPARE(localPrints, 1);
            QVERIFY(QMetaObject::invokeMethod(&window, "onVirtualKeyboardAction",
                                              Q_ARG(core::MappedAction, core::MappedAction::Print)));
            QCOMPARE(localPrints, 2);
            QVERIFY(sent.isEmpty());
            QVERIFY(window.close());
        }

        MainWindow restored;
        restored.show();
        QVERIFY(QTest::qWaitForWindowExposed(&restored));
        auto *bar = restored.findChild<QToolBar *>("keypadBar");
        const auto *showPF24 = restored.findChild<QAction *>("showKeypadPF24");
        QVERIFY(bar && showPF24);
        QCOMPARE(restored.toolBarArea(bar), Qt::LeftToolBarArea);
        QVERIFY(!bar->isHidden() && !showPF24->isChecked());
        const auto *pf24 = bar->findChild<QAction *>("keypadPF24");
        QVERIFY(pf24 && !pf24->isVisible());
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

    void quitActionStopsApplicationFromEmptyWindow() {
        MainWindow window;
        window.show();
        QAction *quit = nullptr;
        for (auto *candidate : window.findChildren<QAction *>()) {
            if (candidate->menuRole() == QAction::QuitRole) {
                quit = candidate;
                break;
            }
        }
        QVERIFY(quit);
        const bool quitOnLastWindow = QApplication::quitOnLastWindowClosed();
        const auto restorePolicy = qScopeGuard([&] {
            QApplication::setQuitOnLastWindowClosed(quitOnLastWindow);
        });
        QApplication::setQuitOnLastWindowClosed(false);
        QTimer timeout;
        timeout.setSingleShot(true);
        connect(&timeout, &QTimer::timeout, &window, [] { QCoreApplication::exit(24); });
        timeout.start(3000);
        QTimer::singleShot(0, quit, &QAction::trigger);
        QCOMPARE(QApplication::exec(), 0);
        QVERIFY(!window.isVisible());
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
