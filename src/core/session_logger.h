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

#pragma once

#include <QDateTime>

#include <QFile>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QTextStream>

namespace core {

class SessionLogger : public QObject {
    Q_OBJECT

  public:
    enum Verbosity { ScreensOnly, ScreensAndKeys, FullProtocol };
    static constexpr auto kVerbositySetting = "session/logVerbosity";

    explicit SessionLogger(QObject *parent = nullptr);
    ~SessionLogger();

    // A new log file path in `dir` for a session with `host`, named after
    // the host (reduced to characters valid in a file name everywhere) and
    // `when`, and not naming an existing file
    static QString logFilePath(const QString &dir, const QString &host, const QDateTime &when);

    bool start(const QString &filePath, Verbosity verbosity = ScreensAndKeys);
    bool stop();
    bool isActive() const { return m_active; }

    void logScreenTransition(const QString &screenText, int rows, int cols);
    void logKeystroke(const QString &description);
    void logAIDKey(const QString &keyName);
    void logProtocolData(qsizetype bytes, bool inbound);
    void logEvent(const QString &event);

    Verbosity verbosity() const { return m_verbosity; }
    QString filePath() const { return m_filePath; }

  signals:
    void writeFailed(const QString &path, const QString &error);

  private:
    void writeLine(const QString &line, Verbosity minimumVerbosity = ScreensOnly);
    bool flush(QMutexLocker<QMutex> &lock);
    bool fail(QMutexLocker<QMutex> &lock);

    bool m_active = false;
    Verbosity m_verbosity = ScreensAndKeys;
    QString m_filePath;
    QFile m_file;
    QTextStream m_stream;
    QMutex m_mutex;
    int m_screenCount = 0;
};

} // namespace core
