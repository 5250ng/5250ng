// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "barcode_scan_dialog.h"
#include "core/barcode_input.h"
#include <QApplication>
#include <QCamera>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QLabel>
#include <QMediaCaptureSession>
#include <QMediaDevices>
#include <QPushButton>
#include <QSerialPort>
#include <QSerialPortInfo>
#include <QSettings>
#include <QVideoFrame>
#include <QVideoSink>
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#include <QPermissions>
#endif

namespace ui::widgets {
namespace {

class BarcodeDialog : public QDialog {
  public:
    explicit BarcodeDialog(QWidget *parent);
    BarcodeScan resultScan() const { return m_scan; }

  private:
    using Completion = Q5250ScreenWidget::ScanCompletion;
    void refreshDevices();
    void syncSource();
    void start();
    void stop();
    void acceptScan(const QString &text);

    QMediaDevices m_devices;
    QList<QCameraDevice> m_cameras;
    QList<QSerialPortInfo> m_ports;
    QCamera m_camera;
    QVideoSink m_sink;
    QMediaCaptureSession m_capture;
    QSerialPort m_serial;
    core::SerialBarcodeBuffer m_serialBuffer;
    QElapsedTimer m_frameTimer;
    QComboBox *m_source = nullptr;
    QComboBox *m_baud = nullptr;
    QComboBox *m_completion = nullptr;
    QLabel *m_preview = nullptr;
    QLabel *m_status = nullptr;
    QPushButton *m_start = nullptr;
    QPushButton *m_refresh = nullptr;
    BarcodeScan m_scan;
    bool m_scanning = false;
    quint64 m_attempt = 0;
};

BarcodeDialog::BarcodeDialog(QWidget *parent) : QDialog(parent) {
    setWindowTitle(tr("Scan Barcode"));
    auto *layout = new QFormLayout(this);
    m_source = new QComboBox(this);
    m_baud = new QComboBox(this);
    for (int rate : {9600, 19200, 38400, 57600, 115200})
        m_baud->addItem(QString::number(rate), rate);
    m_completion = new QComboBox(this);
    m_completion->addItem(tr("Stay in field"), int(Completion::Stay));
    m_completion->addItem(tr("Tab to next field"), int(Completion::Tab));
    m_completion->addItem(tr("Submit with Enter"), int(Completion::Enter));
    m_completion->setCurrentIndex(qMax(0, m_completion->findData(QSettings().value("Barcode/completion", int(Completion::Stay)))));
    layout->addRow(tr("&Device"), m_source);
    layout->addRow(tr("&Baud rate"), m_baud);
    layout->addRow(tr("&After scan"), m_completion);
    m_preview = new QLabel(this);
    m_preview->setAlignment(Qt::AlignCenter);
    m_preview->setMinimumSize(360, 240);
    layout->addRow(m_preview);
    m_status = new QLabel(this);
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    layout->addRow(m_status);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    m_start = buttons->addButton(tr("&Start scanning"), QDialogButtonBox::ActionRole);
    m_refresh = buttons->addButton(tr("Refresh devices"), QDialogButtonBox::ActionRole);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_refresh, &QPushButton::clicked, this, [this] { refreshDevices(); });
    connect(m_source, &QComboBox::currentIndexChanged, this, [this] { syncSource(); });
    connect(m_start, &QPushButton::clicked, this, [this] {
        if (m_scanning)
            stop();
        else
            start();
    });
    connect(this, &QDialog::finished, this, [this] { stop(); });
    connect(&m_devices, &QMediaDevices::videoInputsChanged, this, [this] {
        if (!m_scanning)
            refreshDevices();
    });

    m_capture.setCamera(&m_camera);
    m_capture.setVideoSink(&m_sink);
    connect(&m_camera, &QCamera::errorOccurred, this, [this](QCamera::Error, const QString &error) {
        stop();
        m_status->setText(error);
    });
    connect(&m_sink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
        if (!m_scanning || !m_camera.isActive() || !frame.isValid()
            || (m_frameTimer.isValid() && m_frameTimer.elapsed() < 150))
            return;
        m_frameTimer.start();
        auto image = frame.toImage();
        if (image.width() > 1280 || image.height() > 960)
            image = image.scaled(1280, 960, Qt::KeepAspectRatio, Qt::FastTransformation);
        m_preview->setPixmap(QPixmap::fromImage(image).scaled(m_preview->size(), Qt::KeepAspectRatio));
        acceptScan(core::decodeBarcode(image));
    });
    m_serial.setReadBufferSize(8192);
    connect(&m_serial, &QSerialPort::readyRead, this, [this] {
        QString error;
        const auto text = m_serialBuffer.read(m_serial.readAll(), error);
        if (text.isEmpty() && !error.isEmpty())
            m_status->setText(error);
        acceptScan(text);
    });
    connect(&m_serial, &QSerialPort::errorOccurred, this, [this](QSerialPort::SerialPortError code) {
        if (m_scanning && code != QSerialPort::NoError && m_serial.isOpen()) {
            const auto error = m_serial.errorString();
            stop();
            m_status->setText(error);
        }
    });
    refreshDevices();
}

