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

#include "pcap_video_job.h"
#include "agent/tool_definitions.h"
#include "tn5250_command_handler.h"
#include "ui/themes/terminal_theme_manager.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QImageWriter>
#include <QJsonArray>
#include <QPointer>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtNumeric>
#include <limits>
#include "network/tn5250_qt/devices/devices.h"

namespace ui::rendering {
namespace {

constexpr qint64 usecPerSecond = 1000000;
constexpr qint64 finalFrameHold = usecPerSecond / 15;
// Keep MP4 sample durations within a signed 32-bit microsecond interval.
constexpr qint64 maxSampleHold = 1000 * usecPerSecond;
// Bound generated references per captured pause. PCAPNG timestamps can
// describe millennia, even when the file contains only a few records.
constexpr qint64 maxHoldReferences = 4096;

struct LoadedCapture {
    core::pcap::ReplaySession session;
    QString error;
};

QString captureError(const QString &path, const QString &error) {
    return QObject::tr("Capture %1: %2").arg(path, error);
}

QJsonArray replayWarnings(const core::pcap::ReplaySession &capture) {
    QJsonArray warnings;
    if (!capture.gaps.isEmpty()) {
        warnings.append(QObject::tr("The capture contains %1 TCP gap(s). Screen updates spanning missing data were skipped.")
                            .arg(capture.gaps.size()));
    }
    if (capture.incompleteCapture)
        warnings.append(QObject::tr("The capture is truncated. Some records may be missing."));
    return warnings;
}

ui::widgets::TerminalCaptureFooter replayFooter(const ui::widgets::Q5250ScreenWidget &display,
                                               const core::pcap::ReplaySession &capture) {
    const auto cursor = display.screenBuffer()->cursorPosition();
    const QString coordinates = QStringLiteral("%1/%2")
        .arg(cursor.y() + 1, 2, 10, QLatin1Char('0')).arg(cursor.x() + 1, 3, 10, QLatin1Char('0'));
    const QString codePage = QStringLiteral("CP %1").arg(static_cast<int>(display.codePage().id()), 3, 10, QLatin1Char('0'));
    QStringList indicators;
    using KeyboardState = ui::widgets::KeyboardState;
    switch (display.keyboardState()) {
    case KeyboardState::ErrorLocked: {
        const int error = display.operatorErrorCode();
        indicators.append(error ? QStringLiteral("X ERR %1").arg(error, 4, 10, QLatin1Char('0'))
                                : QStringLiteral("X ERR"));
        break;
    }
    case KeyboardState::Locked:
        indicators.append(display.awaitingHost() ? QStringLiteral("X CLOCK") : QStringLiteral("X SYSTEM"));
        break;
    case KeyboardState::SystemRequest:
        indicators.append(QStringLiteral("SYSREQ"));
        break;
    case KeyboardState::Unlocked:
        break;
    }
    if (display.messageWaiting())
        indicators.append(QStringLiteral("MW"));
    if (display.insertMode())
        indicators.append(QStringLiteral("INS"));
    return {{}, capture.deviceType, codePage, indicators.join(QStringLiteral("  ")), coordinates};
}

} // namespace

struct PcapVideoJob::State {
    PcapVideoOptions options;
    ui::themes::TerminalTheme theme;
    std::optional<ui::widgets::TerminalCaptureStyle> style;
    QString ffmpeg;
    QPointer<QThread> reader;
    std::unique_ptr<core::VideoOutput> output;
    std::unique_ptr<QTemporaryDir> work;
    QFile manifest;
    QByteArray encoderError;
    QProcess encoder;
    core::pcap::ReplaySession capture;
    std::unique_ptr<ui::widgets::Q5250ScreenWidget> display;
    std::unique_ptr<tn5250::client::DecoderAdapter> decoder;
    std::unique_ptr<TN5250CommandHandler> handler;
    qsizetype processed = 0;
    qint64 lastCaptureTime = 0; // High-water mark, since capture clocks can move backwards
    qint64 timeline = 0;
    qint64 frameTime = 0;
    qint64 frameCount = 0;
    qint64 imageCount = 0;
    QByteArray lastFrame;
    bool started = false;
    bool completed = false;
};

PcapVideoJob::PcapVideoJob(QObject *parent)
    : QObject(parent), m_state(std::make_unique<State>()) {
}

PcapVideoJob::~PcapVideoJob() {
    auto &s = *m_state;
    if (s.reader)
        s.reader->requestInterruption();
    if (s.encoder.state() != QProcess::NotRunning) {
        s.encoder.disconnect(this);
        s.encoder.kill();
        s.encoder.waitForFinished();
    }
}

void PcapVideoJob::start(PcapVideoOptions options, std::optional<core::pcap::ReplaySession> capture) {
    auto &s = *m_state;
    if (s.started || s.completed)
        return;
    s.started = true;
    s.options = std::move(options);
    QTimer::singleShot(0, this, [this, capture = std::move(capture)]() mutable {
        begin(std::move(capture));
    });
}

void PcapVideoJob::begin(std::optional<core::pcap::ReplaySession> capture) {
    auto &s = *m_state;
    if (s.completed)
        return;
    auto &options = s.options;
    if (options.size == QSize())
        options.size = agent::kDefaultTerminalCaptureSize;
    if (options.size.width() < 320 || options.size.width() > 7680
        || options.size.height() < 200 || options.size.height() > 4320) {
        complete({{"error", tr("Width must be an integer from 320 to 7680 and height from 200 to 4320.")}});
        return;
    }
    if (options.stream < 1 || (options.maxIdleUsec && *options.maxIdleUsec < 1)) {
        complete({{"error", tr("Stream must be a positive index and maximum idle time must be positive.")}});
        return;
    }

    auto &themes = ui::themes::TerminalThemeManager::instance();
    if (options.themeId.isEmpty())
        options.themeId = themes.defaultThemeId();
    if (!themes.hasTheme(options.themeId)) {
        complete({{"error", tr("Unknown terminal theme: %1. Use list_themes to discover theme IDs.").arg(options.themeId)}});
        return;
    }
    s.theme = themes.resolvedTheme(options.themeId);

    s.ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    if (s.ffmpeg.isEmpty()) {
        complete({{"error", tr("Video rendering requires FFmpeg on PATH.")}});
        return;
    }
    auto output = std::make_unique<core::VideoOutput>();
    const QString outputError = output->prepare(options.path);
    if (!outputError.isEmpty()) {
        complete({{"error", tr("Video output %1: %2").arg(options.path, outputError)}});
        return;
    }
    const auto sourcePath = QFileInfo(options.pcapPath).canonicalFilePath();
    if (!sourcePath.isEmpty() && QFileInfo(sourcePath) == QFileInfo(output->path())) {
        output.reset();
        complete({{"error", tr("Video output %1 refers to the source capture. Choose another destination.").arg(options.path)}});
        return;
    }
    s.output = std::move(output);

    if (capture) {
        renderCapture(std::move(*capture));
        return;
    }

    auto loaded = std::make_shared<LoadedCapture>();
    auto *reader = QThread::create([loaded, path = options.pcapPath, stream = options.stream] {
        using Loader = core::pcap::PcapReplayLoader;
        if (stream == 1) {
            Loader::loadFile(path, &loaded->session, &loaded->error);
        } else {
            QVector<core::pcap::ReplaySession> sessions;
            if (Loader::loadAllFile(path, &sessions, &loaded->error)) {
                if (stream <= sessions.size())
                    loaded->session = std::move(sessions[stream - 1]);
                else
                    loaded->error = tr("Stream %1 does not exist. Found %2 replayable streams.")
                                        .arg(stream).arg(sessions.size());
            }
        }
    });
    s.reader = reader;
    connect(reader, &QThread::finished, this, [this, loaded] {
        auto &s = *m_state;
        s.reader.clear();
        if (s.completed)
            return;
        if (!loaded->error.isEmpty()) {
            complete({{"error", captureError(s.options.pcapPath, loaded->error)}});
            return;
        }
        renderCapture(std::move(loaded->session));
    });
    connect(reader, &QThread::finished, reader, &QObject::deleteLater);
    reader->start();
}

void PcapVideoJob::renderCapture(core::pcap::ReplaySession capture) {
    auto &s = *m_state;
    if (capture.records.isEmpty()) {
        complete({{"error", captureError(s.options.pcapPath, tr("No replayable TN5250 records."))}});
        return;
    }
    s.capture = std::move(capture);
    s.lastCaptureTime = s.capture.records.first().timestampUsec;

    s.work = std::make_unique<QTemporaryDir>();
    if (!s.work->isValid()) {
        complete({{"error", tr("Cannot stage video frames: %1").arg(s.work->errorString())}});
        return;
    }
    s.manifest.setFileName(s.work->filePath(QStringLiteral("timeline.ffconcat")));
    const QByteArray header = "ffconcat version 1.0\n";
    if (!s.manifest.open(QIODevice::WriteOnly) || s.manifest.write(header) != header.size()) {
        complete({{"error", tr("Cannot write the video timeline: %1").arg(s.manifest.errorString())}});
        return;
    }

    s.display = std::make_unique<ui::widgets::Q5250ScreenWidget>();
    s.decoder = std::make_unique<tn5250::client::DecoderAdapter>();
    s.handler = std::make_unique<TN5250CommandHandler>();
    if (const auto *device = tn5250::devices::findSupportedDevice(s.capture.deviceType))
        s.display->setScreenSize(device->lines, device->columns);
    const auto codePage = core::CodePage::isKnownId(s.capture.codePage)
        ? static_cast<core::CodePage::ID>(s.capture.codePage) : core::CodePage::ID::CP037;
    s.display->setCodePage(codePage);
    s.display->setReadOnly(true);
    s.display->applyTerminalTheme(s.theme);
    s.display->setCursorBlinkRate(0);
    s.style.emplace(s.theme);
    s.handler->setDisplayWidget(s.display.get());
    s.handler->setCodePage(codePage);
    s.handler->setReplayMode({});
    s.handler->setUnattended(true);
    s.handler->setPcCommandPolicy(session::PcCommandPolicy::Deny);
    s.handler->connectDecoder(s.decoder.get());

    const QPointer<PcapVideoJob> guard(this);
    emit progress(1);
    if (guard && !s.completed)
        QTimer::singleShot(0, this, &PcapVideoJob::renderNext);
}

void PcapVideoJob::renderNext() {
    auto &s = *m_state;
    if (s.completed)
        return;
    QElapsedTimer batch;
    batch.start();
    do {
        const auto &record = s.capture.records[s.processed];
        const qint64 time = qMax(s.lastCaptureTime, record.timestampUsec);
        qint64 delta;
        if (qSubOverflow(time, s.lastCaptureTime, &delta))
            delta = std::numeric_limits<qint64>::max();
        s.lastCaptureTime = time;
        if (s.options.maxIdleUsec)
            delta = qMin(delta, *s.options.maxIdleUsec);
        if (delta > std::numeric_limits<qint64>::max() - finalFrameHold - s.timeline) {
            complete({{"error", captureError(s.options.pcapPath, tr("The video timeline is too long."))}});
            return;
        }
        s.timeline += delta;
        // WebM stores millisecond presentation times. Combine records that
        // fall in the same container tick before producing their frame.
        const qint64 frameTime = s.options.format == core::VideoFormat::WebM
            ? ((s.timeline + 500) / 1000) * 1000 : s.timeline;
        if (frameTime > s.frameTime) {
            if (!storeFrame(frameTime - s.frameTime))
                return;
            s.frameTime = frameTime;
        }
        s.decoder->parseData(record.data);
        ++s.processed;
    } while (s.processed < s.capture.records.size() && batch.elapsed() < 10);

    const QPointer<PcapVideoJob> guard(this);
    emit progress(1 + static_cast<int>(s.processed * 69 / s.capture.records.size()));
    if (!guard || s.completed)
        return;
    if (s.processed < s.capture.records.size()) {
        QTimer::singleShot(0, this, &PcapVideoJob::renderNext);
    } else if (storeFrame(finalFrameHold) && writeFrameReference(s.lastFrame, 0)) {
        encode();
    }
}

bool PcapVideoJob::storeFrame(qint64 duration) {
    auto &s = *m_state;
    if (duration > maxHoldReferences * maxSampleHold) {
        complete({{"error", captureError(s.options.pcapPath,
            tr("A pause is too long to represent as video. Set a shorter maximum idle duration."))}});
        return false;
    }
    s.lastFrame = "frame-" + QByteArray::number(s.imageCount++) + ".png";
    const auto footer = replayFooter(*s.display, s.capture);
    const auto frame = s.display->compositeScreenImage(s.options.size, *s.style, &footer);
    QImageWriter writer(s.work->filePath(QString::fromLatin1(s.lastFrame)), "png");
    if (frame.isNull() || !writer.write(frame)) {
        complete({{"error", tr("Cannot stage an offline video frame: %1").arg(writer.errorString())}});
        return false;
    }
    do {
        const qint64 hold = qMin(duration, maxSampleHold);
        if (!writeFrameReference(s.lastFrame, hold))
            return false;
        duration -= hold;
    } while (duration > 0);
    return true;
}

bool PcapVideoJob::writeFrameReference(const QByteArray &name, qint64 duration) {
    auto &s = *m_state;
    // The manifest refers only to the generated images in its own directory.
    // Microsecond units avoid the image demuxer's usual 25 fps rounding.
    QByteArray entry = "file " + name + "\noption framerate 1000000\n";
    if (duration > 0) {
        entry += "duration " + QByteArray::number(duration / usecPerSecond) + '.'
            + QByteArray::number(duration % usecPerSecond).rightJustified(6, '0') + '\n';
    }
    if (s.manifest.write(entry) == entry.size()) {
        ++s.frameCount;
        return true;
    }
    complete({{"error", tr("Cannot write the video timeline: %1").arg(s.manifest.errorString())}});
    return false;
}

void PcapVideoJob::encode() {
    auto &s = *m_state;
    if (!s.manifest.flush()) {
        complete({{"error", tr("Cannot finalize the video timeline: %1").arg(s.manifest.errorString())}});
        return;
    }
    s.manifest.close();
    s.handler.reset();
    s.decoder.reset();
    s.display.reset();

    auto &encoder = s.encoder;
    encoder.setWorkingDirectory(s.work->path());
    connect(&encoder, &QProcess::readyReadStandardError, this, [this] {
        auto &s = *m_state;
        s.encoderError += s.encoder.readAllStandardError();
        if (s.encoderError.size() > 4096)
            s.encoderError = s.encoderError.last(4096);
    });
    connect(&encoder, &QProcess::readyReadStandardOutput, this, [this] {
        auto &s = *m_state;
        while (s.encoder.canReadLine()) {
            const QByteArray line = s.encoder.readLine();
            if (line.startsWith("frame=")) {
                const qint64 frames = line.sliced(6).trimmed().toLongLong();
                const QPointer<PcapVideoJob> guard(this);
                emit progress(70 + static_cast<int>(29 * qBound<qint64>(0, frames, s.frameCount) / s.frameCount));
                if (!guard || s.completed)
                    return;
            }
        }
    });
    connect(&encoder, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            complete({{"error", tr("Could not start FFmpeg: %1").arg(m_state->encoder.errorString())}});
    });
    connect(&encoder, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus exitStatus) {
        auto &s = *m_state;
        if (s.completed)
            return;
        if (exitStatus != QProcess::NormalExit || exitCode || QFileInfo(s.output->temporaryPath()).size() == 0) {
            const QString error = QString::fromLocal8Bit(s.encoderError).trimmed();
            complete({{"error", error.isEmpty() ? tr("FFmpeg did not finish writing the video.") : error}});
            return;
        }
        const QString outputError = s.output->publish();
        if (!outputError.isEmpty()) {
            complete({{"error", tr("Video output %1: %2").arg(s.options.path, outputError)}});
            return;
        }
        complete({{"path", s.output->path()}, {"duration_ms", (s.frameTime + finalFrameHold) / 1000.0},
                  {"frames", s.frameCount}, {"records_rendered", s.processed},
                  {"warnings", replayWarnings(s.capture)}, {"theme", s.options.themeId}});
    });

    QStringList args{"-hide_banner", "-loglevel", "error", "-nostats", "-nostdin", "-y", "-xerror",
        "-progress", "pipe:1", "-f", "concat", "-safe", "0", "-protocol_whitelist", "file",
        "-i", "timeline.ffconcat", "-fps_mode", "passthrough", "-enc_time_base", "1:1000000"};
    if (s.options.format == core::VideoFormat::Mp4)
        args << "-x264-params" << "fps=15/1" << "-video_track_timescale" << "1000000";
    args << core::VideoOutput::encodingArguments(s.options.format, s.options.size)
         << s.output->temporaryPath();
    encoder.start(s.ffmpeg, args);
}

void PcapVideoJob::cancel() {
    complete({{"error", tr("Rendering cancelled.")}, {"cancelled", true}});
}

void PcapVideoJob::complete(const QJsonObject &result) {
    auto &s = *m_state;
    if (s.completed)
        return;
    s.completed = true;
    if (s.reader)
        s.reader->requestInterruption();
    if (s.encoder.state() != QProcess::NotRunning) {
        s.encoder.kill();
        s.encoder.waitForFinished();
    }
    s.manifest.close();
    s.work.reset();
    s.output.reset();
    s.capture.records.clear();
    const QPointer<PcapVideoJob> guard(this);
    if (!result.contains("error"))
        emit progress(100);
    if (guard)
        emit finished(result);
}

} // namespace ui::rendering
