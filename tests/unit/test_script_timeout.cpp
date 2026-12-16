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

#include "mcp/script_timeout.h"
#include <QtTest/QtTest>
#include <climits>

using mcp::ScriptTimeoutBudget;

class TestScriptTimeout : public QObject {
    Q_OBJECT

  private slots:
    void repeatedDelaysAreBudgetedAsTheyRun() {
        ScriptTimeoutBudget budget;
        for (int i = 0; i < 70; ++i)
            QCOMPARE(budget.schedule(1000, i * 1000), 61000);
        QCOMPARE(budget.schedule(0, 70000), 60000);
    }

    void anEarlyWakeReturnsTheUnusedAllowance() {
        ScriptTimeoutBudget budget;
        QCOMPARE(budget.schedule(30000, 0), 90000);
        QCOMPARE(budget.schedule(0, 1000), 60000);
        QCOMPARE(budget.schedule(0, 2000), 59000);
    }

    void anExpiredDeadlineCannotBeExtended() {
        ScriptTimeoutBudget budget;
        QCOMPARE(budget.schedule(0, 0), 60000);
        QCOMPARE(budget.schedule(30000, 60001), 0);
        QCOMPARE(budget.schedule(30000, 60002), 0);
    }

    void absoluteLimitSaturatesAndExpires() {
        ScriptTimeoutBudget budget;
        QCOMPARE(budget.schedule(INT_MAX, 0), INT_MAX);
        QCOMPARE(budget.schedule(INT_MAX, INT_MAX - 1000), 1000);
        QCOMPARE(budget.schedule(INT_MAX, INT_MAX), 0);
        QCOMPARE(budget.schedule(-1, qint64(INT_MAX) + 1), 0);
    }
};

QTEST_MAIN(TestScriptTimeout)
#include "test_script_timeout.moc"
