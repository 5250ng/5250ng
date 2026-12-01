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

#include "ui/themes/terminal_theme_manager.h"
#include <QStandardPaths>
#include <QtTest/QtTest>

using ui::themes::TerminalTheme;
using ui::themes::TerminalThemeManager;

// Regression test for issue #488: the IBM InfoWindow II theme (the default)
// filled a selection with opaque red #ff0040 inside a yellow border, hiding
// the selected text's colors.
class TestInfoWindowSelectionColor : public QObject {
    Q_OBJECT

  private slots:
    void initTestCase();

    void testSelectionFillIsTranslucentBorderYellow();
};

void TestInfoWindowSelectionColor::initTestCase() {
    QStandardPaths::setTestModeEnabled(true);
    TerminalThemeManager::instance().loadBuiltinThemes();
}

void TestInfoWindowSelectionColor::testSelectionFillIsTranslucentBorderYellow() {
    const TerminalTheme t =
        TerminalThemeManager::instance().resolvedTheme(QStringLiteral("ibm_infowindow_ii"));
    QCOMPARE(t.id, QStringLiteral("ibm_infowindow_ii"));

    // #40ffff00: the border's yellow at 25% opacity
    QCOMPARE(t.selectionBackground, QColor(255, 255, 0, 64));
    QCOMPARE(t.selectionBackground.rgb(), t.selectionBorder.rgb());
    QCOMPARE(t.selectionBorder.alpha(), 255);
}

QTEST_MAIN(TestInfoWindowSelectionColor)
#include "test_infowindow_selection_color.moc"
