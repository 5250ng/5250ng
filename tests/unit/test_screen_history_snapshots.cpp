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

#include "core/ebcdic.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer.h"
#include <QtTest/QtTest>

using ui::widgets::Q5250ScreenWidget;

// The screen history keeps one snapshot per screen the host draws, not one
// per character written while drawing it.
class TestScreenHistorySnapshots : public QObject {
    Q_OBJECT

  private slots:
    void oneSnapshotPerScreen() {
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        auto *history = widget.screenHistory();
        history->clear();

        drawScreen(widget, QStringLiteral("FIRST SCREEN"));
        QCOMPARE(history->count(), 1);
        drawScreen(widget, QStringLiteral("SECOND SCREEN"));
        QCOMPARE(history->count(), 2);
        QVERIFY(QString::fromUtf8(history->at(0).cellData).contains("SECOND SCREEN"));
        QVERIFY(QString::fromUtf8(history->at(1).cellData).contains("FIRST SCREEN"));
    }

    void searchNormalizesBlanksAndRespectsRowBoundaries() {
        Q5250ScreenWidget widget;
        auto *buffer = widget.screenBuffer();
        widget.beginHostScreenUpdate();
        buffer->writeChar(0, 0, 0xC1); // A
        buffer->writeChar(0, 1, 0x00); // Null cell
        buffer->writeChar(0, 2, 0xC2); // B
        buffer->writeChar(0, buffer->cols() - 1, 0xE7); // X
        buffer->writeChar(1, 0, 0xE8); // Y
        widget.endHostScreenUpdate();

        const auto *history = widget.screenHistory();
        QCOMPARE(history->search(QStringLiteral("a b")), QVector<int>{0});
        QVERIFY(history->search(QStringLiteral("XY")).isEmpty());
    }

    // Redrawing the same screen adds nothing
    void identicalScreenIsNotRecordedTwice() {
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        widget.screenHistory()->clear();
        drawScreen(widget, QStringLiteral("SAME"));
        QCOMPARE(widget.screenHistory()->count(), 1);
        drawScreen(widget, QStringLiteral("SAME"));
        QCOMPARE(widget.screenHistory()->count(), 1);
    }

    void formattingChangeWithIdenticalTextIsRecorded() {
        Q5250ScreenWidget widget;
        widget.setScreenSize(24, 80);
        auto *buffer = widget.screenBuffer();
        auto *history = widget.screenHistory();

        const auto character = core::EBCDIC::charToEBCDIC('A');
        auto attrs = buffer->attributes(0, 0);
        widget.beginHostScreenUpdate();
        buffer->writeChar(0, 0, character, attrs);
        widget.endHostScreenUpdate();
        QCOMPARE(history->count(), 1);

        attrs.reverse = true;
        widget.beginHostScreenUpdate();
        buffer->writeChar(0, 0, character, attrs);
        widget.endHostScreenUpdate();
        QCOMPARE(history->count(), 2);
        QCOMPARE(history->at(0).cellData, history->at(1).cellData);

        widget.beginHostScreenUpdate();
        buffer->writeChar(0, 0, character, attrs);
        widget.endHostScreenUpdate();
        QCOMPARE(history->count(), 2);
    }

  private:
    // Writes the text cell by cell, as the host data stream does
    static void drawScreen(Q5250ScreenWidget &widget, const QString &text) {
        auto *buf = widget.screenBuffer();
        widget.beginHostScreenUpdate();
        buf->clear();
        for (int i = 0; i < text.size(); ++i)
            buf->writeChar(0, i, core::EBCDIC::charToEBCDIC(text[i]));
        widget.endHostScreenUpdate();
    }
};

QTEST_MAIN(TestScreenHistorySnapshots)
#include "test_screen_history_snapshots.moc"
