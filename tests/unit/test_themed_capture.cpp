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
#include <QBuffer>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QPainter>
#include <QTemporaryDir>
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

    void videoFooterKeepsFullCursorPosition() {
        Q5250ScreenWidget screen;
        screen.setCursorEnabled(false);
        TerminalTheme theme;
        theme.footerCoordinatesColor = Qt::white;
        screen.applyTerminalTheme(theme);

        QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        font.setHintingPreference(QFont::PreferNoHinting);
        screen.setFont(font);

        TerminalCaptureFooter footer;
        footer.coordinates = QStringLiteral("21/007");

        // Font metrics vary by platform. Exercise a size where rounding the
        // text advance makes Qt elide this string if one is available.
        const QImage measurementDevice(1, 1, QImage::Format_ARGB32);
        int pixelSize = 25;
        for (int candidate = 10; candidate <= 64; ++candidate) {
            font.setPixelSize(candidate);
            const QFontMetrics metrics(font, &measurementDevice);
            if (metrics.elidedText(footer.coordinates, Qt::ElideRight,
                                   metrics.horizontalAdvance(footer.coordinates)) != footer.coordinates) {
                pixelSize = candidate;
                break;
            }
        }
        font.setPixelSize(pixelSize);
        const QSize size(1440, pixelSize * 36);
        const auto style = screen.currentCaptureStyle();
        const auto actual = screen.compositeScreenImage(size, style, &footer);
        QCOMPARE(actual.size(), size);

        const TerminalCaptureFooter blankFooter;
        auto expected = screen.compositeScreenImage(size, style, &blankFooter);
        const int footerHeight = QFontMetrics(font, &expected).height() + 6;
        const QRect footerRect(0, size.height() - footerHeight, size.width(), footerHeight);
        QPainter painter(&expected);
        painter.setFont(font);
        painter.setPen(theme.adjustColor(theme.footerCoordinatesColor));
        painter.drawText(footerRect.adjusted(5, 0, -5, 0), Qt::AlignVCenter | Qt::AlignRight,
                         footer.coordinates);
        painter.end();
        QCOMPARE(actual.copy(footerRect), expected.copy(footerRect));
    }

    void backgroundImageUsesCaptureSizeAndLayerOpacity() {
        Q5250ScreenWidget screen;
        screen.resize(320, 240);
        screen.setCursorEnabled(false);
        TerminalTheme theme;
        theme.backgroundMode = TerminalTheme::Image;
        theme.backgroundColor = QColor("#0000ff");
        theme.backgroundImageLayout = TerminalTheme::Fit;
        theme.backgroundImageOpacity = 0.5;
        theme.screenBackgroundOpacity = 0.25;
        theme.gridMode = TerminalTheme::Wide;
        const QSize captureSize(600, 300);

        // A square file fits into the requested image, with both sides
        // letterboxed. Its color must remain visible through the terminal cells.
        QImage square(12, 12, QImage::Format_RGB32);
        square.fill(Qt::red);
        QBuffer buffer(&theme.backgroundImageData);
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(square.save(&buffer, "PNG"));
        buffer.close();
        screen.applyTerminalTheme(theme);

        const auto image = screen.compositeScreenImage(captureSize);
        QCOMPARE(image.size(), captureSize);
        QCOMPARE(image.pixelColor(20, 150), theme.backgroundColor);
        const auto center = image.pixelColor(300, 150);
        QVERIFY(qAbs(center.red() - 96) <= 2);
        QCOMPARE(center.green(), 0);
        QVERIFY(qAbs(center.blue() - 159) <= 2);

        theme.backgroundImageLayout = TerminalTheme::Tile;
        theme.backgroundImageOpacity = 1.0;
        theme.screenBackgroundOpacity = 0.0;
        QCOMPARE(screen.compositeScreenImage(captureSize, TerminalCaptureStyle(theme)).pixelColor(20, 150),
                 QColor(Qt::red));
        theme.backgroundImageLayout = TerminalTheme::Stretch;
        QCOMPARE(screen.compositeScreenImage(captureSize, TerminalCaptureStyle(theme)).pixelColor(20, 150),
                 QColor(Qt::red));
        theme.backgroundImageLayout = TerminalTheme::Center;
        const auto centered = screen.compositeScreenImage(captureSize, TerminalCaptureStyle(theme));
        QCOMPARE(centered.pixelColor(20, 150), theme.backgroundColor);
        QCOMPARE(centered.pixelColor(300, 150), QColor(Qt::red));
    }

    void captureStyleSnapshotsTheImageFile() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        TerminalTheme theme;
        theme.backgroundMode = TerminalTheme::Image;
        theme.backgroundImagePath = directory.filePath(QStringLiteral("backdrop.png"));
        theme.screenBackgroundOpacity = 0.0;
        QImage source(12, 12, QImage::Format_RGB32);
        source.fill(Qt::red);
        QVERIFY(source.save(theme.backgroundImagePath));
        const TerminalCaptureStyle style(theme);
        source.fill(Qt::blue);
        QVERIFY(source.save(theme.backgroundImagePath));

        Q5250ScreenWidget screen;
        screen.setCursorEnabled(false);
        const QSize captureSize(320, 240);
        QCOMPARE(screen.compositeScreenImage(captureSize, style).pixelColor(100, 100), QColor(Qt::red));
        QCOMPARE(screen.compositeScreenImage(captureSize, TerminalCaptureStyle(theme)).pixelColor(100, 100),
                 QColor(Qt::blue));
    }

    void appliesEachCrtEffectAtOutputResolution() {
        Q5250ScreenWidget screen;
        screen.setCursorEnabled(false);
        // Bloom diffuses a lit area. A uniform raster has no edges to blur.
        ui::widgets::CellAttributes lit;
        lit.reverse = true;
        lit.color = 12;
        for (int row = 1; row < 5; ++row)
            for (int column = 20; column < 32; ++column)
                screen.screenBuffer()->writeChar(row, column, 0x40, lit);

        TerminalTheme theme;
        theme.backgroundColor = QColor("#808080");
        theme.crtEffectEnabled = true;
        theme.crtScanlineIntensity = 0.0;
        theme.crtGlowRadius = 0.0;
        theme.crtCurvature = 0.0;
        const QSize size(640, 360);
        const auto clear = screen.compositeScreenImage(size, TerminalCaptureStyle(theme));
        QCOMPARE(clear.pixelColor(100, 100), theme.backgroundColor);

        theme.crtScanlineIntensity = 1.0;
        const auto lines = screen.compositeScreenImage(size, TerminalCaptureStyle(theme));
        QVERIFY(lines.pixelColor(100, 100).red() < 60);
        QCOMPARE(lines.pixelColor(100, 101), theme.backgroundColor);
        theme.crtScanlineIntensity = 0.0;

        theme.crtGlowRadius = 1.0;
        const auto glow = screen.compositeScreenImage(size, TerminalCaptureStyle(theme));
        const auto center = glow.pixelColor(glow.rect().center());
        QCOMPARE(center.red(), 128);
        QCOMPARE(center.blue(), 128);
        QVERIFY(center.green() >= 167);
        theme.crtGlowRadius = 0.0;
        theme.crtCurvature = 1.0;
        QVERIFY(screen.compositeScreenImage(size, TerminalCaptureStyle(theme)) != clear);
        theme.crtCurvature = 0.0;
        theme.crtPhosphorBloom = 1.0;
        QVERIFY(screen.compositeScreenImage(size, TerminalCaptureStyle(theme)) != clear);

        theme.crtEffectEnabled = false;
        QCOMPARE(screen.compositeScreenImage(size, TerminalCaptureStyle(theme)), clear);
    }

};

QTEST_MAIN(TestThemedCapture)
#include "test_themed_capture.moc"
