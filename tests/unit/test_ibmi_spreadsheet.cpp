// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "network/hostserver/ibmi_spreadsheet.h"
#include "network/hostserver/ods.h"
#include <QFile>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QVariant>
#include <QtEndian>
#include <QtTest/QtTest>

class TestIbmiSpreadsheet : public QObject {
    Q_OBJECT

  private slots:
    void spreadsheetRoundTripPreservesLiteralCells() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("literals.ods");
        const QVector<ibmi::SpreadsheetRow> rows{
            {1, {"ID", "DESCRIPTION", "BLANK", "EMPTY"}},
            {2, {"000001", QString::fromUtf8("=é  & < >\tNext\nRow"), QString(), QStringLiteral("")}},
            {3, {QString(), QString(), QString(), QString()}},
        };
        const auto error = ibmi::writeSpreadsheet(path, rows);
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QFile ods(path);
        QVERIFY(ods.open(QIODevice::ReadOnly));
        const auto localHeader = ods.read(30);
        QCOMPARE(localHeader.size(), 30);
        QCOMPARE(qFromLittleEndian<quint32>(localHeader.constData() + 22), quint32(46));
        QCOMPARE(qFromLittleEndian<quint16>(localHeader.constData() + 28), quint16(0));
        QCOMPARE(ods.read(8), QByteArray("mimetype"));
        QVERIFY(ods.read(64).startsWith("application/vnd.oasis.opendocument.spreadsheet"));
        const auto result = ibmi::readSpreadsheet(path);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.rows.size(), 3);
        QCOMPARE(result.rows.at(1).cells, rows.at(1).cells);
        QVERIFY(result.rows.at(1).cells.at(2).isNull());
        QVERIFY(!result.rows.at(1).cells.at(3).isNull());
        QVERIFY(result.rows.at(2).cells.isEmpty());
    }

    void downloadAndUploadUsePreparedRowsAndRollBackRejectedData() {
        if (!QSqlDatabase::isDriverAvailable("QSQLITE"))
            QSKIP("Qt SQLite driver is unavailable");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto database = QSqlDatabase::addDatabase("QSQLITE", "transfer-test");
        database.setDatabaseName(":memory:");
        QVERIFY(database.open());
        QSqlQuery query(database);
        QVERIFY(query.exec("CREATE TABLE source (ID TEXT NOT NULL, PAYLOAD TEXT)"));
        QVERIFY(query.exec("INSERT INTO source VALUES ('00001', '=value'), ('00002', NULL)"));
        QVERIFY(query.exec("CREATE TABLE target (ID TEXT PRIMARY KEY NOT NULL, PAYLOAD TEXT)"));

        const auto path = directory.filePath("data.ods");
        const auto downloaded = ibmi::downloadTable(database, "main", "source", path);
        QVERIFY2(downloaded.error.isEmpty(), qPrintable(downloaded.error));
        QCOMPARE(downloaded.rows, 2);
        const auto uploaded = ibmi::uploadTable(database, "main", "target", path);
        QVERIFY2(uploaded.error.isEmpty(), qPrintable(uploaded.error));
        QCOMPARE(uploaded.rows, 2);
        QVERIFY(query.exec("SELECT ID, PAYLOAD FROM target ORDER BY ID"));
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toString(), QStringLiteral("00001"));
        QCOMPARE(query.value(1).toString(), QStringLiteral("=value"));
        QVERIFY(query.next());
        QVERIFY(query.value(1).isNull());
        query.finish();

        const auto invalid = directory.filePath("rejected.ods");
        QVERIFY(ibmi::writeSpreadsheet(invalid, {{1, {"ID", "PAYLOAD"}},
                                                 {2, {"00003", "new"}},
                                                 {3, {"00001", "duplicate"}}}).isEmpty());
        const auto rejected = ibmi::uploadTable(database, "main", "target", invalid);
        QVERIFY(rejected.error.contains("row 3 was rejected"));
        QCOMPARE(rejected.rows, 1);
        QVERIFY(query.exec("SELECT COUNT(*) FROM target"));
        QVERIFY(query.next());
        QCOMPARE(query.value(0).toInt(), 2);
    }
};

QTEST_GUILESS_MAIN(TestIbmiSpreadsheet)
#include "test_ibmi_spreadsheet.moc"
