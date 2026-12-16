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

#include "ui/main_window.h"

#include <QSettings>

namespace {

constexpr auto dockStateKey = "Display/keypadDockState";
constexpr auto hiddenKeysKey = "Display/keypadHiddenKeys";

} // namespace

void MainWindow::setupKeypadBar(QMenu *viewMenu) {
    m_keypadBar = new QToolBar(tr("Keypad Bar"), this);
    m_keypadBar->setObjectName(QStringLiteral("keypadBar"));
    m_keypadBar->setAccessibleName(tr("5250 command keypad"));
    m_keypadBar->setToolButtonStyle(Qt::ToolButtonTextOnly);
    addToolBar(Qt::BottomToolBarArea, m_keypadBar);
    m_keypadBar->hide();

    auto *toggle = m_keypadBar->toggleViewAction();
    toggle->setObjectName(QStringLiteral("showKeypadBar"));
    viewMenu->addAction(toggle);
    auto *keysMenu = viewMenu->addMenu(tr("Configure Keypad"));
    auto *commandMenu = keysMenu->addMenu(tr("Command Keys"));
    auto *firstFunctionMenu = keysMenu->addMenu(tr("PF1–PF12"));
    auto *secondFunctionMenu = keysMenu->addMenu(tr("PF13–PF24"));

    QSettings settings;
    const auto hiddenKeys = settings.value(hiddenKeysKey).toStringList();
    using core::MappedAction;
    auto addKey = [this, &hiddenKeys](MappedAction key, const QString &label, QMenu *menu) {
        const QString name = core::KeyboardMapping::actionName(key);
        auto *action = m_keypadBar->addAction(label, this, [this, key] {
            if (key == MappedAction::Print && m_displayWidget && m_displayWidget->requestLocalPrint(true))
                return;
            if (keypadAcceptsInput(key))
                m_displayWidget->dispatchMappedAction(key);
        });
        action->setObjectName(QStringLiteral("keypad%1").arg(name));
        action->setVisible(!hiddenKeys.contains(name));
        m_keypadActions.append({key, action});

        auto *shown = menu->addAction(label);
        shown->setObjectName(QStringLiteral("showKeypad%1").arg(name));
        shown->setCheckable(true);
        shown->setChecked(action->isVisible());
        connect(shown, &QAction::toggled, action, [name, action](bool visible) {
            action->setVisible(visible);
            QSettings settings;
            auto hidden = settings.value(hiddenKeysKey).toStringList();
            if (visible)
                hidden.removeAll(name);
            else if (!hidden.contains(name))
                hidden.append(name);
            settings.setValue(hiddenKeysKey, hidden);
        });
    };

    addKey(MappedAction::Enter, tr("Enter"), commandMenu);
    addKey(MappedAction::Attn, tr("Attn"), commandMenu);
    addKey(MappedAction::SysReq, tr("SysReq"), commandMenu);
    addKey(MappedAction::Reset, tr("Reset"), commandMenu);
    addKey(MappedAction::Help, tr("Help"), commandMenu);
    addKey(MappedAction::Print, tr("Print"), commandMenu);
    addKey(MappedAction::Clear, tr("Clear"), commandMenu);
    addKey(MappedAction::FieldExit, tr("Field Exit"), commandMenu);
    addKey(MappedAction::FieldPlus, tr("Field +"), commandMenu);
    addKey(MappedAction::FieldMinus, tr("Field −"), commandMenu);

    for (int i = 0; i < 24; ++i) {
        const auto key = static_cast<MappedAction>(static_cast<int>(MappedAction::PF1) + i);
        addKey(key, core::KeyboardMapping::actionName(key), i < 12 ? firstFunctionMenu : secondFunctionMenu);
    }

    const QByteArray dockState = settings.value(dockStateKey).toByteArray();
    if (!dockState.isEmpty())
        restoreState(dockState);
}

void MainWindow::saveKeypadBarState() const {
    QSettings().setValue(dockStateKey, saveState());
}

bool MainWindow::keypadAcceptsInput(core::MappedAction action) const {
    if (m_activeIndex < 0 || m_activeIndex >= m_sessions.size())
        return false;
    const auto *session = m_sessions[m_activeIndex];
    if (action == core::MappedAction::Print && session->displayWidget->requestLocalPrint(false))
        return true;
    using State = tn5250::client::TN5250Client::ConnectionState;
    return session->connectionStatus->state() == State::Connected &&
           !session->config.isReplay() && !session->displayWidget->isReadOnly() &&
           session->displayWidget->acceptsInput(action);
}

void MainWindow::updateKeypadActions() {
    for (const auto &[key, action] : std::as_const(m_keypadActions))
        action->setEnabled(keypadAcceptsInput(key));
}