void BarcodeDialog::refreshDevices() {
    const auto previous = m_source->currentText();
    m_cameras = QMediaDevices::videoInputs();
    m_ports = QSerialPortInfo::availablePorts();
    m_source->clear();
    for (const auto &camera : m_cameras)
        m_source->addItem(tr("Camera · %1").arg(camera.description()));
    for (const auto &port : m_ports)
        m_source->addItem(tr("Serial scanner · %1").arg(port.portName()));
    const int previousIndex = m_source->findText(previous);
    if (previousIndex >= 0)
        m_source->setCurrentIndex(previousIndex);
    syncSource();
    m_status->setText(m_source->count() ? QString() : tr("No camera or serial port was found."));
}

void BarcodeDialog::syncSource() {
    const int index = m_source->currentIndex();
    const bool camera = index >= 0 && index < m_cameras.size();
    m_preview->setVisible(camera);
    m_baud->setVisible(index >= 0 && !camera);
    if (auto *label = static_cast<QFormLayout *>(layout())->labelForField(m_baud))
        label->setVisible(index >= 0 && !camera);
    m_start->setEnabled(index >= 0);
}

void BarcodeDialog::start() {
    const int index = m_source->currentIndex();
    if (index < 0)
        return;
    m_scanning = true;
    const auto attempt = ++m_attempt;
    m_start->setText(tr("&Stop scanning"));
    m_source->setEnabled(false);
    m_baud->setEnabled(false);
    m_refresh->setEnabled(false);
    if (index < m_cameras.size()) {
        const auto device = m_cameras.at(index);
        const auto openCamera = [this, device, attempt] {
            if (!m_scanning || attempt != m_attempt)
                return;
            m_status->setText(tr("Hold a barcode in front of the camera."));
            m_frameTimer.invalidate();
            m_camera.setCameraDevice(device);
            m_camera.start();
        };
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        const QCameraPermission permission;
        switch (qApp->checkPermission(permission)) {
        case Qt::PermissionStatus::Undetermined:
            qApp->requestPermission(permission, this, [this, openCamera, attempt](const QPermission &answer) {
                if (!m_scanning || attempt != m_attempt)
                    return;
                if (answer.status() == Qt::PermissionStatus::Granted) {
                    openCamera();
                } else {
                    stop();
                    m_status->setText(tr("Camera permission was denied."));
                }
            });
            return;
        case Qt::PermissionStatus::Denied:
            stop();
            m_status->setText(tr("Enable camera access for 5250ng in your system settings."));
            return;
        case Qt::PermissionStatus::Granted:
            break;
        }
#endif
        openCamera();
    } else {
        m_serialBuffer.clear();
        m_serial.setPort(m_ports.at(index - m_cameras.size()));
        m_serial.setBaudRate(m_baud->currentData().toInt());
        if (m_serial.open(QIODevice::ReadOnly)) {
            m_status->setText(tr("Waiting for a scan ending in CR or LF."));
        } else {
            const auto error = m_serial.errorString();
            stop();
            m_status->setText(error);
        }
    }
}

void BarcodeDialog::stop() {
    m_scanning = false;
    m_camera.stop();
    if (m_serial.isOpen())
        m_serial.close();
    m_serialBuffer.clear();
    m_preview->clear();
    m_status->clear();
    m_start->setText(tr("&Start scanning"));
    m_source->setEnabled(true);
    m_baud->setEnabled(true);
    m_refresh->setEnabled(true);
}

void BarcodeDialog::acceptScan(const QString &text) {
    if (!m_scanning || text.isEmpty())
        return;
    m_scan = {text, static_cast<Completion>(m_completion->currentData().toInt())};
    QSettings().setValue("Barcode/completion", int(m_scan.completion));
    accept();
}

} // namespace

BarcodeScan scanBarcode(QWidget *parent) {
    BarcodeDialog dialog(parent);
    return dialog.exec() == QDialog::Accepted ? dialog.resultScan() : BarcodeScan{};
}

} // namespace ui::widgets
