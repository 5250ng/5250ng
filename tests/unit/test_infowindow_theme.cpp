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

#include "session/config.h"
#include "ui/themes/terminal_theme_manager.h"
#include <QJsonObject>
#include <QSet>
#include <QStandardPaths>
#include <QtTest/QtTest>

using session::SessionConfig;
using ui::themes::TerminalTheme;
using ui::themes::TerminalThemeManager;

// Regression tests for issue #489: ibm_infowindow_ii.json was a copy of
// classic_green.json under the id "classic_green", so the two files
// registered one theme and no IBM InfoWindow II theme existed.
class TestInfoWindowTheme : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase();

    void testInfoWindowThemeIsRegistered();
    void testClassicGreenIsGone();
    void testBuiltinThemesHaveDistinctNames();
    void testDefaultThemeIsInfoWindow();
    void testSavedSessionThemeIdIsMigrated();
    void testUserThemeParentIdIsMigrated();
};

void TestInfoWindowTheme::initTestCase() {
    QStandardPaths::setTestModeEnabled(true);
    TerminalThemeManager::instance().loadBuiltinThemes();
}

void TestInfoWindowTheme::testInfoWindowThemeIsRegistered() {
    const TerminalTheme t =
        TerminalThemeManager::instance().theme(QStringLiteral("ibm_infowindow_ii"));
    QCOMPARE(t.id, QStringLiteral("ibm_infowindow_ii"));
    QVERIFY(t.builtin);
    QCOMPARE(t.displayName, QStringLiteral("IBM InfoWindow II"));
    QCOMPARE(t.description, QStringLiteral("IBM InfoWindow II 3488"));
}

void TestInfoWindowTheme::testClassicGreenIsGone() {
    QVERIFY(!TerminalThemeManager::instance().hasTheme(QStringLiteral("classic_green")));
    QVERIFY(!QFile::exists(QStringLiteral(":/themes/data/terminal/classic_green.json")));
}

void TestInfoWindowTheme::testBuiltinThemesHaveDistinctNames() {
    auto &mgr = TerminalThemeManager::instance();
    QSet<QString> names;
    for (const QString &id : mgr.availableThemes()) {
        const QString name = mgr.theme(id).displayName;
        QVERIFY2(!names.contains(name), qPrintable(QStringLiteral("duplicate name: ") + name));
        names.insert(name);
    }
    QCOMPARE(mgr.availableThemes().size(), 12);
}

void TestInfoWindowTheme::testDefaultThemeIsInfoWindow() {
    QCOMPARE(TerminalThemeManager::defaultThemeId(), QStringLiteral("ibm_infowindow_ii"));
    QVERIFY(TerminalThemeManager::instance().hasTheme(TerminalThemeManager::defaultThemeId()));
    SessionConfig config;
    QCOMPARE(config.terminalThemeId(), QStringLiteral("ibm_infowindow_ii"));
}

void TestInfoWindowTheme::testSavedSessionThemeIdIsMigrated() {
    SessionConfig saved;
    saved.setHostname(QStringLiteral("as400.example"));
    QJsonObject json = saved.toJson();
    json[QStringLiteral("terminalTheme")] = QStringLiteral("classic_green");

    SessionConfig loaded;
    QVERIFY(loaded.fromJson(json));
    QCOMPARE(loaded.terminalThemeId(), QStringLiteral("ibm_infowindow_ii"));

    // Other theme ids load unchanged
    json[QStringLiteral("terminalTheme")] = QStringLiteral("ibm_3179");
    QVERIFY(loaded.fromJson(json));
    QCOMPARE(loaded.terminalThemeId(), QStringLiteral("ibm_3179"));
}

void TestInfoWindowTheme::testUserThemeParentIdIsMigrated() {
    QJsonObject json;
    json[QStringLiteral("id")] = QStringLiteral("my_green");
    json[QStringLiteral("displayName")] = QStringLiteral("My Green");
    json[QStringLiteral("parentThemeId")] = QStringLiteral("classic_green");
    const TerminalTheme user = TerminalTheme::fromJson(json);
    QCOMPARE(user.parentThemeId, QStringLiteral("ibm_infowindow_ii"));

    // The parent is a registered theme, as the theme editor's
    // "Inherits from" label requires
    auto &mgr = TerminalThemeManager::instance();
    QVERIFY(mgr.hasTheme(user.parentThemeId));
    QCOMPARE(mgr.theme(user.parentThemeId).displayName, QStringLiteral("IBM InfoWindow II"));
}

QTEST_MAIN(TestInfoWindowTheme)
#include "test_infowindow_theme.moc"
