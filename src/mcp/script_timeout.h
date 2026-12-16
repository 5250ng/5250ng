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

#include <QtGlobal>
#include <climits>

namespace mcp {

class ScriptTimeoutBudget {
  public:
    static constexpr int graceMs = 60000;

    // Replace the previous timer allowance with the amount actually spent
    // waiting and the next scheduled delay. The absolute deadline cannot
    // exceed the maximum duration of the original MCP script timer.
    int schedule(int delayMs, qint64 elapsedMs) {
        if (elapsedMs >= qMin<qint64>(INT_MAX, m_budgetMs + m_delayMs))
            return 0;
        const auto waited = qMin<qint64>(m_delayMs, elapsedMs - m_startedWaitingMs);
        m_budgetMs = qMin<qint64>(INT_MAX, m_budgetMs + waited);
        m_startedWaitingMs = elapsedMs;
        m_delayMs = qMax(0, delayMs);
        const auto deadlineMs = qMin<qint64>(INT_MAX, m_budgetMs + m_delayMs);
        return static_cast<int>(qMax<qint64>(0, deadlineMs - elapsedMs));
    }

  private:
    qint64 m_budgetMs = graceMs;
    qint64 m_startedWaitingMs = 0;
    int m_delayMs = 0;
};

} // namespace mcp
