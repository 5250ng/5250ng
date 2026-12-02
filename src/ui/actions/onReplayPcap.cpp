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
#include <QtUiStyle/StyledMessageBox.h>
#include <memory>

namespace {

session::SessionConfig replayConfig(const QString &path) {
    const QFileInfo file(path);
    session::SessionConfig config;
    config.setName(file.fileName());
    config.setHostname(file.fileName()); // Display-only in replay.
    config.setReplayPcapFile(file.absoluteFilePath());
    return config;
}

struct PendingCapture {
    QVector<core::pcap::ReplaySession> streams;
    QString error;
};

} // namespace

void MainWindow::onReplayPcap() {
    const QString path = QFileDialog::getOpenFileName(this, "Replay Session from PCAP",
        QString(), "Capture files (*.pcap *.pcapng *.cap);;All files (*)");
    if (path.isEmpty())
        return;

    auto capture = std::make_shared<PendingCapture>();
    auto *reader = QThread::create([capture, path] {
        core::pcap::PcapReplayLoader::loadAllFile(path, &capture->streams, &capture->error);
    });
    statusBar()->showMessage("Reading capture…");
    connect(reader, &QThread::finished, this, [this, capture, path] {
        statusBar()->clearMessage();
        if (capture->streams.isEmpty()) {
            qt_ui_style::StyledMessageBox::warning(this, "Replay Session from PCAP", capture->error);
            return;
        }

        QDialog dialog(this);
        dialog.setWindowTitle("Replay Session from PCAP");
        auto *form = new QFormLayout(&dialog);
        auto *streams = new QComboBox(&dialog);
        streams->setObjectName("replayStream");
        streams->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        for (const auto &stream : capture->streams) {
            streams->addItem(QStringLiteral("%1 → %2 · %3 records")
                                 .arg(stream.serverEndpoint, stream.clientEndpoint)
                                 .arg(stream.records.size()));
        }
        form->addRow("&Stream", streams);

        auto *metadata = new QLabel(&dialog);
        metadata->setTextFormat(Qt::PlainText);
        form->addRow("Detected settings", metadata);

        auto *codePage = new QComboBox(&dialog);
        codePage->setObjectName("replayCodePage");
        for (const auto id : core::CodePage::supportedCodePages())
            codePage->addItem(core::CodePage::codepageName(id), static_cast<int>(id));
        form->addRow("&Code page", codePage);

        auto *geometry = new QComboBox(&dialog);
        geometry->setObjectName("replayGeometry");
        geometry->addItem("Follow capture", QSize());
        geometry->addItem("24 × 80", QSize(80, 24));
        geometry->addItem("27 × 132", QSize(132, 27));
        form->addRow("Screen si&ze", geometry);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        buttons->button(QDialogButtonBox::Ok)->setText("Replay");
        form->addRow(buttons);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

        auto showDetected = [&](int index) {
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
        connect(streams, &QComboBox::currentIndexChanged, &dialog, showDetected);
        showDetected(0);
        if (dialog.exec() != QDialog::Accepted)
            return;

        auto config = replayConfig(path);
        auto &selected = capture->streams[streams->currentIndex()];
        config.setCodePage(static_cast<core::CodePage::ID>(codePage->currentData().toInt()));
        QSize size = geometry->currentData().toSize();
        config.setReplayGeometryOverride(size.isValid());
        if (!selected.deviceType.isEmpty()) {
            config.setDeviceType(selected.deviceType);
            if (!size.isValid()) {
                if (const auto *device = tn5250::devices::findSupportedDevice(selected.deviceType))
                    size = QSize(device->columns, device->lines);
            }
        }
        if (size.isValid()) {
            config.setScreenRows(size.height());
            config.setScreenCols(size.width());
        }
        config.setSelectedReplay(std::move(selected));
        connectToServer(config);
    });
    connect(reader, &QThread::finished, reader, &QObject::deleteLater);
    reader->start();
}

void MainWindow::startPcapReplay(const QString &path) {
    connectToServer(replayConfig(path));
}
