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
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include <QFontDatabase>
#include <QFontInfo>
#include <QPainter>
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
    void glyphsFitAfterFontFallbackAndResize_data();
    void glyphsFitAfterFontFallbackAndResize();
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

void TestInfoWindowSelectionColor::glyphsFitAfterFontFallbackAndResize_data() {
    QTest::addColumn<bool>("wide");
    QTest::addColumn<bool>("missingFamily");
    QTest::newRow("packed-fallback") << false << true;
    QTest::newRow("wide-fallback") << true << true;
    QTest::newRow("packed-installed") << false << false;
    QTest::newRow("wide-installed") << true << false;
}

void TestInfoWindowSelectionColor::glyphsFitAfterFontFallbackAndResize() {
    QFETCH(bool, wide);
    QFETCH(bool, missingFamily);
    const int fontId = QFontDatabase::addApplicationFont(":/fonts/data/fonts/IBMPlexMono-Regular.ttf");
    QVERIFY(fontId >= 0);

    auto theme = TerminalThemeManager::instance().resolvedTheme(QStringLiteral("ibm_infowindow_ii"));
    theme.fontFamily = missingFamily ? QStringLiteral("Unavailable Terminal Font for Test")
                                   : QFontDatabase::systemFont(QFontDatabase::GeneralFont).family();
    theme.gridMode = wide ? TerminalTheme::Wide : TerminalTheme::Packed;
    theme.colorGreen = Qt::white;
    ui::widgets::Q5250ScreenWidget screen;
    screen.applyTerminalTheme(theme);
    screen.setCursorEnabled(false);
    screen.show();
    auto *buffer = screen.screenBuffer();
    buffer->setCursorPosition(2, 2);

    for (const QSize size : {QSize(680, 800), QSize(1022, 567), QSize(2044, 1134)}) {
        screen.resize(size);
        const QFont font = screen.font();
        if (missingFamily)
            QCOMPARE(QFontInfo(font).family(), QStringLiteral("IBM Plex Mono"));

        const QRect cell = screen.cursorCellRect();
        const QRect area = cell.adjusted(-20, -20, 20, 20).intersected(screen.rect());
        const auto countInk = [&area](const QImage &image) {
            int pixels = 0;
            for (int y = area.top(); y <= area.bottom(); ++y)
                for (int x = area.left(); x <= area.right(); ++x)
                    if (image.pixel(x, y) != qRgb(0, 0, 0))
                        ++pixels;
            return pixels;
        };
        for (const QChar ch : QStringLiteral("MWCmi")) {
            buffer->writeChar(2, 2, screen.codePage().fromUnicode(ch));
            const auto renderGlyph = [&](int flags) {
                QImage image(size, QImage::Format_ARGB32);
                image.fill(Qt::black);
                QPainter painter(&image);
                painter.setFont(font);
                painter.setPen(Qt::white);
                painter.drawText(cell, Qt::AlignCenter | flags, QString(ch));
                painter.end();
                return image;
            };
            const int expectedInk = countInk(renderGlyph(Qt::TextDontClip));
            QVERIFY(expectedInk > 0);
            QCOMPARE(countInk(renderGlyph(0)), expectedInk);
            QVERIFY(countInk(screen.compositeScreenImage()) > 0);
        }
    }
}

QTEST_MAIN(TestInfoWindowSelectionColor)
#include "test_infowindow_selection_color.moc"
