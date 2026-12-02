// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "network/tn5250_qt/client/decoder_adapter.h"
#include "ui/rendering/tn5250_command_handler.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include <QtEndian>
#include <QtTest/QtTest>

class TestEraseToAddress : public QObject {
    Q_OBJECT

  private slots:
    void textFollowsCompleteEraseOrder_data() {
        QTest::addColumn<QByteArray>("attributes");
        QTest::newRow("all") << QByteArray::fromHex("FF");
        QTest::newRow("two types") << QByteArray::fromHex("0001");
        QTest::newRow("three types") << QByteArray::fromHex("000103");
        QTest::newRow("four types") << QByteArray::fromHex("00010203");
    }

    void textFollowsCompleteEraseOrder() {
        QFETCH(QByteArray, attributes);
        ui::widgets::Q5250ScreenWidget widget;
        tn5250::client::DecoderAdapter decoder;
        ui::rendering::TN5250CommandHandler handler;
        handler.setDisplayWidget(&widget);
        handler.connectDecoder(&decoder);

        // Write XXXX, erase the first two cells, then write Y in cell three.
        QByteArray record = QByteArray::fromHex("000012A000000400000304110000110101E7E7E7E7110101030102");
        record.append(static_cast<char>(1 + attributes.size()));
        record.append(attributes);
        record.append(char(0xE8));
        qToBigEndian<quint16>(record.size(), record.data());
        decoder.parseData(record);

        QByteArray row;
        for (int col = 0; col < 4; ++col)
            row.append(static_cast<char>(widget.screenBuffer()->character(0, col)));
        QCOMPARE(row, QByteArray::fromHex("4040E8E7"));
    }
};

QTEST_MAIN(TestEraseToAddress)
#include "test_erase_to_address.moc"
