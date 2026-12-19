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

#include "printer_session_widget.h"
#include "session/config.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QPainter>
#include <QPdfWriter>
#include <QPlainTextEdit>
#include <QPrintDialog>
#include <QPrinter>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSpinBox>
#include <QSplitter>
#include <QTime>
#include <QUuid>
#include <QVBoxLayout>
#include <QtEndian>
#include <QtMath>
#include <algorithm>

namespace ui::widgets {

namespace {

using State = tn5250::client::TN5250Client::ConnectionState;
constexpr int maxRetainedJobs = 100;
constexpr qsizetype maxRetainedTextUnits = 8 * 1024 * 1024;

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
    const auto wideOffsets = job.doubleWidthOffsets;
    const auto wideOffset = [&](qsizetype position) {
        return std::lower_bound(wideOffsets.cbegin(), wideOffsets.cend(), position);
    };
    const qreal columnWidth = metrics.horizontalAdvance(QLatin1Char(' '));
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
            const auto wideCount = wideOffset(position + line.size()) - wideOffset(position);
            const qreal width = wideCount > 0 ? (line.size() + wideCount) * columnWidth
                                              : metrics.horizontalAdvance(line);
            widestLine = qMax(widestLine, width);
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
            const auto &line = lines[i];
            const auto firstWide = wideOffset(offset);
            const auto lastWide = wideOffset(offset + line.size());
            const auto advance = [&](qsizetype length) {
                if (firstWide == lastWide)
                    return metrics.horizontalAdvance(line.left(length));
                return (length + (wideOffset(offset + length) - firstWide)) * columnWidth;
            };
            if (firstWide == lastWide) {
                painter.drawText(QPointF(0, baseline), line);
            } else {
                // Place each wide glyph and following run at its SCS column.
                // Font fallback does not necessarily give the CJK glyph two
                // times the single-byte space width.
                qsizetype start = 0;
                for (auto item = firstWide; item != lastWide; ++item) {
                    const qsizetype end = *item - offset;
                    if (end > start)
                        painter.drawText(QPointF(advance(start), baseline), line.mid(start, end - start));
                    painter.drawText(QPointF(advance(end), baseline), line.mid(end, 1));
                    start = end + 1;
                }
                if (start < line.size())
                    painter.drawText(QPointF(advance(start), baseline), line.mid(start));
            }
            while (underline < job.underlines.size() && job.underlines.at(underline).start < offset + lines[i].size()) {
                const auto &range = job.underlines.at(underline++);
                const auto start = range.start - offset;
                const qreal left = advance(start);
                const qreal right = advance(start + range.length);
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

PrinterSessionWidget::PrinterSessionWidget(const session::SessionConfig &defaults, QWidget *parent)
    : QWidget(parent), m_client(this), m_startupTimer(this), m_profileHost(defaults.hostname().trimmed()),
      m_profilePort(defaults.port()), m_profileCaFile(defaults.tlsCaCertificateFile()),
      m_profileClientCert(defaults.tlsClientCertificateFile()), m_profileClientKey(defaults.tlsClientKeyFile()) {
    auto *layout = new QVBoxLayout(this);
    m_fields = new QWidget(this);
    layout->addWidget(m_fields);
    auto *form = new QGridLayout(m_fields);
    form->setContentsMargins(0, 0, 0, 0);
    form->setColumnStretch(1, 2);
    form->setColumnStretch(5, 1);
    const auto addField = [this, form](int row, int column, const QString &name, QWidget *field) {
        auto *label = new QLabel(name, m_fields);
        label->setBuddy(field);
        form->addWidget(label, row, column);
        form->addWidget(field, row, column + 1);
    };

    m_host = new QLineEdit(defaults.hostname(), m_fields);
    m_host->setObjectName(QStringLiteral("printerHost"));
    addField(0, 0, tr("&Host"), m_host);
    m_port = new QSpinBox(m_fields);
    m_port->setObjectName(QStringLiteral("printerPort"));
    m_port->setRange(1, 65535);
    m_port->setValue(defaults.port());
    addField(0, 2, tr("&Port"), m_port);
    m_tls = new QCheckBox(tr("Use TLS"), m_fields);
    m_tls->setChecked(defaults.useTLS());
    form->addWidget(m_tls, 0, 4, 1, 2, Qt::AlignRight);

    m_device = new QLineEdit(defaults.associatedPrinter(), m_fields);
    m_device->setObjectName(QStringLiteral("printerDeviceName"));
    m_device->setMaxLength(10);
    m_device->setPlaceholderText(tr("Assigned by the host"));
    addField(1, 0, tr("De&vice name"), m_device);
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
    addField(1, 2, tr("&Model"), m_model);

    m_codePage = new QComboBox(m_fields);
    for (const auto id : core::CodePage::supportedCodePages())
        m_codePage->addItem(core::CodePage::codepageName(id), static_cast<int>(id));
    m_codePage->setCurrentIndex(qMax(0, m_codePage->findData(static_cast<int>(defaults.codePage()))));
    addField(1, 4, tr("&Code page"), m_codePage);
    connect(m_model, &QComboBox::currentIndexChanged, this, [this](int index) {
        m_codePage->setEnabled(index == 0);
    });

    m_destination = new QComboBox(m_fields);
    m_destination->setObjectName(QStringLiteral("printerOutput"));
    m_destination->addItem(tr("Text files"), int(Output::Text));
    m_destination->addItem(tr("PDF files"), int(Output::Pdf));
    m_destination->addItem(tr("System printer"), int(Output::Printer));
    m_destination->addItem(tr("Preview only"), int(Output::Preview));
    m_destination->setCurrentIndex(m_destination->findData(int(Output::Preview)));
    addField(2, 0, tr("&Output"), m_destination);
    auto *folder = new QWidget(m_fields);
    auto *folderLayout = new QHBoxLayout(folder);
    folderLayout->setContentsMargins(0, 0, 0, 0);
    m_directory = new QLineEdit(folder);
    m_directory->setObjectName(QStringLiteral("printerDirectory"));
    auto *browse = new QPushButton(tr("Browse…"), folder);
    m_directory->setReadOnly(true);
    folderLayout->addWidget(m_directory, 1);
    folderLayout->addWidget(browse);
    auto *folderLabel = new QLabel(tr("&Folder"), m_fields);
    folderLabel->setBuddy(m_directory);
    form->addWidget(folderLabel, 2, 2);
    form->addWidget(folder, 2, 3, 1, 3);
    connect(browse, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getExistingDirectory(this, tr("Choose Print Output Folder"), m_directory->text());
        if (!path.isEmpty())
            m_directory->setText(QDir::toNativeSeparators(path));
    });
    const auto updateFolder = [this, folder, folderLabel] {
        const auto output = static_cast<Output>(m_destination->currentData().toInt());
        const bool usesFolder = output == Output::Text || output == Output::Pdf;
        folderLabel->setEnabled(usesFolder);
        folder->setEnabled(usesFolder);
    };
    connect(m_destination, &QComboBox::currentIndexChanged, this, updateFolder);
    updateFolder();

    auto *connection = new QHBoxLayout;
    m_status = new QLabel(tr("Disconnected"), this);
    m_status->setObjectName(QStringLiteral("printerStatus"));
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    connection->addWidget(m_status, 1);
    m_start = new QPushButton(tr("Connect"), this);
    m_start->setObjectName(QStringLiteral("printerConnect"));
    connect(m_start, &QPushButton::clicked, this, [this] {
        if (m_job)
            stop();
        else
            start();
    });
    connection->addWidget(m_start);
    layout->addLayout(connection);

    m_jobStatus = new QLabel(this);
    m_jobStatus->setObjectName(QStringLiteral("printerJobStatus"));
    m_jobStatus->setTextFormat(Qt::PlainText);
    m_jobStatus->setWordWrap(true);
    layout->addWidget(m_jobStatus);
    m_jobStatus->hide();
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    auto *jobList = new QWidget(splitter);
    auto *jobListLayout = new QVBoxLayout(jobList);
    jobListLayout->setContentsMargins(0, 0, 0, 0);
    auto *jobLabel = new QLabel(tr("Recent print &jobs"), jobList);
    jobListLayout->addWidget(jobLabel);
    m_jobs = new QListWidget(jobList);
    m_jobs->setObjectName(QStringLiteral("printerJobs"));
    m_jobs->setAccessibleName(tr("Recent print jobs"));
    jobLabel->setBuddy(m_jobs);
    jobListLayout->addWidget(m_jobs);
    m_preview = new QPlainTextEdit(splitter);
    m_preview->setObjectName(QStringLiteral("printerJobPreview"));
    m_preview->setAccessibleName(tr("Print job preview"));
    m_preview->setReadOnly(true);
    m_preview->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_preview->setPlaceholderText(tr("Print jobs sent to this device appear here."));
    splitter->addWidget(jobList);
    splitter->addWidget(m_preview);
    splitter->setSizes({220, 780});
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);
    connect(m_jobs, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        auto text = item ? item->data(Qt::UserRole).toString() : QString();
        text.replace(QLatin1Char('\f'), QStringLiteral("\n\n"));
        m_preview->setPlainText(text);
    });

