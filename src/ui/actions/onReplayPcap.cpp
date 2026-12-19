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
#include "logger/logger.h"
#include "mcp/McpServer.h"
#include "network/tn5250_qt/devices/devices.h"
#include "agent/tool_definitions.h"
#include "ui/rendering/pcap_video_job.h"
#include "ui/themes/terminal_theme_manager.h"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QSpinBox>
#include <QStatusBar>
#include <QThread>
#include <memory>

namespace {

session::SessionConfig replayConfig(const QString &path, core::pcap::ReplaySession replay,
                                   int codePageOverride = 0, QSize geometryOverride = {}) {
    const QFileInfo file(path);
    session::SessionConfig config;
    config.setName(file.fileName());
    config.setHostname(file.fileName()); // Display-only in replay.
    config.setReplayPcapFile(file.absoluteFilePath());
    const int page = codePageOverride ? codePageOverride : replay.codePage;
    if (core::CodePage::isKnownId(page))
        config.setCodePage(static_cast<core::CodePage::ID>(page));

    QSize size = geometryOverride;
    config.setReplayGeometryOverride(size.isValid());
    if (!replay.deviceType.isEmpty()) {
        config.setDeviceType(replay.deviceType);
        if (!size.isValid()) {
            if (const auto *device = tn5250::devices::findSupportedDevice(replay.deviceType))
                size = QSize(device->columns, device->lines);
        }
    }
    if (size.isValid()) {
        config.setScreenRows(size.height());
        config.setScreenCols(size.width());
    }
    config.setSelectedReplay(std::move(replay));
    return config;
}

struct PendingCapture {
    QVector<core::pcap::ReplaySession> streams;
    QString error;
};

} // namespace

void MainWindow::onReplayPcap() {
    choosePcap(tr("Replay Session from PCAP"), false);
}

void MainWindow::onRenderPcapVideo() {
    choosePcap(tr("Render PCAP to Video"), true);
}

void MainWindow::choosePcap(const QString &title, bool renderVideo) {
    if (m_replayDialog || m_replayReader)
        return;

    auto *picker = new QFileDialog(this, title,
        QString(), "Capture files (*.pcap *.pcapng *.cap);;All files (*)");
    picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->setFileMode(QFileDialog::ExistingFile);
    m_replayDialog = picker;
    connect(picker, &QDialog::finished, this, [this, picker, renderVideo](int result) {
        if (m_replayDialog != picker)
            return;
        m_replayDialog.clear();
        if (result == QDialog::Accepted && !picker->selectedFiles().isEmpty())
            loadPcapReplay(picker->selectedFiles().first(), true, renderVideo);
    });
    static_cast<QDialog *>(picker)->open();
}

