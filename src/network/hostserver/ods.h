// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QStringList>
#include <QVector>

namespace ibmi {

struct SpreadsheetRow {
    qsizetype sheetRow;
    QStringList cells; // A null string represents an empty cell.
};

struct Spreadsheet {
    QVector<SpreadsheetRow> rows;
    QString error;
};

inline constexpr qsizetype maxSpreadsheetCells = 1000000;
inline constexpr qsizetype maxSpreadsheetXmlBytes = 64 * 1024 * 1024;

Spreadsheet readSpreadsheet(const QString &path);
QString writeSpreadsheet(const QString &path, const QVector<SpreadsheetRow> &rows);

} // namespace ibmi
