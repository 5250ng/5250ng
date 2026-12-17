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

#include "session_logger.h"

#include <QFileInfo>
#include <QDateTime>

namespace core {

SessionLogger::SessionLogger(QObject *parent) : QObject(parent) {}

SessionLogger::~SessionLogger() {
    blockSignals(true);
    stop();
}

QString SessionLogger::logFilePath(const QString &dir, const QString &host,
                                   const QDateTime &when) {
    QString safeHost = host;
    for (QChar &c : safeHost) {
        if (!(c.isLetterOrNumber() && c.unicode() < 0x80) && c != '-')
            c = '_';
    }
    if (safeHost.isEmpty())
        safeHost = QStringLiteral("session");
    // File systems cap a name at 255 characters; a DNS name may be 253
    safeHost.truncate(64);
    const QString base = QStringLiteral("%1/session_%2_%3")
                             .arg(dir, safeHost, when.toString(QStringLiteral("yyyyMMdd_HHmmss_zzz")));
    QString path = base + QStringLiteral(".log");
    for (int n = 1; QFileInfo::exists(path); ++n)
        path = QStringLiteral("%1_%2.log").arg(base).arg(n);
    return path;
}

bool SessionLogger::start(const QString &filePath, Verbosity verbosity) {
    // Stop outside the lock to avoid recursive locking deadlock
    if (m_active) stop();

    QMutexLocker lock(&m_mutex);

    m_filePath = filePath;
    m_verbosity = verbosity;
    m_file.setFileName(filePath);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        return fail(lock);

    m_stream.setDevice(&m_file);
    m_stream.resetStatus();
    m_screenCount = 0;

    m_stream << "=== Session log started: "
             << QDateTime::currentDateTime().toString(Qt::ISODate) << " ===\n";
    if (!flush(lock))
        return false;
    m_active = true;
    return true;
}

bool SessionLogger::stop() {
    QMutexLocker lock(&m_mutex);
    if (!m_active) return true;

    m_stream << "=== Session log ended: "
             << QDateTime::currentDateTime().toString(Qt::ISODate)
             << " (" << m_screenCount << " screens) ===\n";
    if (!flush(lock))
        return false;
    m_file.close();
    if (m_file.error() != QFileDevice::NoError)
        return fail(lock);
    m_stream.setDevice(nullptr);
    m_active = false;
    return true;
}

void SessionLogger::logScreenTransition(const QString &screenText, int rows, int cols) {
    QMutexLocker lock(&m_mutex);
    if (!m_active) return;
    ++m_screenCount;

    m_stream << "\n--- Screen #" << m_screenCount << " ["
             << QDateTime::currentDateTime().toString("hh:mm:ss.zzz")
             << "] " << rows << "x" << cols << " ---\n";

    // Write screen content row by row
    for (int r = 0; r < rows && r * cols < screenText.size(); ++r) {
        QString line = screenText.mid(r * cols, cols);
        for (auto &character : line) {
            if (!character.isPrint())
                character = QLatin1Char(' ');
        }
        m_stream << line << '\n';
    }
    flush(lock);
}

void SessionLogger::logKeystroke(const QString &description) {
    writeLine(QString("[KEY] %1").arg(description), ScreensAndKeys);
}

void SessionLogger::logAIDKey(const QString &keyName) {
    writeLine(QString("[AID] %1").arg(keyName), ScreensAndKeys);
}

void SessionLogger::logProtocolData(qsizetype bytes, bool inbound) {
    writeLine(QString("[%1] %2 bytes").arg(inbound ? "RECV" : "SEND").arg(bytes), FullProtocol);
}

void SessionLogger::logEvent(const QString &event) {
    writeLine(QString("[EVENT] %1").arg(event));
}

void SessionLogger::writeLine(const QString &line, Verbosity minimumVerbosity) {
    QMutexLocker lock(&m_mutex);
    if (!m_active || m_verbosity < minimumVerbosity) return;
    m_stream << QDateTime::currentDateTime().toString("hh:mm:ss.zzz")
             << " " << line << '\n';
    flush(lock);
}

bool SessionLogger::flush(QMutexLocker<QMutex> &lock) {
    m_stream.flush();
    if (m_stream.status() == QTextStream::Ok && m_file.flush())
        return true;
    return fail(lock);
}

bool SessionLogger::fail(QMutexLocker<QMutex> &lock) {
    const QString path = m_filePath;
    const QString error = m_file.error() == QFileDevice::NoError
        ? QStringLiteral("Could not write log data") : m_file.errorString();
    m_file.close();
    m_stream.setDevice(nullptr);
    m_active = false;
    lock.unlock();
    emit writeFailed(path, error);
    return false;
}

} // namespace core
