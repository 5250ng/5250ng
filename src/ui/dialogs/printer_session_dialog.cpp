// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// with any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include "printer_session_dialog.h"
#include "session/config.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPdfWriter>
#include <QPrintDialog>
#include <QPrinter>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSpinBox>
#include <QUuid>
#include <QVBoxLayout>
#include <QtEndian>
#include <QtMath>

namespace ui::dialogs {

namespace {

using State = tn5250::client::TN5250Client::ConnectionState;

bool paintText(QPagedPaintDevice &device, int resolution, const core::printing::ScsPrinter::Result &job) {
    QPainter painter(&device);
    if (!painter.isActive())
        return false;
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPointSize(10);
    painter.setFont(font);
    const QFontMetricsF metrics(painter.font(), &device);
    // Some fonts report a subpixel stroke at PDF resolution.
    const qreal underlineWidth = qMax(metrics.lineWidth(), qreal(resolution) / 144);
    const qreal underlineOffset = qMax(metrics.underlinePos(), underlineWidth);
    const QSize area = device.pageLayout().paintRectPixels(resolution).size();
    bool firstPage = true;
    QStringList pages = job.text.split(QLatin1Char('\f'));
    qsizetype offset = 0;
    qsizetype underline = 0;
    qsizetype densityIndex = 0;
    qreal lineSpacing = metrics.lineSpacing();
    if (pages.size() > 1 && pages.last().isEmpty())
        pages.removeLast();
    const auto applyDensity = [&](qsizetype at, qsizetype &index, qreal &spacing) {
        while (index < job.lineDensities.size() && job.lineDensities.at(index).start <= at) {
            const int points = job.lineDensities.at(index++).points;
            spacing = qreal(points) * resolution / 72;
        }
    };
    const auto hasHostPageLength = [&](qsizetype pageEnd) {
        return job.pageLengthStart >= 0 && job.pageLengthStart <= pageEnd;
    };
    qreal tallestHostPage = 0;
    qreal widestLine = 0;
    qsizetype position = 0;
    qsizetype index = 0;
    qreal spacing = lineSpacing;
    const qreal glyphHeight = metrics.ascent() + qMax(metrics.descent(), underlineOffset + underlineWidth / 2);
    for (const auto &page : pages) {
        const bool hostPage = hasHostPageLength(position + page.size());
        qreal y = 0;
        for (const auto &line : page.split(QLatin1Char('\n'))) {
            widestLine = qMax(widestLine, metrics.horizontalAdvance(line));
            applyDensity(position, index, spacing);
            if (hostPage && !line.isEmpty())
                tallestHostPage = qMax(tallestHostPage, y + glyphHeight);
            position += line.size() + 1;
            y += spacing;
        }
    }
    const qreal horizontalScale = widestLine > area.width() ? area.width() / widestLine : 1;
    // Keep host page breaks when the destination's printable area is shorter.
    const qreal verticalScale = tallestHostPage > area.height() ? area.height() / tallestHostPage : 1;
    for (const QString &page : pages) {
        const bool hostPage = hasHostPageLength(offset + page.size());
        const auto nextPageOffset = offset + page.size() + 1;
        auto lines = page.split(QLatin1Char('\n'));
        // A final line separator does not add an extra printable row.
        if (lines.size() > 1 && lines.last().isEmpty())
            lines.removeLast();
        qreal y = 0;
        for (qsizetype i = 0; i < lines.size(); ++i) {
            applyDensity(offset, densityIndex, lineSpacing);
            if (i == 0 || (!hostPage && y + lineSpacing > area.height())) {
                if (!firstPage && !device.newPage())
                    return false;
                firstPage = false;
                y = 0;
            }
            painter.save();
            painter.scale(horizontalScale, hostPage ? verticalScale : 1);
            const qreal baseline = metrics.ascent() + y;
            painter.drawText(QPointF(0, baseline), lines[i]);
            while (underline < job.underlines.size() && job.underlines.at(underline).start < offset + lines[i].size()) {
                const auto &range = job.underlines.at(underline++);
                const auto start = range.start - offset;
                const qreal left = metrics.horizontalAdvance(lines[i].left(start));
                const qreal right = metrics.horizontalAdvance(lines[i].left(start + range.length));
                const auto position = baseline + underlineOffset;
                painter.fillRect(QRectF(left, position - underlineWidth / 2, right - left, underlineWidth),
                                 painter.pen().color());
            }
            offset += lines[i].size() + 1;
            y += lineSpacing;
            painter.restore();
        }
        offset = nextPageOffset;
    }
    return painter.end();
}

} // namespace

PrinterSessionDialog::PrinterSessionDialog(const session::SessionConfig &defaults, QWidget *parent)
    : QDialog(parent), m_client(this), m_startupTimer(this), m_profileHost(defaults.hostname().trimmed()),
      m_profilePort(defaults.port()), m_profileCaFile(defaults.tlsCaCertificateFile()),
      m_profileClientCert(defaults.tlsClientCertificateFile()), m_profileClientKey(defaults.tlsClientKeyFile()) {
    setWindowTitle(tr("TN5250 Printer Session"));
    setAttribute(Qt::WA_DeleteOnClose);

    auto *layout = new QVBoxLayout(this);
    m_fields = new QWidget(this);
    layout->addWidget(m_fields);
    auto *form = new QFormLayout(m_fields);
    form->setContentsMargins(0, 0, 0, 0);

    m_host = new QLineEdit(defaults.hostname(), m_fields);
    m_host->setObjectName(QStringLiteral("printerHost"));
    form->addRow(tr("&Host"), m_host);
    m_port = new QSpinBox(m_fields);
    m_port->setObjectName(QStringLiteral("printerPort"));
    m_port->setRange(1, 65535);
    m_port->setValue(defaults.port());
    form->addRow(tr("&Port"), m_port);
    m_tls = new QCheckBox(tr("Use TLS"), m_fields);
    m_tls->setChecked(defaults.useTLS());
    form->addRow(m_tls);

    m_device = new QLineEdit(m_fields);
    m_device->setObjectName(QStringLiteral("printerDeviceName"));
    m_device->setMaxLength(10);
    m_device->setPlaceholderText(tr("Assigned by the host"));
    form->addRow(tr("De&vice name"), m_device);
    m_model = new QComboBox(m_fields);
    m_model->setObjectName(QStringLiteral("printerModel"));
    m_model->addItem(tr("IBM 3812-1 (single-byte)"));
    const auto addDoubleByte = [this](const QString &language, const QByteArray &encoding, const QByteArray &feature) {
        if (!core::printing::ScsPrinter::supportsDbcs(encoding))
            return;
        m_model->addItem(tr("IBM 5553-B01 (%1)").arg(language), encoding);
        m_model->setItemData(m_model->count() - 1, feature, Qt::UserRole + 1);
    };
    addDoubleByte(tr("Japanese"), "ibm-930", "2424J0");
    addDoubleByte(tr("Korean"), "ibm-933", "2424K0");
    addDoubleByte(tr("Traditional Chinese"), "ibm-937", "2424C0");
    addDoubleByte(tr("Simplified Chinese"), "ibm-935", "2424S0");
    form->addRow(tr("Printer &model"), m_model);

    m_codePage = new QComboBox(m_fields);
    for (const auto id : core::CodePage::supportedCodePages())
        m_codePage->addItem(core::CodePage::codepageName(id), static_cast<int>(id));
    m_codePage->setCurrentIndex(qMax(0, m_codePage->findData(static_cast<int>(defaults.codePage()))));
    form->addRow(tr("&Code page"), m_codePage);
    connect(m_model, &QComboBox::currentIndexChanged, this, [this](int index) {
        m_codePage->setEnabled(index == 0);
    });

    m_destination = new QComboBox(m_fields);
    m_destination->setObjectName(QStringLiteral("printerOutput"));
    m_destination->addItem(tr("Text files"), int(Output::Text));
    m_destination->addItem(tr("PDF files"), int(Output::Pdf));
    m_destination->addItem(tr("System printer"), int(Output::Printer));
    form->addRow(tr("&Output"), m_destination);
    auto *folder = new QWidget(m_fields);
    auto *folderLayout = new QHBoxLayout(folder);
    folderLayout->setContentsMargins(0, 0, 0, 0);
    m_directory = new QLineEdit(folder);
    m_directory->setObjectName(QStringLiteral("printerDirectory"));
    auto *browse = new QPushButton(tr("Browse…"), folder);
    m_directory->setReadOnly(true);
    folderLayout->addWidget(m_directory, 1);
    folderLayout->addWidget(browse);
    form->addRow(tr("&Folder"), folder);
    connect(browse, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getExistingDirectory(this, tr("Choose Print Output Folder"), m_directory->text());
        if (!path.isEmpty())
            m_directory->setText(QDir::toNativeSeparators(path));
    });
    connect(m_destination, &QComboBox::currentIndexChanged, this, [this, folder] {
        folder->setEnabled(m_destination->currentData().toInt() != int(Output::Printer));
    });

