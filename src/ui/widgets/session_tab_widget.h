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

#include <QTabBar>
#include <QTabWidget>

namespace ui::widgets {

/// Tab bar for the session tabs: QTabWidget gives its tab bar only the
/// width of sizeHint(), the sum of the tab hints, so the tabs stayed packed
/// on the left of an otherwise empty header. Asking for the whole tab widget
/// width lets the expanding tab bar share it among the tabs; when the tabs
/// need more than that, the hint grows past it and the scroll buttons show.
class SessionTabBar : public QTabBar {
  public:
    using QTabBar::QTabBar;

    QSize sizeHint() const override {
        QSize hint = QTabBar::sizeHint();
        if (const QWidget *tabs = parentWidget())
            hint.setWidth(qMax(hint.width(), tabs->width()));
        return hint;
    }
};

/// Session tab widget whose tab header spans its whole width.
class SessionTabWidget : public QTabWidget {
  public:
    explicit SessionTabWidget(QWidget *parent = nullptr) : QTabWidget(parent) {
        setTabBar(new SessionTabBar(this));
        tabBar()->setExpanding(true);
    }
};

} // namespace ui::widgets
