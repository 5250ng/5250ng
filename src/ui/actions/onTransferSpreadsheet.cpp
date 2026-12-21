// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui/main_window.h"
#include "network/hostserver/ibmi_database.h"
#include "network/hostserver/ibmi_spreadsheet.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QtConcurrent/QtConcurrentRun>

namespace {

class SpreadsheetTransferDialog : public QDialog {
  public:
    using QDialog::QDialog;
    void setTransferring(bool busy) { m_busy = busy; }
    void reject() override {
        if (!m_busy)
            QDialog::reject();
    }

  private:
    bool m_busy = false;
};

} // namespace

void MainWindow::onTransferSpreadsheet() {
    SpreadsheetTransferDialog dialog(this);
    dialog.setWindowTitle(tr("Db2 for i Spreadsheet Transfer"));
    auto *layout = new QFormLayout(&dialog);
    auto *dataSource = new QLineEdit(&dialog);
    auto *user = new QLineEdit(&dialog);
    auto *password = new QLineEdit(&dialog);
    password->setEchoMode(QLineEdit::Password);
    auto *schema = new QLineEdit(&dialog);
    auto *table = new QLineEdit(&dialog);
    dataSource->setPlaceholderText(tr("Configured IBM i ODBC data source"));
    schema->setPlaceholderText(tr("For example, MYLIB"));
    table->setPlaceholderText(tr("For example, ORDERS"));
    layout->addRow(tr("&ODBC data source"), dataSource);
    layout->addRow(tr("&User"), user);
    layout->addRow(tr("&Password"), password);
    layout->addRow(tr("&Schema"), schema);
    layout->addRow(tr("&Table"), table);

    auto *status = new QLabel(&dialog);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addRow(status);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto *download = buttons->addButton(tr("&Download to ODS…"), QDialogButtonBox::ActionRole);
    auto *upload = buttons->addButton(tr("U&pload from ODS…"), QDialogButtonBox::ActionRole);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    const auto setBusy = [&](bool busy) {
        dialog.setTransferring(busy);
        for (auto *edit : {dataSource, user, password, schema, table})
            edit->setEnabled(!busy);
        buttons->setEnabled(!busy);
    };
    const auto transfer = [&](bool importing) {
        const auto schemaName = schema->text().trimmed();
        const auto tableName = table->text().trimmed();
        if (dataSource->text().trimmed().isEmpty() || schemaName.isEmpty() || tableName.isEmpty()) {
            status->setText(tr("Enter an ODBC data source, schema, and table."));
            return;
        }
        const QString filter = tr("OpenDocument spreadsheets (*.ods)");
        const auto path = importing ? QFileDialog::getOpenFileName(&dialog, tr("Upload from Spreadsheet"), {}, filter)
            : QFileDialog::getSaveFileName(&dialog, tr("Download to Spreadsheet"), QStringLiteral("table.ods"), filter);
        if (path.isEmpty())
            return;

        setBusy(true);
        status->setText(importing ? tr("Uploading rows…") : tr("Downloading rows…"));
        auto *request = new QFutureWatcher<ibmi::TableTransferResult>(&dialog);
        connect(request, &QFutureWatcher<ibmi::TableTransferResult>::finished, &dialog, [&, request, importing] {
            const auto outcome = request->result();
            request->deleteLater();
            if (outcome.error.isEmpty()) {
                status->setText(importing ? tr("Uploaded %1 rows.").arg(outcome.rows)
                                          : tr("Downloaded %1 rows.").arg(outcome.rows));
            } else {
                status->setText(tr("Processed %1 rows. %2").arg(outcome.rows).arg(outcome.error));
            }
            setBusy(false);
        });
        const ibmi::DatabaseCredentials auth{dataSource->text(), user->text(), password->text()};
        request->setFuture(QtConcurrent::run([auth, importing, schemaName, tableName, path] {
            ibmi::DatabaseConnection connection(auth);
            if (!connection.database().isOpen())
                return ibmi::TableTransferResult{connection.error()};
            return importing ? ibmi::uploadTable(connection.database(), schemaName, tableName, path)
                             : ibmi::downloadTable(connection.database(), schemaName, tableName, path);
        }));
    };
    connect(download, &QPushButton::clicked, &dialog, [&] { transfer(false); });
    connect(upload, &QPushButton::clicked, &dialog, [&] { transfer(true); });
    dialog.setMinimumWidth(495);
    dialog.exec();
}
