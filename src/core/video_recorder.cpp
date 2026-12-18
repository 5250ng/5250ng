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
#include <QFileInfo>
#include <QStandardPaths>
#include <QSignalBlocker>

namespace core {
namespace {

constexpr int framesPerSecond = 15;
constexpr qint64 maxQueuedFrames = framesPerSecond * 3;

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

QJsonObject VideoRecorder::start(const QString &path, Format format, QSize size, RenderFrame render,
                                 const QString &themeId) {
    if (active())
        return {{"error", "This session is already recording to video."}};
    if (path.trimmed().isEmpty())
        return {{"error", "Missing required parameter: path"}};
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (ffmpeg.isEmpty())
        return {{"error", "Video recording requires FFmpeg on PATH."}};

    auto output = std::make_unique<VideoOutput>();
    const QString outputError = output->prepare(path);
    if (!outputError.isEmpty())
        return {{"error", outputError}};

    m_path = output->path();
    m_output = std::move(output);
    m_error.clear();
    m_encoderError.clear();
    m_frames = m_durationMs = 0;
    m_stopping = false;
    m_size = size;
    m_themeId = themeId;

    QStringList args{"-hide_banner", "-loglevel", "error", "-nostats", "-nostdin", "-y",
        "-f", "rawvideo", "-pixel_format", "rgba",
        "-video_size", QStringLiteral("%1x%2").arg(size.width()).arg(size.height()),
        "-framerate", QString::number(framesPerSecond), "-i", "pipe:0"};
    args << VideoOutput::encodingArguments(format, size) << m_output->temporaryPath();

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
        || QFileInfo(m_output->temporaryPath()).size() == 0) {
        const QString detail = QString::fromLocal8Bit(m_encoderError).trimmed();
        fail(detail.isEmpty() ? QStringLiteral("FFmpeg did not finish writing the video.") : detail);
        return;
    }

    const QString error = m_output->publish();
    if (!error.isEmpty()) {
        fail(error);
        return;
    }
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
}

QJsonObject VideoRecorder::status() const {
    QJsonObject result{{"recording", active()}, {"path", m_path}, {"frames", m_frames},
                       {"duration_ms", active() && !m_stopping ? m_elapsed.elapsed() : m_durationMs},
                       {"width", m_size.width()}, {"height", m_size.height()}, {"theme", m_themeId}};
    if (!m_error.isEmpty())
        result["last_error"] = m_error;
    return result;
}

} // namespace core
