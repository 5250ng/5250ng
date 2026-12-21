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
#include <QDir>
#include <QFileDialog>
#include <QtUiStyle/StyledMessageBox.h>
#include <QPixmap>
#include <QSaveFile>
#include <QWidget>

using namespace core;

/**
 * Capture the visible contents of the current session tab as a PNG.
 *
 * Takes a snapshot before prompting the user for its destination file.
 */
void MainWindow::onTakeScreenshot() {
    if (m_activeIndex < 0 || m_activeIndex >= m_sessions.size()) {
        qt_ui_style::StyledMessageBox::information(this, "Screenshot", "No active session tab to capture.");
        return;
    }
    const auto *session = m_sessions[m_activeIndex];
    const QPixmap pixmap = session->displayWidget
        ? session->displayWidget->grabSessionImage(*session->container) : session->container->grab();
    QString defaultPath = QDir::homePath() + "/tn5250ng-screenshot.png";
    QString fileName = QFileDialog::getSaveFileName(
        this, "Save Screenshot", defaultPath, "PNG Images (*.png)"
    );
    if (fileName.isEmpty()) {
        return;
    }
    QSaveFile file(fileName);
    if (!file.open(QIODevice::WriteOnly) || !pixmap.save(&file, "PNG")
        || !file.flush() || !file.commit()) {
        qt_ui_style::StyledMessageBox::warning(this, "Screenshot", "Failed to save screenshot to the selected file.");
    }
}