    m_startupTimer.setSingleShot(true);
    m_startupTimer.setInterval(30000);
    connect(&m_startupTimer, &QTimer::timeout, this, [this] {
        const auto error = m_startupRejection.isEmpty()
            ? tr("The host did not confirm a printer session.") : m_startupRejection;
        stop();
        m_status->setText(error);
    });
    connect(&m_client, &tn5250::client::TN5250Client::stateChanged, this, [this](State state) {
        if (state == State::Connected && !m_confirmed)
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
            &PrinterSessionWidget::receive);
}

PrinterSessionWidget::~PrinterSessionWidget() {
    disconnect(&m_client, nullptr, this, nullptr);
    stop();
}

void PrinterSessionWidget::start() {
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
    } else if (m_output == Output::Text || m_output == Output::Pdf) {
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

void PrinterSessionWidget::stop() {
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

void PrinterSessionWidget::setJobStatus(const QString &status) {
    m_jobStatus->setText(status);
    m_jobStatus->setVisible(!status.isEmpty());
}

void PrinterSessionWidget::reportInterruptedJob() {
    if (!m_jobFailed)
        setJobStatus(tr("The connection closed before the print job completed. The incomplete job was discarded."));
}

void PrinterSessionWidget::receive(const QByteArray &block) {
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

void PrinterSessionWidget::receiveRecord(const QByteArray &record) {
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
        if (error.isEmpty()) {
            showJob(result.text);
            setJobStatus(tr("Completed print jobs: %1").arg(++m_jobsPrinted));
        }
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

void PrinterSessionWidget::showJob(const QString &text) {
    const bool followingLatest = m_jobs->currentRow() <= 0;
    const auto time = QLocale().toString(QTime::currentTime(), QLocale::ShortFormat);
    auto *item = new QListWidgetItem(tr("Job %1 · %2").arg(++m_jobNumber).arg(time));
    item->setData(Qt::UserRole, text);
    m_jobs->insertItem(0, item);
    m_retainedTextUnits += text.size();
    if (followingLatest)
        m_jobs->setCurrentItem(item);

    while (m_jobs->count() > maxRetainedJobs || m_retainedTextUnits > maxRetainedTextUnits) {
        auto *oldest = m_jobs->takeItem(m_jobs->count() - 1);
        m_retainedTextUnits -= oldest->data(Qt::UserRole).toString().size();
        delete oldest;
    }
}

QString PrinterSessionWidget::writeJob(const core::printing::ScsPrinter::Result &job) {
    if (m_output == Output::Preview)
        return {};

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

} // namespace ui::widgets
