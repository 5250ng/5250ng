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

#pragma once

#include <QSettings>
#include <QString>

namespace ui::themes {

inline QString automaticAppTheme() {
    return QStringLiteral("automatic");
}

// Keep the selected policy separate from the effective light or dark theme.
inline QString savedAppTheme() {
    return QSettings().value(QStringLiteral("Appearance/theme"), automaticAppTheme()).toString();
}

inline void saveAppTheme(const QString &name) {
    QSettings().setValue(QStringLiteral("Appearance/theme"), name);
}

} // namespace ui::themes
