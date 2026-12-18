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

#include <QLockFile>
#include <QSize>
#include <QStringList>
#include <QTemporaryFile>
#include <memory>

namespace core {

enum class VideoFormat { Mp4, WebM };

// Reserves a video destination and makes the encoded file visible only after
// successful completion. The temporary file lives beside the destination.
class VideoOutput {
  public:
    QString prepare(const QString &path);
    QString publish();

    QString path() const { return m_path; }
    QString temporaryPath() const { return m_file->fileName(); }

    static QStringList encodingArguments(VideoFormat format, QSize size);

  private:
    QString m_path;
    std::unique_ptr<QLockFile> m_lock;
    std::unique_ptr<QTemporaryFile> m_file;
};

} // namespace core
