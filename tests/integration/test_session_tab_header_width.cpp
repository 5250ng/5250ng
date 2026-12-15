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

#include "ui/main_window.h"
#include <QApplication>
#include <QStandardPaths>
#include <QTabBar>
#include <QTabWidget>
#include <QTcpServer>
#include <QToolButton>
#include <QtTest/QtTest>

using session::SessionConfig;

// The session tab header spans the whole window and its tabs share that
// width; scroll buttons only show once the tabs no longer fit (#648).
class TestSessionTabHeaderWidth : public QObject {
    Q_OBJECT

  private:
    static int visibleScrollButtons(QTabBar *bar) {
        int visible = 0;
        for (auto *button : bar->findChildren<QToolButton *>())
            if (button->isVisible())
                ++visible;
        return visible;
    }

    static int tabsWidth(QTabBar *bar) {
        int width = 0;
        for (int i = 0; i < bar->count(); ++i)
            width += bar->tabRect(i).width();
        return width;
    }

    static void openSessions(MainWindow &window, QTabWidget *tabs, quint16 port, int count) {
        const QStringList names{"9009-41G V7R5TR6", "9401-150 V4R5", "9406-810 V5R4"};
        for (int i = 0; i < count; ++i) {
            SessionConfig config;
            config.setName(names[i % names.size()]);
            config.setHostname("127.0.0.1");
            config.setPort(port);
            const int before = tabs->count();
            window.autoConnect(config);
            QTRY_COMPARE(tabs->count(), before + 1);
        }
    }

  private slots:
    void initTestCase() { QStandardPaths::setTestModeEnabled(true); }

    void tabsFillTheHeader_data() {
        QTest::addColumn<int>("sessions");
        QTest::addColumn<int>("windowWidth");
        QTest::newRow("1 session, 900 px") << 1 << 900;
        QTest::newRow("3 sessions, 900 px") << 3 << 900;
        QTest::newRow("3 sessions, 1600 px") << 3 << 1600;
    }

    void tabsFillTheHeader() {
        QFETCH(int, sessions);
        QFETCH(int, windowWidth);
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        MainWindow window;
        window.resize(windowWidth, 645);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *tabs = window.findChild<QTabWidget *>();
        QVERIFY(tabs);
        openSessions(window, tabs, host.serverPort(), sessions);

        QTabBar *bar = tabs->tabBar();
        QTRY_COMPARE(bar->width(), tabs->width());
        QCOMPARE(tabsWidth(bar), bar->width());
        QCOMPARE(visibleScrollButtons(bar), 0);

        // The tabs follow the window when it is resized
        window.resize(windowWidth + 300, 645);
        QTRY_COMPARE(bar->width(), tabs->width());
        QTRY_COMPARE(tabsWidth(bar), bar->width());
        QCOMPARE(visibleScrollButtons(bar), 0);
    }

    void scrollButtonsOnlyWhenTabsOverflow() {
        QTcpServer host;
        QVERIFY(host.listen(QHostAddress::LocalHost, 0));
        MainWindow window;
        window.resize(700, 645);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *tabs = window.findChild<QTabWidget *>();
        QVERIFY(tabs);
        openSessions(window, tabs, host.serverPort(), 12);

        QTabBar *bar = tabs->tabBar();
        QTRY_VERIFY(visibleScrollButtons(bar) > 0);
        QVERIFY(tabsWidth(bar) > bar->width());
    }
};

QTEST_MAIN(TestSessionTabHeaderWidth)
#include "test_session_tab_header_width.moc"
