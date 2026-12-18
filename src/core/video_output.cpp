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

#include "video_output.h"

#include <QDir>
#include <QFileInfo>
#include <filesystem>

namespace core {
namespace {

std::filesystem::path nativePath(const QString &path) {
#ifdef Q_OS_WIN
    return std::filesystem::path(path.toStdWString());
#else
    return std::filesystem::path(QFile::encodeName(path).constData());
#endif
}

} // namespace

QString VideoOutput::prepare(const QString &path) {
    if (path.trimmed().isEmpty())
        return QStringLiteral("Missing required parameter: path");
    const QFileInfo target(path);
    const QString existingPath = target.canonicalFilePath();
    const QString directory = QFileInfo(target.absolutePath()).canonicalFilePath();
    if (directory.isEmpty() || (target.exists() && !target.isFile()))
        return QStringLiteral("The video destination must be a file in an existing folder.");
    m_path = !existingPath.isEmpty() ? existingPath : QDir(directory).absoluteFilePath(target.fileName());

    m_lock = std::make_unique<QLockFile>(m_path + QStringLiteral(".5250ng-recording.lock"));
    m_lock->setStaleLockTime(0);
    if (!m_lock->tryLock()) {
        m_lock.reset();
        return QStringLiteral("Could not reserve the video destination. Check folder permissions or choose another path.");
    }
    m_file = std::make_unique<QTemporaryFile>(m_path + QStringLiteral(".part.XXXXXX"));
    if (!m_file->open()) {
        const QString error = m_file->errorString();
        m_file.reset();
        m_lock.reset();
        return error;
    }
    m_file->close();
    return {};
}

QString VideoOutput::publish() {
    std::error_code error;
    std::filesystem::rename(nativePath(temporaryPath()), nativePath(m_path), error);
    if (error)
        return QStringLiteral("Could not publish the video file: %1").arg(QString::fromStdString(error.message()));
    m_file->setAutoRemove(false);
    return {};
}

QStringList VideoOutput::encodingArguments(VideoFormat format, QSize size) {
    const bool mp4 = format == VideoFormat::Mp4;
    QStringList args{"-an"};
    if (mp4)
        args << "-c:v" << "libx264" << "-preset" << "ultrafast" << "-crf" << "18" << "-movflags" << "+faststart";
    else
        args << "-c:v" << "libvpx-vp9" << "-deadline" << "realtime" << "-cpu-used" << "6" << "-crf" << "24" << "-b:v" << "0";
    const bool evenSize = size.width() % 2 == 0 && size.height() % 2 == 0;
    args << "-pix_fmt" << (evenSize ? "yuv420p" : "yuv444p")
         << "-threads" << "2" << "-f" << (mp4 ? "mp4" : "webm");
    return args;
}

} // namespace core
