// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QSqlDatabase>
#include <QString>

namespace ibmi {

struct DatabaseCredentials {
    QString dataSource;
    QString user;
    QString password;
};

// Create, use, and destroy this connection on the thread running the query.
class DatabaseConnection {
  public:
    explicit DatabaseConnection(const DatabaseCredentials &credentials);
    ~DatabaseConnection();
    DatabaseConnection(const DatabaseConnection &) = delete;
    DatabaseConnection &operator=(const DatabaseConnection &) = delete;

    const QSqlDatabase &database() const { return m_database; }
    const QString &error() const { return m_error; }

  private:
    QSqlDatabase m_database;
    QString m_error;
};

} // namespace ibmi