void MainWindow::loadPcapReplay(const QString &path, bool chooseStream, bool renderVideo) {
    auto capture = std::make_shared<PendingCapture>();
    auto *reader = QThread::create([capture, path, chooseStream] {
        if (chooseStream) {
            core::pcap::PcapReplayLoader::loadAllFile(path, &capture->streams, &capture->error);
        } else {
            core::pcap::ReplaySession selected;
            if (core::pcap::PcapReplayLoader::loadFile(path, &selected, &capture->error))
                capture->streams.append(std::move(selected));
        }
    });
    m_replayReader = reader;
    if (renderVideo) {
        auto *progress = new QProgressDialog(tr("Reading capture…"), tr("Cancel"), 0, 0, this);
        progress->setWindowTitle(tr("Render PCAP to Video"));
        progress->setAttribute(Qt::WA_DeleteOnClose);
        progress->setMinimumDuration(0);
        m_replayDialog = progress;
        connect(progress, &QProgressDialog::canceled, this, [this, progress] {
            if (m_replayDialog == progress)
                cancelPcapReplayLoad();
        });
        progress->show();
    } else {
        statusBar()->showMessage("Reading capture…");
    }
    connect(reader, &QThread::finished, this, [this, capture, path, chooseStream, renderVideo, reader = QPointer<QThread>(reader)] {
        if (!reader || m_replayReader != reader)
            return;
        m_replayReader.clear();
        if (renderVideo && m_replayDialog) {
            const auto progress = m_replayDialog;
            m_replayDialog.clear();
            progress->close();
        } else {
            statusBar()->clearMessage();
        }
        if (capture->streams.isEmpty()) {
            if (m_headless) {
                logger::Logger::instance()->error(capture->error);
                qWarning().noquote() << capture->error;
                return;
            }
            auto *warning = new QMessageBox(QMessageBox::Warning,
                renderVideo ? tr("Render PCAP to Video") : tr("Replay Session from PCAP"),
                tr("%1: %2").arg(path, capture->error), QMessageBox::Ok, this);
            warning->setAttribute(Qt::WA_DeleteOnClose);
            warning->setTextFormat(Qt::PlainText);
            m_replayDialog = warning;
            warning->open();
            return;
        }
        if (renderVideo) {
            configurePcapVideo(path, std::move(capture->streams));
            return;
        }
        if (!chooseStream) {
            const auto config = replayConfig(path, std::move(capture->streams.first()));
            if (m_headless)
                m_mcpServer->openSession(config);
            else
                connectToServer(config);
            return;
        }

        auto *dialog = new QDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowTitle("Replay Session from PCAP");
        m_replayDialog = dialog;
        auto *form = new QFormLayout(dialog);
        auto *streams = new QComboBox(dialog);
        streams->setObjectName("replayStream");
        streams->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        for (const auto &stream : capture->streams) {
            streams->addItem(QStringLiteral("%1 → %2 · %3 records")
                                 .arg(stream.serverEndpoint, stream.clientEndpoint)
                                 .arg(stream.records.size()));
        }
        form->addRow("&Stream", streams);

        auto *metadata = new QLabel(dialog);
        metadata->setTextFormat(Qt::PlainText);
        form->addRow("Detected settings", metadata);

        auto *codePage = new QComboBox(dialog);
        codePage->setObjectName("replayCodePage");
        for (const auto id : core::CodePage::supportedCodePages())
            codePage->addItem(core::CodePage::codepageName(id), static_cast<int>(id));
        form->addRow("&Code page", codePage);

        auto *geometry = new QComboBox(dialog);
        geometry->setObjectName("replayGeometry");
        geometry->addItem("Follow capture", QSize());
        geometry->addItem("24 × 80", QSize(80, 24));
        geometry->addItem("27 × 132", QSize(132, 27));
        form->addRow("Screen si&ze", geometry);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
        buttons->button(QDialogButtonBox::Ok)->setText("Replay");
        form->addRow(buttons);
        connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);

        auto showDetected = [capture, metadata, codePage, geometry](int index) {
            const auto &stream = capture->streams[index];
            metadata->setText(QStringLiteral("%1 · %2")
                .arg(stream.deviceType.isEmpty() ? QStringLiteral("Unknown device") : stream.deviceType,
                     stream.codePage ? QStringLiteral("CP %1").arg(stream.codePage)
                                     : QStringLiteral("Unknown code page")));
            int page = codePage->findData(stream.codePage);
            if (page < 0)
                page = codePage->findData(static_cast<int>(core::CodePage::ID::CP037));
            codePage->setCurrentIndex(page);
            geometry->setCurrentIndex(0);
        };
        connect(streams, &QComboBox::currentIndexChanged, dialog, showDetected);
        showDetected(0);
        connect(dialog, &QDialog::finished, this, [this, dialog, streams, codePage, geometry, capture, path](int result) {
            if (m_replayDialog != dialog)
                return;
            m_replayDialog.clear();
            if (result != QDialog::Accepted)
                return;

            auto &selected = capture->streams[streams->currentIndex()];
            connectToServer(replayConfig(path, std::move(selected), codePage->currentData().toInt(),
                                         geometry->currentData().toSize()));
        });
        dialog->open();
    });
    connect(reader, &QThread::finished, reader, &QObject::deleteLater);
    reader->start();
}