    m_status = new QLabel(tr("Choose an output destination to start."), this);
    m_status->setObjectName(QStringLiteral("printerStatus"));
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    m_jobStatus = new QLabel(this);
    m_jobStatus->setObjectName(QStringLiteral("printerJobStatus"));
    m_jobStatus->setTextFormat(Qt::PlainText);
    m_jobStatus->setWordWrap(true);
    layout->addWidget(m_jobStatus);
    m_jobStatus->hide();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    m_start = buttons->addButton(tr("Connect"), QDialogButtonBox::ActionRole);
    m_start->setObjectName(QStringLiteral("printerConnect"));
    connect(m_start, &QPushButton::clicked, this, [this] {
        if (m_job) stop(); else start();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    m_startupTimer.setSingleShot(true);
    m_startupTimer.setInterval(30000);
    connect(&m_startupTimer, &QTimer::timeout, this, [this] {
        const auto error = m_startupRejection.isEmpty()
            ? tr("The host did not confirm a printer session.") : m_startupRejection;
        stop();
        m_status->setText(error);
    });
    connect(&m_client, &tn5250::client::TN5250Client::stateChanged, this, [this](State state) {
        if (state == State::Connected)
            m_startupTimer.start();
        else if (state == State::Error || state == State::Disconnected)
            stop();
    });
    connect(&m_client, &tn5250::client::TN5250Client::errorOccurred, m_status, [this](const QString &error) {
        m_status->setText(m_startupRejection.isEmpty() ? error : m_startupRejection);
    });
    // Both live in the GUI thread. Complete a delivered record before a
    // following disconnect can discard the job or a new connection starts.
    connect(&m_client, &tn5250::client::TN5250Client::dataReceived, this,
            &PrinterSessionDialog::receive);
    connect(this, &QDialog::finished, this, &PrinterSessionDialog::stop);
    resize(490, sizeHint().height());
}

PrinterSessionDialog::~PrinterSessionDialog() {
    disconnect(&m_client, nullptr, this, nullptr);
    stop();
}

void PrinterSessionDialog::start() {
    const QString host = m_host->text().trimmed();
    const QString device = m_device->text().trimmed().toUpper();
    static const QRegularExpression name(QStringLiteral("^[A-Z$#@][A-Z0-9_$#@]{0,9}$"));
    if (host.isEmpty() || (!device.isEmpty() && !name.match(device).hasMatch())) {
        m_status->setText(tr("Enter a host and a valid printer device name, or leave the name blank."));
        return;
    }

    m_output = static_cast<Output>(m_destination->currentData().toInt());
    if (m_output == Output::Printer) {
        m_printer = std::make_unique<QPrinter>(QPrinter::HighResolution);
        QPrintDialog selection(m_printer.get(), this);
        selection.setOption(QAbstractPrintDialog::PrintToFile, false);
        if (selection.exec() != QDialog::Accepted) {
            m_printer.reset();
            return;
        }
    } else {
        const QFileInfo location(m_directory->text());
        if (!location.isDir() || !location.isWritable() || m_directory->text().isEmpty()) {
            m_status->setText(tr("Choose a writable output folder."));
            return;
        }
        m_outputDirectory = location.canonicalFilePath();
    }

    const auto encoding = m_model->currentData().toByteArray();
    const auto codePage = static_cast<core::CodePage::ID>(m_codePage->currentData().toInt());
    m_job = std::make_unique<core::printing::ScsPrinter>(codePage, encoding);
    m_jobsPrinted = 0;
    m_jobFailed = false;
    setJobStatus({});
    m_startupRejection.clear();
    m_start->setText(tr("Disconnect"));
    m_fields->setEnabled(false);
    m_status->setText(tr("Connecting to print device…"));
    m_client.setKeepaliveInterval(0);
    m_client.setDeviceName(device);
    m_client.setCodePage(codePage);
    m_client.setPrinterIgcFeature(m_model->currentData(Qt::UserRole + 1).toByteArray());
    m_client.setTerminalType(encoding.isEmpty() ? QStringLiteral("IBM-3812-1") : QStringLiteral("IBM-5553-B01"));
    const auto port = static_cast<quint16>(m_port->value());
    const bool useTls = m_tls->isChecked();
    const bool sameEndpoint = useTls && host.compare(m_profileHost, Qt::CaseInsensitive) == 0
        && port == m_profilePort;
    m_client.setTlsCaCertificateFile(sameEndpoint ? m_profileCaFile : QString());
    m_client.setTlsClientCertificate(sameEndpoint ? m_profileClientCert : QString(),
                                     sameEndpoint ? m_profileClientKey : QString());
    m_client.connectToHost(host, port, useTls);
}

void PrinterSessionDialog::stop() {
    if (!m_job)
        return;
    if (m_job->hasPendingJob())
        reportInterruptedJob();
    m_job.reset();
    m_printer.reset();
    m_confirmed = false;
    m_startupTimer.stop();
    m_status->setText(m_startupRejection.isEmpty() ? tr("Disconnected") : m_startupRejection);
    m_fields->setEnabled(true);
    m_start->setText(tr("Connect"));
    m_client.disconnectFromHost();
}

void PrinterSessionDialog::setJobStatus(const QString &status) {
    m_jobStatus->setText(status);
    m_jobStatus->setVisible(!status.isEmpty());
}

void PrinterSessionDialog::reportInterruptedJob() {
    if (!m_jobFailed)
        setJobStatus(tr("The connection closed before the print job completed. The incomplete job was discarded."));
}

void PrinterSessionDialog::receive(const QByteArray &block) {
    for (qsizetype offset = 0; m_job && offset < block.size();) {
        const qsizetype remaining = block.size() - offset;
        const qsizetype length = remaining >= 2 ? qFromBigEndian<quint16>(block.constData() + offset) : 0;
        if (length < 6 || length > remaining) {
            // Let the record parser report and discard an interrupted job.
            receiveRecord(block.sliced(offset));
            return;
        }
        receiveRecord(block.sliced(offset, length));
        offset += length;
    }
}

void PrinterSessionDialog::receiveRecord(const QByteArray &record) {
    if (!m_job)
        return;
    if (!m_confirmed) {
        // RFC 4777 §10. Printer sessions wait for a successful startup response.
        static const auto header = QByteArray::fromHex("004912a0900005600600");
        if (record.size() != 73 || !record.startsWith(header) ||
            record.mid(12, 4) != QByteArray::fromHex("003d0000"))
            return;
        const QByteArray startupCode = record.mid(16, 4);
        const bool reduced = startupCode == QByteArray::fromHex("c9f9f0f1");
        if (!reduced && startupCode != QByteArray::fromHex("c9f9f0f2")) {
            const core::CodePage codePage(core::CodePage::ID::CP037);
            const auto reason = codePage.toUnicode(startupCode);
            m_startupRejection = tr("The host declined the printer session (%1).").arg(reason);
            // RFC 4777 allows a new DEVNAME exchange after the host reports 8902.
            if (reason == QStringLiteral("8902")) {
                m_status->setText(tr("Printer device unavailable (%1). Waiting for a retry.").arg(reason));
                return;
            }
            stop();
            return;
        }
        m_confirmed = true;
        m_startupRejection.clear();
        m_startupTimer.stop();
        const core::CodePage codePage(core::CodePage::ID::CP037);
        QString device = codePage.toUnicode(record.mid(28, 10)).trimmed();
        device.remove(QChar(0));
        const auto ready = reduced ? tr("Ready (reduced printer function)") : tr("Ready");
        m_status->setText(device.isEmpty() ? ready : tr("%1 — %2").arg(ready, device));
        return;
    }

    const bool pending = m_job->hasPendingJob();
    const auto result = m_job->receive(record);
    if (result.terminated) {
        if (pending)
            reportInterruptedJob();
        stop();
        return;
    }
    const bool stillPending = m_job->hasPendingJob();
    if (!pending && stillPending) {
        m_jobFailed = false;
        setJobStatus(tr("Receiving print job…"));
    }
    QString error = result.error;
    if (result.complete) {
        error = writeJob(result);
        if (error.isEmpty())
            setJobStatus(tr("Completed print jobs: %1").arg(++m_jobsPrinted));
    }
    if (!error.isEmpty()) {
        if (!pending || !m_jobFailed)
            setJobStatus(error);
        m_jobFailed = true;
    } else if (pending && !stillPending && !result.complete && !m_jobFailed) {
        // Clear or an empty decoded job ends the receiving state.
        setJobStatus(m_jobsPrinted > 0 ? tr("Completed print jobs: %1").arg(m_jobsPrinted) : QString());
    }
    if (result.opcode)
        m_client.sendRawData(core::printing::ScsPrinter::response(result.opcode, error.isEmpty()));
}

QString PrinterSessionDialog::writeJob(const core::printing::ScsPrinter::Result &job) {
    if (m_output == Output::Printer) {
        m_printer->setDocName(tr("TN5250 Host Print Job"));
        return paintText(*m_printer, m_printer->resolution(), job)
            ? QString() : tr("The system printer could not complete the job.");
    }

    const auto filename = QStringLiteral("print-%1-%2.%3")
        .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss")),
             QUuid::createUuid().toString(QUuid::WithoutBraces),
             m_output == Output::Text ? QStringLiteral("txt") : QStringLiteral("pdf"));
    QSaveFile file(QDir(m_outputDirectory).filePath(filename));
    if (!file.open(QIODevice::WriteOnly))
        return tr("Could not open the print output file.");
#ifndef Q_OS_WIN
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return tr("Could not protect the print output file.");
#endif
    bool written = false;
    if (m_output == Output::Pdf) {
        QPdfWriter pdf(&file);
        pdf.setTitle(tr("TN5250 Host Print Job"));
        pdf.setResolution(96);
        pdf.setPageMargins(QMarginsF(12, 12, 12, 12), QPageLayout::Millimeter);
        written = paintText(pdf, pdf.resolution(), job);
    } else {
        const auto utf8 = job.text.toUtf8();
        written = file.write(utf8) == utf8.size();
    }
    if (!written || !file.flush() || file.error() != QFileDevice::NoError || !file.commit())
        return tr("Could not save the print output file: %1").arg(file.errorString());
    return {};
}

} // namespace ui::dialogs
