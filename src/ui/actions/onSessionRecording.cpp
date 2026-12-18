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

#include "../main_window.h"
#include "agent/tool_definitions.h"
#include "logger/logger.h"

#include <QFileDialog>
#include <QMessageBox>
#include <QPainter>

QJsonObject MainWindow::runPcapTool(Session *session, const QString &name, const QJsonObject &args) {
    if (!session->worker || !session->thread || !session->thread->isRunning())
        return {{"error", "PCAP recording requires a live display session."}};

    auto *worker = session->worker;
    QJsonObject result;
    const QString path = args.value("path").toString();
    QMetaObject::invokeMethod(worker, [&] {
        if (name == agent::kToolStartPcap)
            result = worker->startPcapRecording(path);
        else if (name == agent::kToolStopPcap)
            result = worker->stopPcapRecording();
        else
            result = worker->pcapStatus();
    }, Qt::BlockingQueuedConnection);
    if (result.isEmpty())
        return {{"error", "The session worker is unavailable."}};
    if (!result.contains("error")) {
        session->pcapRecording = result.value("recording").toBool();
        updateRecordingIndicator(session);
    }
    return result;
}

void MainWindow::updateRecordingIndicator(Session *session) {
    const int index = m_sessions.indexOf(session);
    if (index < 0 || !session->displayWidget)
        return;
    auto *bar = m_tabWidget->tabBar();
    auto data = bar->tabData(index).toMap();
    data["recording"] = session->pcapRecording
        || (session->videoRecorder && session->videoRecorder->active());
    bar->setTabData(index, data);
    bar->update();
    if (index == m_activeIndex)
        syncSessionActions(session);
}

void MainWindow::showRecordingError(const QString &title, const QString &path, const QString &error) {
    const QString message = tr("Could not save the recording:\n%1\n\n%2").arg(path, error);
    logger::Logger::instance()->error(message);
    if (m_headless)
        return;
    auto *warning = new QMessageBox(QMessageBox::Warning, title, message, QMessageBox::Ok, this);
    warning->setTextFormat(Qt::PlainText);
    warning->setAttribute(Qt::WA_DeleteOnClose);
    warning->open();
}

