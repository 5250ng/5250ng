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
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QStatusBar>
#include <QThread>
#include <QMessageBox>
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
    if (m_replayDialog || m_replayReader)
        return;

    auto *picker = new QFileDialog(this, "Replay Session from PCAP",
        QString(), "Capture files (*.pcap *.pcapng *.cap);;All files (*)");
    picker->setAttribute(Qt::WA_DeleteOnClose);
    picker->setFileMode(QFileDialog::ExistingFile);
    m_replayDialog = picker;
    connect(picker, &QDialog::finished, this, [this, picker](int result) {
        if (m_replayDialog != picker)
            return;
        m_replayDialog.clear();
        if (result == QDialog::Accepted && !picker->selectedFiles().isEmpty())
            loadPcapReplay(picker->selectedFiles().first(), true);
    });
    static_cast<QDialog *>(picker)->open();
}

void MainWindow::loadPcapReplay(const QString &path, bool chooseStream) {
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
    statusBar()->showMessage("Reading capture…");
    connect(reader, &QThread::finished, this, [this, capture, path, chooseStream, reader = QPointer<QThread>(reader)] {
        if (!reader || m_replayReader != reader)
            return;
        m_replayReader.clear();
        statusBar()->clearMessage();
        if (capture->streams.isEmpty()) {
            if (m_headless) {
                logger::Logger::instance()->error(capture->error);
                qWarning().noquote() << capture->error;
                return;
            }
            auto *warning = new QMessageBox(QMessageBox::Warning, "Replay Session from PCAP",
                capture->error, QMessageBox::Ok, this);
            warning->setAttribute(Qt::WA_DeleteOnClose);
            warning->setTextFormat(Qt::PlainText);
            m_replayDialog = warning;
            warning->open();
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
