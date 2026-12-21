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

#include "session/manager.h"
#include "logger/logger.h"
#include "session/config.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QRegularExpression>
#include <QStandardPaths>

namespace session {

namespace {

void removePrivateSessionSettings(QJsonObject &json) {
    for (const char *key : {"username", "password", "kerberosSignOn", "sessionVariables", "mcpAllowed",
                           "allowInvalidCertificates", "pcCommandPolicy", "linkOpenConfirm",
                           "pcCommandEnabled", "pcCommandConfirmEachTime",
                           "startupScriptSource", "startupScriptName", "startupScriptLinked",
                           "startupScriptTrigger", "startupScriptOnReconnect"}) {
        json.remove(QLatin1String(key));
    }
}

} // namespace

SessionManager::SessionManager(QObject *parent) : QObject(parent) {
    // Use application data directory for sessions
    QString appDataDir =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    m_sessionsDir = appDataDir + "/sessions";
    ensureSessionsDirectory();

    // Load existing sessions
    QDir dir(m_sessionsDir);
    QStringList filters;
    filters << "*.json";
    QStringList files = dir.entryList(filters, QDir::Files);

    for (const QString &file : files) {
        SessionConfig config;
        const QString filePath = dir.filePath(file);
        if (loadSessionFile(filePath, config)
            && (!m_sessions.contains(config.name())
                || filePath == sessionFilePath(config.name()))) {
            m_sessions[config.name()] = config;
        }
    }
}

SessionManager::~SessionManager() {}

QString SessionManager::sessionsDirectory() const { return m_sessionsDir; }

QString SessionManager::sessionFilePath(const QString &name) const {
    QString safeName = name;
    safeName.replace(QRegularExpression("[^a-zA-Z0-9_-]"), "_");
    safeName.truncate(80);
    const QByteArray digest = QCryptographicHash::hash(
                                  name.toUtf8(), QCryptographicHash::Sha256)
                                  .toHex();
    return m_sessionsDir + "/" + safeName + "-"
           + QString::fromLatin1(digest) + ".json";
}

QString SessionManager::legacySessionFilePath(const QString &name) const {
    QString safeName = name;
    safeName.replace(QRegularExpression("[^a-zA-Z0-9_-]"), "_");
    return m_sessionsDir + "/" + safeName + ".json";
}

void SessionManager::ensureSessionsDirectory() const {
    QDir dir;
    if (!dir.exists(m_sessionsDir)) {
        dir.mkpath(m_sessionsDir);
    }
}

bool SessionManager::saveSession(const SessionConfig &config) {
    if (!config.isValid()) {
        logger::Logger::instance()->warning("SessionManager: Cannot save invalid session");
        return false;
    }

    QString filePath = sessionFilePath(config.name());
    // Write a temporary file and rename it over the profile only once the
    // whole document is on disk, so a failed save leaves the previous
    // profile intact instead of an empty or partial file.
    QSaveFile file(filePath);

    if (!file.open(QIODevice::WriteOnly)) {
        logger::Logger::instance()->warning(QString("SessionManager: Cannot open file for writing: %1").arg(filePath));
        return false;
    }

    // Applies to the temporary file, so the profile (which can hold a
    // password) is owner-only before any data is written to it.
    const QFileDevice::Permissions ownerOnly =
        QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    if (!file.setPermissions(ownerOnly)) {
        logger::Logger::instance()->warning(
            QString("SessionManager: Cannot restrict file permissions: %1")
                .arg(filePath));
        file.cancelWriting();
        return false;
    }

    const QByteArray data = QJsonDocument(config.toJson()).toJson();
    // flush() before commit(): commit() does not see an error from the
    // final buffered write (Qt 6.4) and would rename a truncated file.
    if (file.write(data) != data.size() || !file.flush() || !file.commit()) {
        logger::Logger::instance()->warning(
            QString("SessionManager: Cannot write session file %1: %2")
                .arg(filePath, file.errorString()));
        file.cancelWriting();
        return false;
    }

    // Remove the old lossy path only when it belongs to this profile. A
    // colliding legacy file may contain a different session and must survive.
    const QString legacyPath = legacySessionFilePath(config.name());
    if (legacyPath != filePath && QFile::exists(legacyPath)) {
        SessionConfig legacyConfig;
        if (loadSessionFile(legacyPath, legacyConfig)
            && legacyConfig.name() == config.name()) {
            QFile::remove(legacyPath);
        }
    }

    m_sessions[config.name()] = config;
    emit sessionSaved(config.name());

    return true;
}

bool SessionManager::loadSession(const QString &name, SessionConfig &config) {
    QString filePath = sessionFilePath(name);
    if (QFile::exists(filePath)) {
        return loadSessionFile(filePath, config) && config.name() == name;
    }

    filePath = legacySessionFilePath(name);
    return loadSessionFile(filePath, config) && config.name() == name;
}

bool SessionManager::loadSessionFile(const QString &filePath,
                                     SessionConfig &config) const {
    QFile file(filePath);
    if (!file.exists()) return false;

    if (!file.open(QIODevice::ReadOnly)) {
        logger::Logger::instance()->warning(QString("SessionManager: Cannot open file for reading: %1").arg(filePath));
        return false;
    }

    QByteArray data = file.readAll();
    file.close();

    QJsonDocument doc = QJsonDocument::fromJson(data);
    if (doc.isNull() || !doc.isObject()) {
        logger::Logger::instance()->warning(QString("SessionManager: Invalid JSON in session file: %1").arg(filePath));
        return false;
    }

    return config.fromJson(doc.object());
}

bool SessionManager::exportSession(const QString &name, const QString &path, QString &error) {
    SessionConfig config;
    if (!loadSession(name, config)) {
        error = QString("Could not load saved profile \"%1\".").arg(name);
        return false;
    }

    QJsonObject json = config.toJson();
    if (!config.startupScriptSource().isEmpty())
        json["requiresStartupScript"] = true;
    removePrivateSessionSettings(json);

    QSaveFile file(path);
    const QByteArray data = QJsonDocument(json).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() ||
        !file.flush() || !file.commit()) {
        error = QString("Could not write the profile: %1").arg(file.errorString());
        return false;
    }
    return true;
}

