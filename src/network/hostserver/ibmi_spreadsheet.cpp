// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ibmi_spreadsheet.h"
#include "ods.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QSet>
#include <QSqlError>
#include <QSqlField>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QVariant>
#include <limits>

namespace ibmi {
namespace {

QString message(const char *text) { return QCoreApplication::translate("IbmiSpreadsheet", text); }

QString quoteIdentifier(QString identifier) {
    return u'"' + identifier.replace(u'"', QStringLiteral("\"\"")) + u'"';
}

QString tableName(const QString &schema, const QString &name) {
    return quoteIdentifier(schema) + u'.' + quoteIdentifier(name);
}

QString cellText(const QVariant &cell) {
    switch (cell.metaType().id()) {
    case QMetaType::Double:
        return QString::number(cell.toDouble(), 'g', std::numeric_limits<double>::max_digits10);
    case QMetaType::QDateTime:
        return cell.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    case QMetaType::QTime:
        return cell.toTime().toString(Qt::ISODateWithMs);
    default:
        return cell.toString();
    }
}

} // namespace

TableTransferResult downloadTable(const QSqlDatabase &database, const QString &schema,
                                  const QString &table, const QString &path) {
    const auto target = tableName(schema, table);
    QSqlQuery metadata(database);
    if (!metadata.exec(QStringLiteral("SELECT * FROM %1 WHERE 1 = 0").arg(target)))
        return {metadata.lastError().text()};
    const auto columns = metadata.record();
    metadata.finish();
    const auto width = columns.count();
    if (width <= 0 || width > 16384)
        return {message("The table has an unsupported number of columns.")};
    QStringList headers;
    QStringList projection;
    for (int col = 0; col < width; ++col) {
        const auto name = columns.fieldName(col);
        const auto quoted = quoteIdentifier(name);
        headers.append(name);
        // QODBC uses an invalid variant for both SQL NULL and a failed
        // column read. Read a separate indicator to distinguish them.
        projection.append(QStringLiteral("CASE WHEN %1 IS NULL THEN 1 ELSE 0 END").arg(quoted));
        if (database.driverName() == QLatin1String("QODBC") && columns.field(col).metaType().id() == QMetaType::QDateTime)
            projection.append(QStringLiteral("CAST(%1 AS VARCHAR(32))").arg(quoted));
        else
            projection.append(quoted);
    }

    QSqlQuery query(database);
    query.setForwardOnly(true);
    query.setNumericalPrecisionPolicy(QSql::HighPrecision);
    if (!query.exec(QStringLiteral("SELECT %1 FROM %2").arg(projection.join(u','), target)))
        return {query.lastError().text()};
    QVector<SpreadsheetRow> rows{{1, headers}};
    qsizetype textChars = 0;
    while (query.next()) {
        if (rows.size() >= qMin(maxSpreadsheetCells / width, qsizetype(1048576)))
            return {message("The table exceeds the supported spreadsheet size."), rows.size() - 1};
        QStringList cells;
        cells.reserve(width);
        for (int col = 0; col < width; ++col) {
            bool indicatorValid = false;
            const int indicator = query.value(2 * col).toInt(&indicatorValid);
            const auto value = query.value(2 * col + 1);
            if (!indicatorValid || (indicator != 0 && indicator != 1)
                || (indicator == 0 && (!value.isValid() || value.isNull() || value.metaType().id() == QMetaType::QByteArray))) {
                return {message("Could not export table row %1, column %2 as spreadsheet text.")
                        .arg(rows.size()).arg(headers.at(col)), rows.size() - 1};
            }
            const auto cell = indicator ? QString() : cellText(value);
            textChars += cell.size();
            if (cell.size() > 1024 * 1024 || textChars > maxSpreadsheetXmlBytes)
                return {message("The table exceeds the supported spreadsheet text size."), rows.size() - 1};
            cells.append(cell);
        }
        rows.append(SpreadsheetRow{rows.size() + 1, std::move(cells)});
    }
    if (query.lastError().isValid())
        return {query.lastError().text(), rows.size() - 1};
    return {writeSpreadsheet(path, rows), rows.size() - 1};
}

TableTransferResult uploadTable(QSqlDatabase database, const QString &schema,
                                const QString &table, const QString &path) {
    const auto sheet = readSpreadsheet(path);
    if (!sheet.error.isEmpty())
        return {sheet.error};
    if (sheet.rows.isEmpty() || sheet.rows.first().sheetRow != 1 || sheet.rows.first().cells.isEmpty())
        return {message("Put the target column names in the first row of the first sheet.")};

    const auto target = tableName(schema, table);
    QSqlQuery metadata(database);
    if (!metadata.exec(QStringLiteral("SELECT * FROM %1 WHERE 1 = 0").arg(target)))
        return {metadata.lastError().text()};
    const auto record = metadata.record();
    metadata.finish();
    QStringList availableColumns;
    for (int col = 0; col < record.count(); ++col)
        availableColumns.append(record.fieldName(col));

    QStringList quotedColumns;
    QStringList markers;
    QSet<QString> selectedColumns;
    for (const auto &header : sheet.rows.first().cells) {
        if (header.isEmpty() || !availableColumns.contains(header))
            return {message("Spreadsheet column %1 does not name a column in the target table.").arg(quotedColumns.size() + 1)};
        if (selectedColumns.contains(header))
            return {message("The spreadsheet repeats target column %1.").arg(header)};
        selectedColumns.insert(header);
        quotedColumns.append(quoteIdentifier(header));
        markers.append(QStringLiteral("?"));
    }

    if (!database.transaction())
        return {message("Could not start a database transaction: %1").arg(database.lastError().text())};

    QSqlQuery insert(database);
    qsizetype processed = 0;
    const auto reject = [&](QString error) -> TableTransferResult {
        insert.finish();
        if (database.rollback())
            error += u'\n' + message("Rolled back %1 row(s). No rows were uploaded.").arg(processed);
        else
            error += u'\n' + message("Rollback failed. Verify the destination table before retrying: %1").arg(database.lastError().text());
        return {error, processed};
    };
    if (!insert.prepare(QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
            .arg(target, quotedColumns.join(u','), markers.join(u','))))
        return reject(insert.lastError().text());

    const auto width = quotedColumns.size();
    for (qsizetype i = 1; i < sheet.rows.size(); ++i) {
        const auto &row = sheet.rows.at(i);
        if (row.cells.size() > width)
            return reject(message("Spreadsheet row %1 contains values beyond the column headers.").arg(row.sheetRow));
        for (qsizetype col = 0; col < width; ++col) {
            const auto value = row.cells.value(col);
            insert.bindValue(col, value.isNull() ? QVariant(QMetaType::fromType<QString>()) : QVariant(value));
        }
        if (!insert.exec())
            return reject(message("Spreadsheet row %1 was rejected: %2").arg(row.sheetRow).arg(insert.lastError().text()));
        ++processed;
    }
    insert.finish();
    if (!database.commit())
        return reject(message("Could not commit the upload: %1").arg(database.lastError().text()));
    return {{}, processed};
}

} // namespace ibmi
