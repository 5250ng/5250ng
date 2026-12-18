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

#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include <QtTest/QtTest>

using ui::themes::TerminalTheme;
using ui::widgets::Q5250ScreenWidget;
using ui::widgets::TerminalCaptureFooter;
using ui::widgets::TerminalCaptureStyle;

class TestThemedCapture : public QObject {
    Q_OBJECT

  private slots:
    void explicitThemeLeavesLiveScreenAlone() {
        Q5250ScreenWidget screen;
        screen.resize(320, 240);
        screen.setBackgroundColor(QColor("#325418"));
        screen.setForegroundColor(QColor("#e79a89"));
        screen.setCursorBlinkRate(0);
        screen.screenBuffer()->setCursorVisible(true);
        const QSize captureSize(640, 360);
        const auto live = screen.compositeScreenImage(captureSize);
        const auto font = screen.font();
        const auto width = screen.cellWidthF();
        const auto height = screen.cellHeightF();
        QSignalSpy metricsChanged(&screen, &Q5250ScreenWidget::cellSizeChanged);
        QSignalSpy screenChanged(&screen, &Q5250ScreenWidget::screenContentsChanged);

        TerminalTheme theme;
        theme.backgroundColor = QColor("#245cb2");
        theme.gridMode = TerminalTheme::Wide;
        theme.cursorColor = QColor("#fb1212");
        theme.cursorShape = TerminalTheme::Block;
        theme.cursorBlinkRateMs = 0;
        const auto image = screen.compositeScreenImage(captureSize, TerminalCaptureStyle(theme));
        QCOMPARE(image.size(), captureSize);
        QCOMPARE(image.pixelColor(0, 0), theme.cursorColor);
        QCOMPARE(image.pixelColor(320, 200), theme.backgroundColor);
        QCOMPARE(live.pixelColor(320, 200), QColor("#325418"));
        QCOMPARE(screen.compositeScreenImage(captureSize), live);
        QCOMPARE(screen.size(), QSize(320, 240));
        QCOMPARE(screen.font(), font);
        QCOMPARE(screen.cellWidthF(), width);
        QCOMPARE(screen.cellHeightF(), height);
        QCOMPARE(screen.gridMode(), TerminalTheme::Packed);
        QVERIFY(metricsChanged.isEmpty());
        QVERIFY(screenChanged.isEmpty());
    }

    void videoFooterUsesTheChosenTheme() {
        Q5250ScreenWidget screen;
        TerminalTheme theme;
        theme.backgroundColor = QColor("#252525");
        theme.footerKbdStateColor = QColor("#ff0000");
        theme.footerSystemNameColor = QColor("#00ff00");
        theme.footerCoordinatesColor = QColor("#0000ff");
        const TerminalCaptureFooter footer{QStringLiteral("SYS"), {}, {},
                                           QStringLiteral("LOCK"), QStringLiteral("01/01")};

        const QSize size(640, 360);
        const auto image = screen.compositeScreenImage(size, TerminalCaptureStyle(theme), &footer);
        QCOMPARE(image.size(), size);
        bool hasRed = false;
        bool hasGreen = false;
        bool hasBlue = false;
        for (int y = size.height() - 24; y < size.height(); ++y) {
            for (int x = 0; x < size.width(); ++x) {
                const auto color = image.pixelColor(x, y);
                hasRed |= color.red() > 150 && color.green() < 60 && color.blue() < 60;
                hasGreen |= color.green() > 150 && color.red() < 60 && color.blue() < 60;
                hasBlue |= color.blue() > 150 && color.red() < 60 && color.green() < 60;
            }
        }
        QVERIFY(hasRed && hasGreen && hasBlue);
    }
};

QTEST_MAIN(TestThemedCapture)
#include "test_themed_capture.moc"