void MainWindow::configurePcapVideo(const QString &path, QVector<core::pcap::ReplaySession> captures) {
    auto *dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Render PCAP to Video"));
    m_replayDialog = dialog;
    auto *form = new QFormLayout(dialog);

    auto *streams = new QComboBox(dialog);
    streams->setObjectName("pcapVideoStream");
    for (const auto &stream : captures) {
        streams->addItem(tr("%1 → %2 · %3 records")
                             .arg(stream.serverEndpoint, stream.clientEndpoint)
                             .arg(stream.records.size()));
    }
    form->addRow(tr("&Stream"), streams);

    auto *formats = new QComboBox(dialog);
    formats->addItem(tr("MP4 video"), QStringLiteral("mp4"));
    formats->addItem(tr("WebM video"), QStringLiteral("webm"));
    form->addRow(tr("Video &format"), formats);
    const QFileInfo pcap(path);
    const QString suggested = pcap.absolutePath() + "/" + pcap.completeBaseName();
    auto *destination = new QLineEdit(suggested + ".mp4", dialog);
    auto *pathRow = new QHBoxLayout;
    pathRow->addWidget(destination);
    auto *browse = new QPushButton(tr("&Browse…"), dialog);
    pathRow->addWidget(browse);
    form->addRow(tr("&Output file"), pathRow);
    connect(browse, &QPushButton::clicked, dialog, [dialog, destination, formats] {
        const QString suffix = formats->currentData().toString();
        QString selected = QFileDialog::getSaveFileName(
            dialog, tr("Save Rendered Video"), destination->text(),
            tr("Video files (*.%1)").arg(suffix), nullptr,
            QFileDialog::DontUseNativeDialog | QFileDialog::DontConfirmOverwrite);
        if (!selected.isEmpty()) {
            if (QFileInfo(selected).suffix().isEmpty())
                selected += "." + suffix;
            destination->setText(selected);
        }
    });
    connect(formats, &QComboBox::currentIndexChanged, dialog, [destination, formats, suggested] {
        const auto current = destination->text();
        if (current == suggested + ".mp4" || current == suggested + ".webm")
            destination->setText(suggested + "." + formats->currentData().toString());
    });

    auto *width = new QSpinBox(dialog);
    width->setRange(320, 7680);
    width->setValue(agent::kDefaultTerminalCaptureSize.width());
    form->addRow(tr("&Width (pixels)"), width);
    auto *height = new QSpinBox(dialog);
    height->setRange(200, 4320);
    height->setValue(agent::kDefaultTerminalCaptureSize.height());
    form->addRow(tr("&Height (pixels)"), height);

    auto *theme = new QComboBox(dialog);
    auto *themeManager = &ui::themes::TerminalThemeManager::instance();
    const auto refreshThemes = [theme, themeManager] {
        const auto selected = theme->currentData();
        theme->clear();
        for (const auto &id : themeManager->availableThemes())
            theme->addItem(themeManager->theme(id).displayName, id);
        const int index = theme->findData(selected);
        theme->setCurrentIndex(index >= 0 ? index : theme->findData(themeManager->defaultThemeId()));
    };
    refreshThemes();
    connect(themeManager, &ui::themes::TerminalThemeManager::themeRegistered, theme, refreshThemes);
    connect(themeManager, &ui::themes::TerminalThemeManager::themeRemoved, theme, refreshThemes);
    form->addRow(tr("Terminal &theme"), theme);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
    auto *render = buttons->button(QDialogButtonBox::Ok);
    render->setText(tr("Render"));
    connect(destination, &QLineEdit::textChanged, dialog, [render](const QString &text) {
        render->setEnabled(!text.trimmed().isEmpty());
    });
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, dialog, [dialog, destination] {
        const QFileInfo target(destination->text());
        if (target.isFile() || target.isSymLink()) {
            const QString canonical = target.canonicalFilePath();
            const QString finalPath = canonical.isEmpty() ? target.absoluteFilePath() : canonical;
            QMessageBox confirm(QMessageBox::Question, tr("Replace Video"),
                                tr("A file already exists at %1. Replace it?")
                                    .arg(QDir::toNativeSeparators(finalPath)),
                                QMessageBox::Yes | QMessageBox::No, dialog);
            confirm.setTextFormat(Qt::PlainText);
            confirm.setDefaultButton(QMessageBox::No);
            if (confirm.exec() != QMessageBox::Yes)
                return;
        }
        dialog->accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, this,
            [this, dialog, captures = std::move(captures), path,
             streams, formats, destination, width, height, theme](int result) mutable {
        if (m_replayDialog != dialog)
            return;
        m_replayDialog.clear();
        if (result != QDialog::Accepted)
            return;

        ui::rendering::PcapVideoOptions options;
        options.pcapPath = path;
        options.path = destination->text();
        options.size = QSize(width->value(), height->value());
        options.format = formats->currentData().toString() == "mp4" ? core::VideoFormat::Mp4 : core::VideoFormat::WebM;
        options.stream = streams->currentIndex() + 1;
        options.themeId = theme->currentData().toString();

        auto *progress = new QProgressDialog(tr("Rendering video…"), tr("Cancel"), 0, 100, this);
        progress->setWindowTitle(tr("Render PCAP to Video"));
        progress->setWindowModality(Qt::NonModal);
        progress->setAutoClose(false);
        progress->setMinimumDuration(0);
        progress->setValue(0);
        m_replayDialog = progress;
        auto *job = new ui::rendering::PcapVideoJob(progress);
        connect(progress, &QProgressDialog::canceled, job, &ui::rendering::PcapVideoJob::cancel);
        connect(job, &ui::rendering::PcapVideoJob::progress, progress, &QProgressDialog::setValue);
        connect(job, &ui::rendering::PcapVideoJob::finished, this, [this, progress, path = options.path](const QJsonObject &video) {
            if (m_replayDialog == progress)
                m_replayDialog.clear();
            progress->hide();
            progress->deleteLater();
            if (video.value("cancelled").toBool())
                return;
            const QString error = video.value("error").toString();
            if (!error.isEmpty()) {
                showRecordingError(tr("Render PCAP to Video"), path, error);
            } else {
                QString message = tr("Video saved to: %1").arg(video.value("path").toString());
                const auto warnings = video.value("warnings").toArray();
                for (const auto &warning : warnings)
                    message += " " + warning.toString();
                statusBar()->showMessage(message, 15000);
            }
        });
        progress->show();
        const int streamIndex = options.stream - 1;
        job->start(std::move(options), std::move(captures[streamIndex]));
    });
    dialog->open();
}

void MainWindow::startPcapReplay(const QString &path) {
    if (!m_replayDialog && !m_replayReader)
        loadPcapReplay(path, false);
}

void MainWindow::cancelPcapReplayLoad() {
    if (m_replayDialog) {
        const auto dialog = m_replayDialog;
        m_replayDialog.clear();
        dialog->reject();
    }
    if (m_replayReader) {
        m_replayReader->disconnect(this);
        m_replayReader->requestInterruption();
        m_replayReader.clear();
        statusBar()->clearMessage();
    }
}
