// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QSqlDatabase>
#include <QString>

namespace ibmi {

struct TableTransferResult {
    QString error;
    qsizetype rows = 0;
};

TableTransferResult downloadTable(const QSqlDatabase &database, const QString &schema,
                                  const QString &table, const QString &path);
TableTransferResult uploadTable(QSqlDatabase database, const QString &schema,
                                const QString &table, const QString &path);

} // namespace ibmi
