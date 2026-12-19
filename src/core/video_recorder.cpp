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
constexpr qint64 maxQueuedImageBytes = 128 * 1024 * 1024;

} // namespace

VideoRecorder::VideoRecorder(QObject *parent) : QObject(parent) {
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setInterval(1000 / framesPerSecond);
    connect(&m_timer, &QTimer::timeout, this, &VideoRecorder::sample);
    m_screenChange.setSingleShot(true);
    connect(&m_screenChange, &QTimer::timeout, this, &VideoRecorder::sample);
    connect(&m_encoder, &QProcess::bytesWritten, this, &VideoRecorder::pump, Qt::QueuedConnection);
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
    const qint64 dueFrames = m_elapsed.elapsed() * framesPerSecond / 1000 + 1;
    if (dueFrames - 1 - m_frames > maxQueuedFrames) {
        fail(QStringLiteral("The video encoder could not keep up with the recording."));
        return;
    }
    const QImage frame = m_render().convertToFormat(QImage::Format_RGBA8888);
    if (frame.isNull() || frame.size() != m_size) {
        fail(QStringLiteral("Could not render a frame at the recording resolution."));
        return;
    }
    // Reserve completed intervals for the previous image before scheduling
    // the current one. Encoder progress cannot change these assignments.
    if (!m_frame.isNull() && !queueFrame(m_frame, dueFrames - 1))
        return;
    if (!queueFrame(frame, dueFrames))
        return;
    m_frame = frame;
    pump();
}

bool VideoRecorder::queueFrame(const QImage &frame, qint64 endFrame) {
    if (endFrame <= m_scheduledFrames)
        return true;
    if (!m_pendingFrames.empty() && m_pendingFrames.back().image == frame) {
        m_pendingFrames.back().endFrame = endFrame;
    } else {
        const qint64 imageBytes = frame.sizeInBytes();
        if (!m_pendingFrames.empty() && m_pendingImageBytes + imageBytes > maxQueuedImageBytes) {
            fail(QStringLiteral("The video encoder could not keep up with the recording."));
            return false;
        }
        m_pendingFrames.push_back({frame, endFrame});
        m_pendingImageBytes += imageBytes;
    }
    m_lastScheduledFrame = m_pendingFrames.back().image;
    m_scheduledFrames = endFrame;
    return true;
}

void VideoRecorder::pump() {
    if (!active() || m_stopping)
        return;
    while (!m_pendingFrames.empty()) {
        const auto &run = m_pendingFrames.front();
        const qint64 frameBytes = run.image.sizeInBytes();
        if (m_encoder.bytesToWrite() >= frameBytes)
            return;
        const auto *pixels = reinterpret_cast<const char *>(run.image.constBits());
        if (m_encoder.write(pixels, frameBytes) != frameBytes) {
            fail(m_encoder.errorString());
            return;
        }
        if (++m_frames == run.endFrame) {
            m_pendingImageBytes -= frameBytes;
            m_pendingFrames.pop_front();
        }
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
    const auto drain = [this, &deadline] {
        while (active() && !m_pendingFrames.empty()) {
            pump();
            if (!active() || m_pendingFrames.empty())
                break;
            const auto timeLeft = deadline.remainingTime();
            if (timeLeft <= 0 || !m_encoder.waitForBytesWritten(static_cast<int>(timeLeft)))
                break;
        }
        return active() && m_pendingFrames.empty();
    };
    const qint64 dueFrames = m_durationMs * framesPerSecond / 1000 + 1;
    // At large resolutions only one image may fit in the backlog budget.
    // Drain scheduled runs before filling any remaining intervals or queuing
    // the final image. All writes still share the same deadline.
    if (!drain() || !queueFrame(m_frame, dueFrames - 1) || !drain()) {
        if (active())
            fail(QStringLiteral("Timed out handing queued frames to FFmpeg."));
        return {{"error", m_error}};
    }
    const bool changed = finalFrame != m_lastScheduledFrame;
    if (!queueFrame(finalFrame, qMax(dueFrames, m_scheduledFrames + (changed ? 1 : 0))) || !drain()) {
        if (active())
            fail(QStringLiteral("Timed out handing the final frames to FFmpeg."));
        return {{"error", m_error}};
    }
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
    m_lastScheduledFrame = {};
    m_pendingFrames.clear();
    m_pendingImageBytes = 0;
    m_scheduledFrames = 0;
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