bool SessionManager::readImportedSession(const QString &path, SessionConfig &config,
                                         QStringList &dependencies, QString &error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = QString("Could not read the profile: %1").arg(file.errorString());
        return false;
    }

    QJsonParseError parseError;
    const auto doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        error = QString("Invalid profile JSON: %1").arg(parseError.errorString());
        return false;
    }
    if (!doc.isObject()) {
        error = "A session profile must be a JSON object.";
        return false;
    }

    QJsonObject json = doc.object();
    const QString name = json.value("name").toString().trimmed();
    const QString hostname = json.value("hostname").toString().trimmed();
    if (name.isEmpty() || hostname.isEmpty()) {
        error = "A session name and hostname are required.";
        return false;
    }
    json["name"] = name;
    json["hostname"] = hostname;
    if (json.contains("useTLS") && !json.value("useTLS").isBool()) {
        error = "The TLS mode must be a boolean.";
        return false;
    }
    for (const char *key : {"port", "screenRows", "screenCols", "codePage"}) {
        const auto value = json.value(QLatin1String(key));
        if (!value.isUndefined() && !value.isDouble()) {
            error = QString("The profile field \"%1\" must be a number.").arg(QLatin1String(key));
            return false;
        }
    }

    QStringList localFiles;
    const bool usesStartupScript = json.take("requiresStartupScript").toBool() ||
                                   !json.value("startupScriptSource").toString().isEmpty();
    const auto script = json.take("startupScriptPath").toString();
    if (!script.isEmpty())
        localFiles << QString("Startup script: %1").arg(script);
    else if (usesStartupScript)
        localFiles << "Startup script (no source path in this profile)";

    struct LocalFile {
        const char *key;
        const char *label;
    };
    for (const LocalFile &entry : {LocalFile{"tlsCaCertificateFile", "TLS CA certificate"},
                                    LocalFile{"tlsClientCertificateFile", "TLS client certificate"},
                                    LocalFile{"tlsClientKeyFile", "TLS client key"}}) {
        const QString filePath = json.take(QLatin1String(entry.key)).toString();
        if (!filePath.isEmpty())
            localFiles << QString("%1: %2").arg(QLatin1String(entry.label), filePath);
    }
    removePrivateSessionSettings(json);

    SessionConfig imported;
    if (!imported.fromJson(json)) {
        error = "One or more connection settings are out of range.";
        return false;
    }
    config = imported;
    dependencies = localFiles;
    return true;
}

bool SessionManager::deleteSession(const QString &name) {
    QString filePath = sessionFilePath(name);
    QFile file(filePath);

    if (file.exists()) {
        if (!file.remove()) {
            logger::Logger::instance()->warning(QString("SessionManager: Cannot delete session file: %1").arg(filePath));
            return false;
        }
    }

    const QString legacyPath = legacySessionFilePath(name);
    if (QFile::exists(legacyPath)) {
        SessionConfig legacyConfig;
        if (loadSessionFile(legacyPath, legacyConfig)
            && legacyConfig.name() == name
            && !QFile::remove(legacyPath)) {
            logger::Logger::instance()->warning(
                QString("SessionManager: Cannot delete legacy session file: %1")
                    .arg(legacyPath));
            return false;
        }
    }

    m_sessions.remove(name);
    emit sessionDeleted(name);

    return true;
}

QStringList SessionManager::listSessions() const { return m_sessions.keys(); }

bool SessionManager::sessionExists(const QString &name) const {
    return m_sessions.contains(name);
}

SessionConfig SessionManager::defaultSession() const {
    SessionConfig config;
    config.setName("Default");
    config.setHostname("localhost");
    config.setPort(23);
    config.setUseTLS(false);
    config.setDeviceType("IBM-3179-2");
    config.setScreenRows(24);
    config.setScreenCols(80);
    return config;
}

void SessionManager::setDefaultSession(const SessionConfig &config) {
    saveSession(config);
}

} // namespace session
