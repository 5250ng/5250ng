// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ui/main_window.h"
#include "ui/dialogs/barcode_scan_dialog.h"
#include <QPointer>
#include <QScopeGuard>
#include <QtUiStyle/StyledMessageBox.h>

void MainWindow::onScanBarcode() {
    const QPointer<ui::widgets::Q5250ScreenWidget> display(m_displayWidget);
    if (!display || !display->acceptsInput(core::MappedAction::None)) {
        qt_ui_style::StyledMessageBox::information(this, tr("Scan Barcode"), tr("The terminal is not accepting input."));
        return;
    }
    const QPoint targetPosition = display->screenBuffer()->cursorPosition();
    bool screenChanged = false;
    const auto connection = connect(display, &ui::widgets::Q5250ScreenWidget::screenContentsChanged,
                                    this, [&] { screenChanged = true; });
    const auto disconnectScan = qScopeGuard([&] { disconnect(connection); });
    const auto scan = ui::widgets::scanBarcode(this);
    if (scan.text.isEmpty())
        return;
    if (!display || display != m_displayWidget || screenChanged ||
        display->screenBuffer()->cursorPosition() != targetPosition) {
        qt_ui_style::StyledMessageBox::information(this, tr("Scan Barcode"),
            tr("The terminal screen changed. Position the cursor and scan again."));
        return;
    }
    const auto error = display->enterBarcode(scan.text, scan.completion);
    if (!error.isEmpty())
        qt_ui_style::StyledMessageBox::information(this, tr("Scan Barcode"), error);
}
