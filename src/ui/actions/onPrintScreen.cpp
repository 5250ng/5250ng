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

#include "ui/main_window.h"
#include "ui/widgets/printer_session_widget.h"

#include <QPainter>
#include <QPrintDialog>
#include <QPrinter>
#include <QtUiStyle/StyledMessageBox.h>

void MainWindow::onPrintScreen() {
    if (!m_displayWidget)
        return;
    // Capture before the print dialog can run a nested event loop and let a
    // host update or a tab change replace the user-selected presentation.
    const QImage image = m_displayWidget->compositeScreenImage();
    if (image.isNull())
        return;

    QPrinter printer(QPrinter::HighResolution);
    printer.setDocName(tr("5250 Screen"));
    printer.setPageOrientation(QPageLayout::Landscape);
    QPrintDialog dialog(&printer, this);
    dialog.setWindowTitle(tr("Print Screen"));
    if (dialog.exec() != QDialog::Accepted)
        return;

    QPainter painter;
    if (!painter.begin(&printer)) {
        qt_ui_style::StyledMessageBox::warning(this, tr("Print Screen"),
                                               tr("The printer could not be opened."));
        return;
    }
    const QSizeF paper = printer.pageRect(QPrinter::DevicePixel).size();
    QSizeF size = image.size();
    size.scale(paper, Qt::KeepAspectRatio);
    const QPointF topLeft((paper.width() - size.width()) / 2,
                          (paper.height() - size.height()) / 2);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(QRectF(topLeft, size), image);
    painter.end();
}

void MainWindow::onNewPrinterSession() {
    auto *printer = new ui::widgets::PrinterSessionWidget(m_currentSession, m_tabWidget);
    auto *session = new Session{};
    session->container = printer;
    session->config = m_currentSession;
    m_sessions.append(session);
    const int index = m_tabWidget->addTab(printer, tr("Printer"));
    addTabCloseButton(index, printer);
    m_tabWidget->setCurrentIndex(index);
    updateEmptyState();
}