void MainWindow::onTogglePcapRecording() {
    auto *session = m_sessions.value(m_activeIndex, nullptr);
    if (!session || !session->displayWidget)
        return;
    syncSessionActions(session);
    QPointer display(session->displayWidget);
    if (session->pcapRecording) {
        display->recordingTool(agent::kToolStopPcap, {});
        return;
    }

    QFileDialog dialog(this, tr("Record Session to PCAP"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setOption(QFileDialog::DontUseNativeDialog);
    dialog.setNameFilter(tr("PCAP captures (*.pcap)"));
    dialog.setDefaultSuffix("pcap");
    dialog.setLabelText(QFileDialog::FileName,
        tr("Path for the plaintext capture, including credentials and typed passwords"));
    if (dialog.exec() != QDialog::Accepted || !display)
        return;
    const QString path = dialog.selectedFiles().value(0);
    const auto result = display->recordingTool(agent::kToolStartPcap, {{"path", path}});
    if (result.contains("error"))
        showRecordingError(tr("PCAP Recording"), path, result.value("error").toString());
}

QJsonObject MainWindow::runVideoTool(Session *session, const QString &name, const QJsonObject &args) {
    auto *recorder = session->videoRecorder;
    if (!recorder)
        return {{"error", "Video recording requires a display session."}};
    if (name == agent::kToolVideoStatus)
        return recorder->status();
    if (name == agent::kToolStopVideo)
        return recorder->stop();
    using State = tn5250::client::TN5250Client::ConnectionState;
    if (!session->connectionStatus || session->connectionStatus->state() != State::Connected)
        return {{"error", "Video recording requires a connected display or replay session."}};

    using Format = core::VideoRecorder::Format;
    const QString formatName = args.value("format").toString().toLower();
    if (formatName != "mp4" && formatName != "webm")
        return {{"error", "Invalid format. Choose mp4 or webm."}};
    const Format format = formatName == "mp4" ? Format::Mp4 : Format::WebM;
    auto *display = session->displayWidget;
    const QSize available = display->size().expandedTo(QSize(320, 200)).boundedTo(QSize(7680, 4320));
    const QSize defaults = m_headless ? agent::kDefaultTerminalCaptureSize
                                     : QSize(available.width() & ~1, available.height() & ~1);
    const QSize frameSize = agent::terminalCaptureSize(args, defaults);
    if (!frameSize.isValid())
        return {{"error", "Width must be an integer from 320 to 7680 and height from 200 to 4320."}};
    const auto result = recorder->start(args.value("path").toString(), format, frameSize,
                                       [this, session, frameSize] { return renderVideoFrame(session, frameSize); });
    updateRecordingIndicator(session);
    return result;
}

QImage MainWindow::renderVideoFrame(const Session *session, QSize size) {
    auto *status = session->kbdStateLabel;
    QFont font = status->font();
    font.setPixelSize(qBound(10, size.height() / 36, 64));
    const QFontMetrics metrics(font);
    const int footerHeight = metrics.height() + 6;
    const auto screen = session->displayWidget->compositeScreenImage(
        {size.width(), size.height() - footerHeight});
    if (screen.isNull())
        return {};
    QImage frame(size, QImage::Format_ARGB32);
    if (frame.isNull())
        return frame;
    frame.fill(status->palette().color(QPalette::Window));
    QPainter painter(&frame);
    painter.drawImage(0, 0, screen);
    painter.setFont(font);
    painter.setPen(status->palette().color(QPalette::WindowText));

    const QString position = session->coordinatesLabel->text();
    const QStringList indicators{session->systemNameLabel->text(), session->deviceNameLabel->text(),
                                session->codePageLabel->text(), status->text()};
    QStringList visible;
    for (const auto &indicator : indicators)
        if (!indicator.isEmpty())
            visible.append(indicator);
    const int positionWidth = metrics.horizontalAdvance(position);
    const QRect left(5, screen.height(), size.width() - positionWidth - 16, footerHeight);
    painter.drawText(left, Qt::AlignVCenter,
                     metrics.elidedText(visible.join(QStringLiteral("   ")), Qt::ElideRight, left.width()));
    const QRect right(size.width() - positionWidth - 5, screen.height(), positionWidth, footerHeight);
    painter.drawText(right, Qt::AlignVCenter | Qt::AlignRight, position);
    return frame;
}

void MainWindow::onToggleVideoRecording() {
    auto *session = m_sessions.value(m_activeIndex, nullptr);
    if (!session || !session->displayWidget || !session->videoRecorder)
        return;
    syncSessionActions(session);
    QPointer display(session->displayWidget);
    if (session->videoRecorder->active()) {
        display->recordingTool(agent::kToolStopVideo, {});
        return;
    }

    QFileDialog dialog(this, tr("Record Session to Video"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setOption(QFileDialog::DontUseNativeDialog);
    const QString mp4 = tr("MP4 video (*.mp4)");
    const QString webm = tr("WebM video (*.webm)");
    dialog.setNameFilters({mp4, webm});
    dialog.setDefaultSuffix("mp4");
    connect(&dialog, &QFileDialog::filterSelected, &dialog, [&dialog, webm](const QString &filter) {
        dialog.setDefaultSuffix(filter == webm ? "webm" : "mp4");
    });
    if (dialog.exec() != QDialog::Accepted || !display)
        return;
    const QString path = dialog.selectedFiles().value(0);
    const QString format = dialog.selectedNameFilter() == webm ? "webm" : "mp4";
    const auto result = display->recordingTool(agent::kToolStartVideo, {{"path", path}, {"format", format}});
    if (result.contains("error"))
        showRecordingError(tr("Video Recording"), path, result.value("error").toString());
}
