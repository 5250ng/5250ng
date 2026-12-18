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
#include <QLabel>
#include <QStatusBar>

void MainWindow::setupStatusBar() {
    // Status bar is available for transient messages via statusBar()->showMessage()
    // Per-session operator information lives in each tab's footer.
}

void MainWindow::updateOperatorStatus(Session *session) {
    auto *display = session->displayWidget;
    if (!display || !session->kbdStateLabel || !session->connectionStatus)
        return;

    using Connection = tn5250::client::TN5250Client::ConnectionState;
    using Keyboard = ui::widgets::KeyboardState;
    const auto connection = session->connectionStatus->state();
    const bool connected = connection == Connection::Connected;
    const bool liveHost = connected && !session->config.isReplay();
    const bool waitingForHost = !session->config.isReplay() &&
        (connection == Connection::Connecting || connection == Connection::Negotiating ||
         (liveHost && !session->hostAvailable));
    QStringList indicators;
    QStringList descriptions;
    auto add = [&](const QString &indicator, const QString &description) {
        indicators.append(indicator);
        descriptions.append(description);
    };
    if (liveHost && session->hostAvailable)
        add("SA", tr("System available"));

    if (waitingForHost) {
        add("X CLOCK", tr("Waiting for the host connection"));
    } else if (connected) {
        switch (display->keyboardState()) {
        case Keyboard::ErrorLocked: {
            const int error = display->operatorErrorCode();
            add(error ? QStringLiteral("X ERR %1").arg(error, 4, 10, QLatin1Char('0'))
                      : QStringLiteral("X ERR"), tr("Input inhibited by an operator error"));
            break;
        }
        case Keyboard::Locked:
            if (display->awaitingHost())
                add("X CLOCK", tr("Waiting for the host to process input"));
            else
                add("X SYSTEM", tr("The host has locked the keyboard"));
            break;
        case Keyboard::SystemRequest:
            add("SYSREQ", tr("System Request mode"));
            break;
        case Keyboard::Unlocked:
            break;
        }
    }
    if (display->messageWaiting())
        add("MW", tr("Message waiting"));
    if (display->insertMode())
        add("INS", tr("Insert mode"));

    const QString text = descriptions.join(QLatin1Char('\n'));
    session->kbdStateLabel->setText(indicators.join(QStringLiteral("  ")));
    session->kbdStateLabel->setToolTip(text);
    session->kbdStateLabel->setAccessibleDescription(text);
    if (session->videoRecorder)
        session->videoRecorder->screenChanged();
}
