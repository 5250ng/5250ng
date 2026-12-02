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

#include <QFileDialog>
#include <QPointer>
#include <QtUiStyle/StyledMessageBox.h>

void MainWindow::syncHistoryActions(const ui::widgets::Q5250ScreenWidget *display) {
    m_historyBackAction->setEnabled(display && display->canBrowseHistoryBack());
    const bool browsing = display && display->isViewingHistory();
    m_historyForwardAction->setEnabled(browsing);
    m_historyExitAction->setEnabled(browsing);
}

void MainWindow::onHistoryBack() {
    if (m_displayWidget)
        m_displayWidget->historyBack();
}

void MainWindow::onHistoryForward() {
    if (m_displayWidget)
        m_displayWidget->historyForward();
}

void MainWindow::onHistoryExit() {
    if (m_displayWidget && m_displayWidget->isViewingHistory()) {
        m_displayWidget->exitHistoryView();
    }
}

void MainWindow::onExportHistory() {
    const QPointer<ui::widgets::Q5250ScreenWidget> display = m_displayWidget;
    if (!display)
        return;

    if (display->screenHistory()->isEmpty()) {
        qt_ui_style::StyledMessageBox::information(this, "Export History",
                                                  "This tab has no recorded screens.");
        return;
    }
    const QString hostname = m_currentSession.hostname();
    QFileDialog dialog(this, "Export History", {}, "JSON (*.json)");
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setDefaultSuffix("json");
    dialog.selectFile("screen-history.json");
    if (dialog.exec() != QDialog::Accepted || !display)
        return;

    const QString path = dialog.selectedFiles().value(0);
    QString error;
    if (!display->screenHistory()->exportJson(path, hostname, error))
        qt_ui_style::StyledMessageBox::warning(this, "Export History", error);
}

void MainWindow::onImportHistory() {
    const QPointer<ui::widgets::Q5250ScreenWidget> display = m_displayWidget;
    if (!display)
        return;

    const QString path = QFileDialog::getOpenFileName(this, "Import History", {},
                                                     "JSON (*.json)");
    if (path.isEmpty() || !display)
        return;

    QString error;
    if (!display->importHistoryJson(path, error))
        qt_ui_style::StyledMessageBox::warning(this, "Import History", error);
}
