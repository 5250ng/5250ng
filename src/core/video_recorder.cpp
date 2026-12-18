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

#include "video_recorder.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QSignalBlocker>
#include <filesystem>

namespace core {
namespace {

constexpr int framesPerSecond = 15;
constexpr qint64 maxQueuedFrames = framesPerSecond * 3;

std::filesystem::path nativePath(const QString &path) {
#ifdef Q_OS_WIN
    return std::filesystem::path(path.toStdWString());
#else
    return std::filesystem::path(QFile::encodeName(path).constData());
#endif
}

} // namespace

VideoRecorder::VideoRecorder(QObject *parent) : QObject(parent) {
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setInterval(1000 / framesPerSecond);
    connect(&m_timer, &QTimer::timeout, this, &VideoRecorder::sample);
    m_screenChange.setSingleShot(true);
    connect(&m_screenChange, &QTimer::timeout, this, &VideoRecorder::sample);
    connect(&m_encoder, &QProcess::bytesWritten, this, [this] {
        if (m_elapsed.isValid())
            pump(m_elapsed.elapsed() * framesPerSecond / 1000 + 1);
    }, Qt::QueuedConnection);
    connect(&m_encoder, &QProcess::readyReadStandardError, this, [this] {
        m_encoderError += m_encoder.readAllStandardError();
        if (m_encoderError.size() > 4096)
            m_encoderError = m_encoderError.last(4096);
    });
    connect(&m_encoder, &QProcess::finished, this, &VideoRecorder::finish);
    connect(&m_encoder, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (active() && error == QProcess::WriteError)
            fail(m_encoder.errorString());
    });
}

VideoRecorder::~VideoRecorder() {
    stop();
}

QJsonObject VideoRecorder::start(const QString &path, Format format, QSize size, RenderFrame render) {
    if (active())
        return {{"error", "This session is already recording to video."}};
    if (path.trimmed().isEmpty())
        return {{"error", "Missing required parameter: path"}};
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty())
        return {{"error", "Video recording requires FFmpeg on PATH."}};

    const QFileInfo target(path);
    const QString existingPath = target.canonicalFilePath();
    const QString directory = QFileInfo(target.absolutePath()).canonicalFilePath();
    if (directory.isEmpty() || (target.exists() && !target.isFile()))
        return {{"error", "The video destination must be a file in an existing folder."}};
    m_path = !existingPath.isEmpty() ? existingPath : QDir(directory).absoluteFilePath(target.fileName());
    m_error.clear();
    m_encoderError.clear();
    m_frames = m_durationMs = 0;
    m_stopping = false;
    m_size = size;

    m_lock = std::make_unique<QLockFile>(m_path + QStringLiteral(".5250ng-recording.lock"));
    m_lock->setStaleLockTime(0);
    if (!m_lock->tryLock()) {
        cleanup();
        return {{"error", "Could not reserve the video destination. Check folder permissions or choose another path."}};
    }
    m_output = std::make_unique<QTemporaryFile>(m_path + QStringLiteral(".part.XXXXXX"));
    if (!m_output->open()) {
        const QString error = m_output->errorString();
        cleanup();
        return {{"error", error}};
    }
    m_output->close();

    const bool mp4 = format == Format::Mp4;
    QStringList args{"-hide_banner", "-loglevel", "error", "-nostats", "-nostdin", "-y",
        "-f", "rawvideo", "-pixel_format", "rgba",
        "-video_size", QStringLiteral("%1x%2").arg(size.width()).arg(size.height()),
        "-framerate", QString::number(framesPerSecond), "-i", "pipe:0", "-an"};
    if (mp4)
        args << "-c:v" << "libx264" << "-preset" << "ultrafast" << "-crf" << "18" << "-movflags" << "+faststart";
    else
        args << "-c:v" << "libvpx-vp9" << "-deadline" << "realtime" << "-cpu-used" << "6" << "-crf" << "24" << "-b:v" << "0";
    const bool evenSize = size.width() % 2 == 0 && size.height() % 2 == 0;
    args << "-pix_fmt" << (evenSize ? "yuv420p" : "yuv444p")
         << "-threads" << "2" << "-f" << (mp4 ? "mp4" : "webm") << m_output->fileName();

    m_render = std::move(render);
    m_encoder.start(ffmpeg, args);
    if (!m_encoder.waitForStarted(2500)) {
        const QString error = m_encoder.errorString();
        cleanup();
        return {{"error", error}};
    }
    m_elapsed.start();
    m_timer.start();
    sample();
    if (!active())
        return {{"error", m_error}};
    return status();
}

void VideoRecorder::screenChanged() {
    if (active() && !m_screenChange.isActive())
        m_screenChange.start(0);
}

