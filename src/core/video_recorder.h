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

#include "video_output.h"

#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>
#include <deque>
#include <functional>
#include <memory>

namespace core {

class VideoRecorder : public QObject {
    Q_OBJECT

  public:
    using Format = VideoFormat;
    using RenderFrame = std::function<QImage()>;

    explicit VideoRecorder(QObject *parent = nullptr);
    ~VideoRecorder() override;
    QJsonObject start(const QString &path, Format format, QSize size, RenderFrame render,
                      const QString &themeId = {});
    QJsonObject stop();
    QJsonObject status() const;
    bool active() const { return bool(m_output); }
    void screenChanged();

  signals:
    void stopped(const QString &path, const QString &error);

  private:
    void sample();
    bool queueFrame(const QImage &frame, qint64 endFrame);
    void pump();
    void finish(int exitCode, QProcess::ExitStatus exitStatus);
    void fail(const QString &message);
    void cleanup();

    QProcess m_encoder;
    QTimer m_timer;
    QTimer m_screenChange;
    QElapsedTimer m_elapsed;
    std::unique_ptr<VideoOutput> m_output;
    QString m_path;
    QString m_error;
    QString m_themeId;
    QByteArray m_encoderError;
    RenderFrame m_render;
    QImage m_frame;
    QImage m_lastScheduledFrame;
    struct FrameRun {
        QImage image;
        qint64 endFrame;
    };
    std::deque<FrameRun> m_pendingFrames;
    qint64 m_pendingImageBytes = 0;
    qint64 m_scheduledFrames = 0;
    QSize m_size;
    qint64 m_frames = 0;
    qint64 m_durationMs = 0;
    bool m_stopping = false;
};

} // namespace core
