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

#pragma once

#include "core/printing/scs_printer.h"
#include "network/tn5250_qt/client/client.h"

#include <QWidget>
#include <QTimer>

#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPrinter;
class QPushButton;
class QSpinBox;

namespace session { class SessionConfig; }

namespace ui::widgets {

class PrinterSessionWidget : public QWidget {
    Q_OBJECT

  public:
    explicit PrinterSessionWidget(const session::SessionConfig &defaults, QWidget *parent = nullptr);
    ~PrinterSessionWidget() override;
    bool hasConnection() const { return bool(m_job); }
    void stop();

  private:
    enum class Output { Text, Pdf, Printer, Preview };

    void start();
    void receive(const QByteArray &block);
    void receiveRecord(const QByteArray &record);
    void setJobStatus(const QString &status);
    void reportInterruptedJob();
    void showJob(const QString &text);
    QString writeJob(const core::printing::ScsPrinter::Result &job);

    tn5250::client::TN5250Client m_client;
    std::unique_ptr<core::printing::ScsPrinter> m_job;
    std::unique_ptr<QPrinter> m_printer;
    QTimer m_startupTimer;
    const QString m_profileHost;
    const int m_profilePort;
    const QString m_profileCaFile;
    const QString m_profileClientCert;
    const QString m_profileClientKey;
    bool m_confirmed = false;
    bool m_jobFailed = false;
    QString m_startupRejection;
    int m_jobsPrinted = 0;
    quint64 m_jobNumber = 0;
    qsizetype m_retainedTextUnits = 0;
    Output m_output = Output::Preview;
    QString m_outputDirectory;

    QWidget *m_fields;
    QLineEdit *m_host;
    QSpinBox *m_port;
    QCheckBox *m_tls;
    QLineEdit *m_device;
    QComboBox *m_model;
    QComboBox *m_codePage;
    QComboBox *m_destination;
    QLineEdit *m_directory;
    QLabel *m_status;
    QLabel *m_jobStatus;
    QListWidget *m_jobs;
    QPlainTextEdit *m_preview;
    QPushButton *m_start;
};

} // namespace ui::widgets
