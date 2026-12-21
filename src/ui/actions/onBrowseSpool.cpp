// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui/main_window.h"
#include "network/hostserver/ibmi_spool.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

namespace {

class SpoolBrowser : public QDialog {
  public:
    explicit SpoolBrowser(QWidget *parent);

  private:
    ibmi::DatabaseCredentials credentials() const;
    const ibmi::SpoolEntry *selectedFile() const;
    void loadPage(int page);
    void readSelection(bool download);
    void clearResults();
    void syncButtons();

    QWidget *m_connectionForm = nullptr;
    QLineEdit *m_dataSource = nullptr;
    QLineEdit *m_user = nullptr;
    QLineEdit *m_password = nullptr;
    QLineEdit *m_library = nullptr;
    QLineEdit *m_queue = nullptr;
    QTreeWidget *m_list = nullptr;
    QPlainTextEdit *m_preview = nullptr;
    QLabel *m_status = nullptr;
    QPushButton *m_refresh = nullptr;
    QPushButton *m_previous = nullptr;
    QPushButton *m_next = nullptr;
    QPushButton *m_showPreview = nullptr;
    QPushButton *m_download = nullptr;
    QVector<ibmi::SpoolEntry> m_entries;
    int m_page = 0;
    bool m_hasMore = false;
    bool m_busy = false;
};

SpoolBrowser::SpoolBrowser(QWidget *parent) : QDialog(parent) {
    setWindowTitle(tr("IBM i Spooled Files"));
    auto *layout = new QVBoxLayout(this);
    m_connectionForm = new QWidget(this);
    auto *form = new QFormLayout(m_connectionForm);
    m_dataSource = new QLineEdit(m_connectionForm);
    m_dataSource->setObjectName("spoolDataSource");
    m_dataSource->setPlaceholderText(tr("Configured IBM i ODBC data source"));
    m_user = new QLineEdit(m_connectionForm);
    m_password = new QLineEdit(m_connectionForm);
    m_password->setEchoMode(QLineEdit::Password);
    m_library = new QLineEdit(QStringLiteral("QUSRSYS"), m_connectionForm);
    m_library->setObjectName("spoolLibrary");
    m_queue = new QLineEdit(m_connectionForm);
    m_queue->setObjectName("spoolQueue");
    m_library->setMaxLength(10);
    m_queue->setMaxLength(10);
    form->addRow(tr("&ODBC data source"), m_dataSource);
    form->addRow(tr("&User"), m_user);
    form->addRow(tr("&Password"), m_password);
    form->addRow(tr("&Library"), m_library);
    form->addRow(tr("Output &queue"), m_queue);
    layout->addWidget(m_connectionForm);

    auto *toolbar = new QHBoxLayout;
    m_refresh = new QPushButton(tr("&List files"), this);
    m_previous = new QPushButton(tr("Previous page"), this);
    m_next = new QPushButton(tr("Next page"), this);
    m_showPreview = new QPushButton(tr("Pre&view"), this);
    m_download = new QPushButton(tr("&Save as Text…"), this);
    m_refresh->setObjectName("listSpooledFiles");
    for (auto *button : {m_refresh, m_previous, m_next, m_showPreview, m_download})
        toolbar->addWidget(button);
    toolbar->addStretch();
    layout->addLayout(toolbar);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    m_list = new QTreeWidget(splitter);
    m_list->setHeaderLabels({tr("Spooled file"), tr("Number"), tr("Job"), tr("Created"), tr("Status"), tr("User data")});
    m_list->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_list->header()->setStretchLastSection(true);
    m_preview = new QPlainTextEdit(splitter);
    m_preview->setReadOnly(true);
    m_preview->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(splitter, 1);

    m_status = new QLabel(this);
    m_status->setObjectName("spoolStatus");
    m_status->setTextFormat(Qt::PlainText);
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    for (auto *field : {m_dataSource, m_user, m_password, m_library, m_queue})
        connect(field, &QLineEdit::textChanged, this, [this] { clearResults(); });
    connect(m_refresh, &QPushButton::clicked, this, [this] { loadPage(0); });
    connect(m_previous, &QPushButton::clicked, this, [this] { loadPage(m_page - 1); });
    connect(m_next, &QPushButton::clicked, this, [this] { loadPage(m_page + 1); });
    connect(m_showPreview, &QPushButton::clicked, this, [this] { readSelection(false); });
    connect(m_download, &QPushButton::clicked, this, [this] { readSelection(true); });
    connect(m_list, &QTreeWidget::currentItemChanged, this, [this] {
        m_preview->clear();
        syncButtons();
    });
    connect(m_list, &QTreeWidget::itemDoubleClicked, this, [this] { readSelection(false); });
    syncButtons();
    resize(850, 650);
}

ibmi::DatabaseCredentials SpoolBrowser::credentials() const {
    return {m_dataSource->text(), m_user->text(), m_password->text()};
}

const ibmi::SpoolEntry *SpoolBrowser::selectedFile() const {
    auto *selected = m_list->currentItem();
    if (!selected)
        return nullptr;
    const int row = m_list->indexOfTopLevelItem(selected);
    return row >= 0 && row < m_entries.size() ? &m_entries.at(row) : nullptr;
}

void SpoolBrowser::clearResults() {
    m_entries.clear();
    m_list->clear();
    m_preview->clear();
    m_status->clear();
    m_page = 0;
    m_hasMore = false;
    syncButtons();
}

void SpoolBrowser::syncButtons() {
    m_connectionForm->setEnabled(!m_busy);
    m_list->setEnabled(!m_busy);
    m_refresh->setEnabled(!m_busy && !m_dataSource->text().trimmed().isEmpty()
                          && !m_library->text().trimmed().isEmpty() && !m_queue->text().trimmed().isEmpty());
    m_previous->setEnabled(!m_busy && m_page > 0);
    m_next->setEnabled(!m_busy && m_hasMore);
    m_showPreview->setEnabled(!m_busy && selectedFile());
    m_download->setEnabled(!m_busy && selectedFile());
}

void SpoolBrowser::loadPage(int page) {
    m_busy = true;
    syncButtons();
    m_status->setText(tr("Reading the output queue…"));
    auto *request = new QFutureWatcher<ibmi::OutputQueuePage>(this);
    connect(request, &QFutureWatcher<ibmi::OutputQueuePage>::finished, this, [this, request, page] {
        const auto result = request->result();
        request->deleteLater();
        m_busy = false;
        if (result.error.isEmpty()) {
            clearResults();
            m_entries = result.entries;
            m_page = page;
            m_hasMore = result.hasMore;
            for (const auto &entry : m_entries)
                new QTreeWidgetItem(m_list, {entry.name, QString::number(entry.number), entry.jobName,
                                            entry.created, entry.status, entry.userData});
            m_status->setText(tr("Page %1 · %n file(s)", nullptr, int(m_entries.size())).arg(m_page + 1));
        } else {
            m_status->setText(result.error);
        }
        syncButtons();
    });
    request->setFuture(QtConcurrent::run([auth = credentials(), page,
            library = m_library->text().trimmed().toUpper(), queue = m_queue->text().trimmed().toUpper()] {
        return ibmi::listOutputQueue(auth, library, queue, page);
    }));
}

void SpoolBrowser::readSelection(bool download) {
    const auto *selected = selectedFile();
    if (m_busy || !selected)
        return;
    const auto entry = *selected;
    QString path;
    if (download) {
        path = QFileDialog::getSaveFileName(this, tr("Save Spooled File"),
            entry.name + QStringLiteral(".txt"), tr("Text files (*.txt)"));
        if (path.isEmpty())
            return;
    }
    m_busy = true;
    syncButtons();
    m_status->setText(download ? tr("Saving the spooled file…") : tr("Reading the spooled file…"));
    auto *request = new QFutureWatcher<ibmi::SpoolReadResult>(this);
    connect(request, &QFutureWatcher<ibmi::SpoolReadResult>::finished, this, [this, request, download] {
        const auto result = request->result();
        request->deleteLater();
        m_busy = false;
        if (!result.error.isEmpty()) {
            m_status->setText(result.error);
        } else if (download) {
            m_status->setText(tr("Saved %1 records.").arg(result.records));
        } else {
            m_preview->setPlainText(result.preview);
            m_status->setText(result.truncated ? tr("Showing the first %1 records. Save as Text downloads the entire file.").arg(result.records)
                                              : tr("Showing %1 records.").arg(result.records));
        }
        syncButtons();
    });
    request->setFuture(QtConcurrent::run([auth = credentials(), entry, path] {
        return ibmi::readSpooledFile(auth, entry, path);
    }));
}

} // namespace

void MainWindow::onBrowseSpool() {
    SpoolBrowser dialog(this);
    dialog.exec();
}