void VideoRecorder::sample() {
    if (!active() || m_stopping)
        return;
    if (m_elapsed.elapsed() * framesPerSecond / 1000 - m_frames > maxQueuedFrames) {
        fail(QStringLiteral("The video encoder could not keep up with the recording."));
        return;
    }
    const QImage frame = m_render().convertToFormat(QImage::Format_RGBA8888);
    if (frame.isNull() || frame.size() != m_size) {
        fail(QStringLiteral("Could not render a frame at the recording resolution."));
        return;
    }
    // Fill any elapsed frame intervals with the previous image. This keeps
    // idle time and avoids shifting a later screen change into the past.
    const qint64 dueFrames = m_elapsed.elapsed() * framesPerSecond / 1000 + 1;
    pump(dueFrames - 1);
    if (active()) {
        m_frame = frame;
        pump(dueFrames);
    }
}

void VideoRecorder::pump(qint64 dueFrames) {
    if (!active() || m_stopping || m_frame.isNull())
        return;
    const qint64 frameBytes = m_frame.sizeInBytes();
    while (m_frames < dueFrames && m_encoder.bytesToWrite() < frameBytes) {
        const auto *pixels = reinterpret_cast<const char *>(m_frame.constBits());
        if (m_encoder.write(pixels, frameBytes) != frameBytes) {
            fail(m_encoder.errorString());
            return;
        }
        ++m_frames;
        m_lastQueuedFrame = m_frame;
    }
}

QJsonObject VideoRecorder::stop() {
    if (!active())
        return status();

    m_timer.stop();
    m_screenChange.stop();
    m_durationMs = m_elapsed.elapsed();
    const QImage finalFrame = m_render().convertToFormat(QImage::Format_RGBA8888);
    if (finalFrame.isNull() || finalFrame.size() != m_size) {
        fail(QStringLiteral("Could not render the final video frame."));
        return {{"error", m_error}};
    }

    QDeadlineTimer deadline(8000);
    const auto drainTo = [this, &deadline](qint64 target) {
        while (active() && m_frames < target) {
            pump(target);
            if (m_frames >= target || !active())
                break;
            const auto timeLeft = deadline.remainingTime();
            if (timeLeft <= 0 || !m_encoder.waitForBytesWritten(static_cast<int>(timeLeft)))
                break;
        }
        return active() && m_frames >= target;
    };
    const qint64 dueFrames = m_durationMs * framesPerSecond / 1000 + 1;
    if (drainTo(dueFrames - 1)) {
        const bool changed = finalFrame != m_lastQueuedFrame;
        m_frame = finalFrame;
        if (!drainTo(qMax(dueFrames, m_frames + (changed ? 1 : 0))) && active())
            fail(QStringLiteral("Timed out handing the final frames to FFmpeg."));
    } else if (active()) {
        fail(QStringLiteral("Timed out handing queued frames to FFmpeg."));
    }
    if (!active())
        return {{"error", m_error}};
    m_stopping = true;
    m_encoder.closeWriteChannel();
    if (m_encoder.state() != QProcess::NotRunning && !m_encoder.waitForFinished(static_cast<int>(deadline.remainingTime()))) {
        if (active())
            fail(QStringLiteral("Timed out finishing the video file."));
    }
    if (!m_error.isEmpty())
        return {{"error", m_error}};
    return status();
}

void VideoRecorder::finish(int exitCode, QProcess::ExitStatus exitStatus) {
    if (!active())
        return;
    if (!m_stopping || exitStatus != QProcess::NormalExit || exitCode != 0 || !m_frames
        || QFileInfo(m_output->fileName()).size() == 0) {
        const QString detail = QString::fromLocal8Bit(m_encoderError).trimmed();
        fail(detail.isEmpty() ? QStringLiteral("FFmpeg did not finish writing the video.") : detail);
        return;
    }

    std::error_code error;
    std::filesystem::rename(nativePath(m_output->fileName()), nativePath(m_path), error);
    if (error) {
        fail(QStringLiteral("Could not publish the video file: %1").arg(QString::fromStdString(error.message())));
        return;
    }
    m_output->setAutoRemove(false);
    cleanup();
    emit stopped(m_path, {});
}

void VideoRecorder::fail(const QString &message) {
    m_error = message;
    if (m_elapsed.isValid() && !m_stopping)
        m_durationMs = m_elapsed.elapsed();
    // Prevent the final process notification from publishing a failed file.
    m_timer.stop();
    if (m_encoder.state() != QProcess::NotRunning) {
        const QSignalBlocker blocker(&m_encoder);
        m_encoder.kill();
        m_encoder.waitForFinished(1000);
    }
    cleanup();
    emit stopped(m_path, m_error);
}

void VideoRecorder::cleanup() {
    m_timer.stop();
    m_render = {};
    m_frame = {};
    m_lastQueuedFrame = {};
    m_screenChange.stop();
    m_elapsed.invalidate();
    m_output.reset();
    m_lock.reset();
}

QJsonObject VideoRecorder::status() const {
    QJsonObject result{{"recording", active()}, {"path", m_path}, {"frames", m_frames},
                       {"duration_ms", active() && !m_stopping ? m_elapsed.elapsed() : m_durationMs},
                       {"width", m_size.width()}, {"height", m_size.height()}};
    if (!m_error.isEmpty())
        result["last_error"] = m_error;
    return result;
}

} // namespace core
