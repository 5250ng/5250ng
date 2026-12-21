// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ibmi_spool.h"
#include <QCoreApplication>
#include <QSaveFile>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>

namespace ibmi {

OutputQueuePage listOutputQueue(const DatabaseCredentials &credentials, const QString &library,
                               const QString &queue, int page) {
    constexpr int pageSize = 200;
    OutputQueuePage result;
    DatabaseConnection connection(credentials);
    if (!connection.database().isOpen()) {
        result.error = connection.error();
        return result;
    }

    QSqlQuery query(connection.database());
    query.setForwardOnly(true);
    const auto sql = QStringLiteral(
        "SELECT SPOOLED_FILE_NAME, FILE_NUMBER, JOB_NAME, CREATE_TIMESTAMP, STATUS, USER_DATA "
        "FROM TABLE(QSYS2.OUTPUT_QUEUE_ENTRIES(CAST(? AS VARCHAR(10)), CAST(? AS VARCHAR(10)), 'NO')) AS Q "
        "ORDER BY CREATE_TIMESTAMP DESC, JOB_NAME, SPOOLED_FILE_NAME, FILE_NUMBER "
        "OFFSET %1 ROWS FETCH NEXT %2 ROWS ONLY").arg(qint64(page) * pageSize).arg(pageSize + 1);
    if (query.prepare(sql)) {
        query.addBindValue(library);
        query.addBindValue(queue);
        if (query.exec()) {
            while (query.next()) {
                if (result.entries.size() == pageSize) {
                    result.hasMore = true;
                    break;
                }
                result.entries.append(SpoolEntry{query.value(0).toString(), query.value(1).toInt(),
                    query.value(2).toString(), query.value(3).toString(), query.value(4).toString(),
                    query.value(5).toString()});
            }
        }
    }
    if (query.lastError().isValid())
        result.error = query.lastError().text();
    return result;
}

SpoolReadResult readSpooledFile(const DatabaseCredentials &credentials, const SpoolEntry &entry,
                               const QString &savePath) {
    constexpr qsizetype maxPreviewChars = 1024 * 1024;
    SpoolReadResult result;
    if (entry.name.isEmpty() || entry.jobName.isEmpty() || entry.number <= 0) {
        result.error = QCoreApplication::translate("IbmiSpool", "The selected entry has no complete spool file identifier.");
        return result;
    }
    DatabaseConnection connection(credentials);
    if (!connection.database().isOpen()) {
        result.error = connection.error();
        return result;
    }

    QSqlQuery query(connection.database());
    query.setForwardOnly(true);
    if (!query.prepare(QStringLiteral(
            "SELECT COALESCE(SPOOLED_DATA, '') FROM TABLE(SYSTOOLS.SPOOLED_FILE_DATA("
            "JOB_NAME => CAST(? AS VARCHAR(28)), SPOOLED_FILE_NAME => CAST(? AS VARCHAR(10)), "
            "SPOOLED_FILE_NUMBER => CAST(? AS INTEGER), IGNORE_ERRORS => 'NO')) AS S "
            "ORDER BY ORDINAL_POSITION"))) {
        result.error = query.lastError().text();
        return result;
    }
    query.addBindValue(entry.jobName);
    query.addBindValue(entry.name);
    query.addBindValue(entry.number);
    if (!query.exec()) {
        result.error = query.lastError().text();
        return result;
    }

    QSaveFile file(savePath);
    if (!savePath.isEmpty() && !file.open(QIODevice::WriteOnly)) {
        result.error = file.errorString();
        return result;
    }
    while (query.next()) {
        const auto record = query.value(0);
        if (!record.isValid()) {
            result.error = QCoreApplication::translate("IbmiSpool", "Could not read spool record %1.").arg(result.records + 1);
            return result;
        }
        const QString line = record.toString() + QLatin1Char('\n');
        if (savePath.isEmpty()) {
            if (line.size() > maxPreviewChars - result.preview.size()) {
                result.truncated = true;
                break;
            }
            result.preview.append(line);
        } else {
            const auto bytes = line.toUtf8();
            if (file.write(bytes) != bytes.size()) {
                result.error = file.errorString();
                return result;
            }
        }
        ++result.records;
    }
    if (query.lastError().isValid())
        result.error = query.lastError().text();
    else if (!savePath.isEmpty() && !file.commit())
        result.error = file.errorString();
    return result;
}

} // namespace ibmi
