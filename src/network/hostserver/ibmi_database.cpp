// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ibmi_database.h"
#include <QCoreApplication>
#include <QRegularExpression>
#include <QSqlError>
#include <QUuid>
#include <QVersionNumber>

namespace ibmi {

DatabaseConnection::DatabaseConnection(const DatabaseCredentials &credentials) {
    const auto source = credentials.dataSource.trimmed();
    static const QRegularExpression dataSourceName(QStringLiteral(R"(\A[^\x00-\x1f\x7f;={}]{1,32}\z)"));
    if (!dataSourceName.match(source).hasMatch() || source.contains(".dsn", Qt::CaseInsensitive)) {
        m_error = QCoreApplication::translate("IbmiDatabase", "Enter the name of a configured IBM i ODBC data source.");
        return;
    }
    if (!QSqlDatabase::isDriverAvailable(QStringLiteral("QODBC"))) {
        m_error = QCoreApplication::translate("IbmiDatabase", "The Qt ODBC driver is unavailable. "
                                               "Install QODBC and an IBM i Access ODBC driver.");
        return;
    }

    auto user = credentials.user.trimmed();
    auto password = credentials.password;
    const auto qt = QVersionNumber::fromString(QString::fromLatin1(qVersion()));
    const auto unsupportedCredential = [&](const QString &value) {
        // Qt 6.7 and early Qt 6.8 use ordinary quotes for ODBC attributes.
        // The next implementation rewrites closing braces rather than escaping them.
        static const QRegularExpression needsBraces(QStringLiteral(R"([;{}"'])"));
        return value.contains(QChar::Null)
            || (qt >= QVersionNumber(6, 7) && qt < QVersionNumber(6, 8, 3) && needsBraces.match(value).hasMatch())
            || (qt >= QVersionNumber(6, 8, 3) && qt < QVersionNumber(6, 9, 2) && value.contains(u'}'));
    };
    if (unsupportedCredential(user) || unsupportedCredential(password)) {
        m_error = QCoreApplication::translate("IbmiDatabase", "This Qt ODBC driver cannot represent these credentials. "
                                              "Use authentication configured in the data source or update Qt.");
        return;
    }
    if (qt < QVersionNumber(6, 7)) {
        const auto escapeAttribute = [](QString value) {
            return value.isEmpty() ? value : u'{' + value.replace(u'}', QStringLiteral("}}")) + u'}';
        };
        user = escapeAttribute(user);
        password = escapeAttribute(password);
    }

    m_database = QSqlDatabase::addDatabase(QStringLiteral("QODBC"), QUuid::createUuid().toString());
    m_database.setDatabaseName(source);
    m_database.setConnectOptions(QStringLiteral("SQL_ATTR_ODBC_VERSION=SQL_OV_ODBC3"));
    if (!m_database.open(user, password)) {
        m_error = m_database.lastError().text();
        if (!password.isEmpty())
            m_error.replace(password, QStringLiteral("[redacted]"));
        if (!credentials.password.isEmpty())
            m_error.replace(credentials.password, QStringLiteral("[redacted]"));
    }
}

DatabaseConnection::~DatabaseConnection() {
    if (m_database.isValid()) {
        const auto connection = m_database.connectionName();
        m_database.close();
        m_database = {};
        QSqlDatabase::removeDatabase(connection);
    }
}

} // namespace ibmi
