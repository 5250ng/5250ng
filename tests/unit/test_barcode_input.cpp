// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/barcode_input.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include <QPainter>
#include <QtTest/QtTest>

using ui::widgets::Q5250ScreenWidget;
using Completion = Q5250ScreenWidget::ScanCompletion;

class TestBarcodeInput : public QObject {
    Q_OBJECT

  private slots:
    void cameraDecoderKeepsLeadingZeros();
    void serialScannerReassemblesRecords();
    void scanStaysInFieldOrCompletesOnce();
    void fullScanRightAdjustsWithZeroFill();
    void autoEnterReportsUnmetMandatoryField();
    void invalidScanDoesNotPartiallyEditOrSubmit();
};

void TestBarcodeInput::cameraDecoderKeepsLeadingZeros() {
    // QR payload 00042, with a four-module quiet zone added below.
    const char *modules[] = {
        "#######.###...#######",
        "#.....#.#####.#.....#",
        "#.###.#.###...#.###.#",
        "#.###.#...##..#.###.#",
        "#.###.#.#.###.#.###.#",
        "#.....#..##...#.....#",
        "#######.#.#.#.#######",
        ".........##..........",
        "#..#######.#.#..#.###",
        "##..##..######.####.#",
        "..#.####.#.##..#..#.#",
        "######.##.#.#####.#..",
        "##...##.#.###########",
        "........##..###...###",
        "#######.##.#......#..",
        "#.....#.##....#...###",
        "#.###.#.##...##.###.#",
        "#.###.#.##..#####....",
        "#.###.#..#.###.###.##",
        "#.....#...###..#.#..#",
        "#######.#.#.##.##.##.",
    };
    QImage frame(145, 145, QImage::Format_RGB32);
    frame.fill(Qt::white);
    QPainter painter(&frame);
    for (int row = 0; row < 21; ++row)
        for (int col = 0; col < 21; ++col)
            if (modules[row][col] == '#')
                painter.fillRect((col + 4) * 5, (row + 4) * 5, 5, 5, Qt::black);
    painter.end();
    QCOMPARE(core::decodeBarcode(frame), QStringLiteral("00042"));
}

void TestBarcodeInput::serialScannerReassemblesRecords() {
    core::SerialBarcodeBuffer buffer;
    QString error;
    QVERIFY(buffer.read(QByteArray("000"), error).isEmpty());
    QCOMPARE(buffer.read(QByteArray("42\r\n"), error), QStringLiteral("00042"));
    QVERIFY(error.isEmpty());
    QVERIFY(buffer.read(QByteArray(4097, 'X'), error).isEmpty());
    QVERIFY(!error.isEmpty());
    error.clear();
    QCOMPARE(buffer.read(QByteArray("ignored\r00017\n"), error), QStringLiteral("00017"));
    QVERIFY(error.isEmpty());
    QVERIFY(buffer.read(QByteArray::fromHex("c30d"), error).isEmpty());
    QVERIFY(error.contains("UTF-8"));
}

void TestBarcodeInput::scanStaysInFieldOrCompletesOnce() {
    Q5250ScreenWidget display;
    auto *buffer = display.screenBuffer();
    buffer->setField(0, 5, 5, false);
    buffer->setField(1, 5, 5, false);
    buffer->setField(2, 5, 5, false);
    display.moveCursor(0, 5);
    const QSignalSpy packets(&display, &Q5250ScreenWidget::inputReady);
    QVERIFY(display.enterBarcode("00042", Completion::Stay).isEmpty());
    QCOMPARE(buffer->cursorPosition(), QPoint(5, 0));
    QCOMPARE(buffer->character(0, 5), uint8_t(0xF0));
    QCOMPARE(buffer->character(0, 9), uint8_t(0xF2));
    QCOMPARE(packets.size(), 0);

    QVERIFY(display.enterBarcode("00042", Completion::Tab).isEmpty());
    QCOMPARE(buffer->cursorPosition(), QPoint(5, 1));
    QCOMPARE(packets.size(), 0);
    QVERIFY(display.enterBarcode("00017", Completion::Enter).isEmpty());
    QCOMPARE(packets.size(), 1);
    QCOMPARE(static_cast<uint8_t>(packets.first().first().toByteArray().at(2)), uint8_t(0xF1));
}

void TestBarcodeInput::fullScanRightAdjustsWithZeroFill() {
    Q5250ScreenWidget display;
    auto *buffer = display.screenBuffer();
    buffer->setField(0, 5, 5, false);
    buffer->setFieldFFW(0, 5, 3, 5); // Right adjust with zero fill.
    buffer->setField(1, 5, 5, false);
    display.moveCursor(0, 5);

    QVERIFY(display.enterBarcode("  123", Completion::Stay).isEmpty());
    QCOMPARE(buffer->cursorPosition(), QPoint(5, 0));
    QCOMPARE(buffer->character(0, 5), uint8_t(0xF0));
    QCOMPARE(buffer->character(0, 6), uint8_t(0xF0));
    QCOMPARE(buffer->character(0, 9), uint8_t(0xF3));
}

void TestBarcodeInput::autoEnterReportsUnmetMandatoryField() {
    Q5250ScreenWidget display;
    auto *buffer = display.screenBuffer();
    buffer->setField(0, 5, 5, false);
    buffer->setFieldFFW(0, 5, 0, 0x80); // Auto-enter.
    buffer->setField(1, 5, 5, false);
    buffer->setFieldFFW(1, 5, 0, 0x08); // Mandatory entry.
    display.moveCursor(0, 5);
    const QSignalSpy packets(&display, &Q5250ScreenWidget::inputReady);

    QVERIFY(!display.enterBarcode("00123", Completion::Enter).isEmpty());
    QCOMPARE(display.keyboardState(), ui::widgets::KeyboardState::ErrorLocked);
    QCOMPARE(packets.size(), 0);
}

void TestBarcodeInput::invalidScanDoesNotPartiallyEditOrSubmit() {
    Q5250ScreenWidget display;
    auto *buffer = display.screenBuffer();
    buffer->setField(0, 5, 5, false);
    buffer->setFieldFFW(0, 5, 5, 0); // Digits only.
    display.moveCursor(0, 5);
    const QSignalSpy packets(&display, &Q5250ScreenWidget::inputReady);
    const auto orig = buffer->character(0, 5);
    QVERIFY(!display.enterBarcode("12A", Completion::Enter).isEmpty());
    QVERIFY(!display.enterBarcode("123456", Completion::Tab).isEmpty());
    display.setReadOnly(true);
    QVERIFY(!display.enterBarcode("123", Completion::Enter).isEmpty());
    QCOMPARE(buffer->character(0, 5), orig);
    QCOMPARE(buffer->cursorPosition(), QPoint(5, 0));
    QCOMPARE(packets.size(), 0);
}

QTEST_MAIN(TestBarcodeInput)
#include "test_barcode_input.moc"
