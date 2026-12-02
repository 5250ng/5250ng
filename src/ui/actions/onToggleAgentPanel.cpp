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

void MainWindow::onToggleAgentPanel() {
    if (m_activeIndex < 0 || m_activeIndex >= m_sessions.size())
        return;

    Session *s = m_sessions[m_activeIndex];
    if (!s || !s->agentPanel || !s->splitter)
        return;

    const bool show = s->agentPanel->isHidden();
    setAgentPanelVisible(s, show);
    persistViewOption(&session::SessionViewOptions::agentPanelVisible, show);
    if (show)
        s->agentPanel->setFocus();
    if (m_agentPanelAction)
        m_agentPanelAction->setChecked(show);
}

void MainWindow::setAgentPanelVisible(Session *session, bool visible) {
    session->agentPanel->setVisible(visible);
    session->splitter->setHandleWidth(visible ? 4 : 0);
    if (visible) {
        // The splitter may not have been laid out when a session first opens.
        session->splitter->setSizes({700, 300});
    }
}
