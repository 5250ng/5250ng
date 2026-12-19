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

#include <QBuffer>
#include <QPainter>
#include <QPdfWriter>
#include <QPrintDialog>
#include <QPrinter>
#include <QSaveFile>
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

    const QSizeF paper = printer.pageRect(QPrinter::DevicePixel).size();
    QSizeF size = image.size();
    size.scale(paper, Qt::KeepAspectRatio);
    const QPointF topLeft((paper.width() - size.width()) / 2,
                          (paper.height() - size.height()) / 2);
    const auto drawPage = [&](QPaintDevice &device, const QImage &screen) {
        QPainter painter;
        if (!painter.begin(&device))
            return false;
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(QRectF(topLeft, size), screen);
        return painter.end();
    };

    if (printer.outputFormat() == QPrinter::PdfFormat && !printer.outputFileName().isEmpty()) {
        // Finish the PDF before opening a destination. The PDF engine does
        // not expose short writes through QPainter's result.
        QBuffer pdf;
        bool rendered = false;
        if (pdf.open(QIODevice::WriteOnly)) {
            QPdfWriter writer(&pdf);
            writer.setTitle(printer.docName());
            writer.setResolution(printer.resolution());
            QImage screen = image;
            if (printer.colorMode() == QPrinter::GrayScale) {
                screen = image.convertToFormat(QImage::Format_ARGB32);
                for (int y = 0; y < screen.height(); ++y) {
                    auto *row = reinterpret_cast<QRgb *>(screen.scanLine(y));
                    for (int x = 0; x < screen.width(); ++x) {
                        const int gray = qGray(row[x]);
                        row[x] = qRgba(gray, gray, gray, qAlpha(row[x]));
                    }
                }
            }
            if (!screen.isNull() && writer.setPageLayout(printer.pageLayout()))
                rendered = drawPage(writer, screen);
        }
        const QByteArray &bytes = pdf.data();
        QSaveFile file(printer.outputFileName());
        if (!rendered || bytes.isEmpty() || !file.open(QIODevice::WriteOnly)
            || file.write(bytes) != bytes.size() || !file.flush() || !file.commit()) {
            qt_ui_style::StyledMessageBox::warning(this, tr("Print Screen"),
                                                   tr("Could not save the screen as a PDF."));
        }
        return;
    }

    if (!drawPage(printer, image) || printer.printerState() == QPrinter::Error
        || printer.printerState() == QPrinter::Aborted) {
        qt_ui_style::StyledMessageBox::warning(this, tr("Print Screen"),
                                               tr("The screen could not be printed."));
    }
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
