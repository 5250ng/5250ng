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

#include "core/match_replace_engine.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"

#include <QApplication>
#include <QClipboard>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/resource.h>
#endif

using core::CodePage;
using ui::widgets::CellAttributes;
using ui::widgets::Q5250ScreenWidget;
using ui::widgets::ScreenCell;

class TestHistoryJson : public QObject {
    Q_OBJECT

  private:
    // Create a completed presentation using the same API as the host.
    static void record(Q5250ScreenWidget &widget, uint8_t character) {
        widget.beginHostScreenUpdate();
        widget.screenBuffer()->writeChar(0, 0, character);
        widget.endHostScreenUpdate();
    }

    static QJsonObject readJson(const QString &path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return {};
        return QJsonDocument::fromJson(file.readAll()).object();
    }

    static bool writeFile(const QString &path, const QByteArray &data) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
    }

  private slots:
    void roundTripMixedScreensAndBrowse() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("host-history.json");
        Q5250ScreenWidget source;

        source.beginHostScreenUpdate();
        CellAttributes attrs;
        attrs.color = 6;
        attrs.reverse = attrs.blink = attrs.underline = attrs.protected_field = attrs.colSep = true;
        source.screenBuffer()->writeChar(0, 0, 0xC1, attrs);
        attrs.nonDisplay = true;
        source.screenBuffer()->writeChar(0, 1, 0xE2, attrs);
        source.screenBuffer()->setCursorPosition(2, 3);
        source.endHostScreenUpdate();

        source.setCodePage(CodePage::ID::CP273);
        source.beginHostScreenUpdate();
        source.setScreenSize(27, 132);
        QImage graphics(64, 32, QImage::Format_RGB32);
        graphics.fill(Qt::cyan);
        source.setGddmGraphicsPlane(graphics, true);
        source.screenBuffer()->writeChar(0, 0, 0x4A); // Ä in CP273, ¢ in CP037
        source.endHostScreenUpdate();

        QString error;
        QVERIFY2(source.screenHistory()->exportJson(path, "example.test", error), qPrintable(error));
        const auto root = readJson(path);
        QCOMPARE(root.value("format").toString(), QString("5250ng-screen-history"));
        QCOMPARE(root.value("version").toInt(), 1);
        QCOMPARE(root.value("hostname").toString(), QString("example.test"));
        const auto screens = root.value("snapshots").toArray();
        QCOMPARE(screens.size(), 2);
        const auto oldest = screens.at(0).toObject();
        QCOMPARE(oldest.value("rows").toInt(), 24);
        QCOMPARE(oldest.value("cols").toInt(), 80);
        QCOMPARE(oldest.value("text").toString().split('\n').size(), 24);
        QVERIFY(oldest.value("text").toString().startsWith("A "));
        const auto cells = oldest.value("cells").toArray();
        QCOMPARE(cells.size(), 24 * 80);
        QCOMPARE(cells.at(0).toObject().value("character").toInt(), 0xC1);
        QCOMPARE(cells.at(1).toObject().value("character").toInt(), 0x40);
        QVERIFY(cells.at(1).toObject().value("nonDisplay").toBool());
        const auto newest = screens.at(1).toObject();
        QCOMPARE(newest.value("rows").toInt(), 27);
        QCOMPARE(newest.value("cols").toInt(), 132);
        QVERIFY(!newest.value("graphicsPlane").toString().isEmpty());

        core::MatchReplaceEngine overlay;
        Q5250ScreenWidget target;
        target.setCursorEnabled(false);
        record(target, 0xD3); // Live screen stays independent of imported history
        target.screenBuffer()->setField(0, 1, 3, false);
        QVERIFY2(target.importHistoryJson(path, error), qPrintable(error));
        QCOMPARE(target.screenHistory()->count(), 2);
        QCOMPARE(target.screenBuffer()->character(0, 0), uint8_t(0xD3));
        QVERIFY(!target.isViewingHistory());
        const auto &last = target.screenHistory()->at(0);
        QCOMPARE(last.timestamp, source.screenHistory()->at(0).timestamp);
        QCOMPARE(last.codePage, CodePage::ID::CP273);
        QCOMPARE(last.graphicsPlane.size(), graphics.size());
        QCOMPARE(last.graphicsPlane.pixelColor(0, 0), QColor(Qt::cyan));

        const auto &first = target.screenHistory()->at(1);
        QCOMPARE(first.cursorRow, 2);
        QCOMPARE(first.cursorCol, 3);
        const auto *rawCells = reinterpret_cast<const ScreenCell *>(first.rawCells.constData());
        QCOMPARE(int(rawCells[0].attributes.color), 6);
        QVERIFY(rawCells[0].attributes.reverse);
        QVERIFY(rawCells[0].attributes.blink);
        QVERIFY(rawCells[0].attributes.underline);
        QVERIFY(rawCells[0].attributes.protected_field);
        QVERIFY(rawCells[0].attributes.colSep);
        QVERIFY(rawCells[1].attributes.nonDisplay);
        QCOMPARE(rawCells[1].character, uint8_t(0x40));

        target.historyBack(); // Even if there was a live record before import.
        QCOMPARE(target.historyIndex(), 0);
        const auto importedImage = target.grab().toImage();
        core::MatchReplaceRule rule;
        rule.pattern = "L";
        rule.replacement = "W";
        overlay.setRules({rule});
        overlay.setEnabled(true);
        target.setMatchReplaceEngine(&overlay);
        target.refreshMatchReplaceOverlay();
        QVERIFY(overlay.hasOverlay(0, 0)); // Overlay of the live screen.
        target.setShowInputFields(true);
        QCOMPARE(target.grab().toImage(), importedImage);
        target.selectAll();
        target.copySelection();
        QVERIFY(QApplication::clipboard()->text().startsWith(QChar(0x00C4)));
        target.historyBack();
        QCOMPARE(target.historyIndex(), 1);
        target.historyForward();
        QCOMPARE(target.historyIndex(), 0);
        target.historyForward();
        QVERIFY(!target.isViewingHistory());
        QCOMPARE(target.screenBuffer()->character(0, 0), uint8_t(0xD3));
    }

#ifdef Q_OS_UNIX
    void shortWritePreservesExistingExport() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("history.json");

        Q5250ScreenWidget widget;
        record(widget, 0xC1);
        QString error;
        QVERIFY2(widget.screenHistory()->exportJson(path, "example.test", error), qPrintable(error));
        QFile original(path);
        QVERIFY(original.open(QIODevice::ReadOnly));
        const QByteArray expected = original.readAll();
        original.close();
        QVERIFY(expected.size() > 3);

        struct rlimit originalLimit;
        QCOMPARE(getrlimit(RLIMIT_FSIZE, &originalLimit), 0);
        const struct rlimit shortLimit{static_cast<rlim_t>(expected.size() - 3),
                                       originalLimit.rlim_max};
        auto previousHandler = std::signal(SIGXFSZ, SIG_IGN);
        QVERIFY(previousHandler != SIG_ERR);
        const int limited = setrlimit(RLIMIT_FSIZE, &shortLimit);
        const bool exported = limited == 0
            && widget.screenHistory()->exportJson(path, "example.test", error);
        const int restored = setrlimit(RLIMIT_FSIZE, &originalLimit);
        std::signal(SIGXFSZ, previousHandler);

        QCOMPARE(limited, 0);
        QCOMPARE(restored, 0);
        QVERIFY(!exported);
        QVERIFY(!error.isEmpty());
        QVERIFY(original.open(QIODevice::ReadOnly));
        QCOMPARE(original.readAll(), expected);
    }
#endif

    void preservesImportedHostnameUntilImportedScreensAreEvicted() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto imported = directory.filePath("imported.json");
        const auto exported = directory.filePath("exported.json");
        Q5250ScreenWidget source;
        record(source, 0xC1);

        QString error;
        QVERIFY2(source.screenHistory()->exportJson(imported, "archived.test", error), qPrintable(error));
        Q5250ScreenWidget target;
        auto *history = target.screenHistory();
        history->setMaxDepth(2);
        QVERIFY2(target.importHistoryJson(imported, error), qPrintable(error));

        QVERIFY2(history->exportJson(exported, "current.test", error), qPrintable(error));
        QCOMPARE(readJson(exported).value("hostname").toString(), QString("archived.test"));

        record(target, 0xC2);
        QCOMPARE(history->count(), 2);
        QVERIFY2(history->exportJson(exported, "current.test", error), qPrintable(error));
        const auto mixed = readJson(exported);
        QVERIFY(mixed.value("hostname").isString());
        QVERIFY(mixed.value("hostname").toString().isEmpty());

        record(target, 0xC3);
        QCOMPARE(history->count(), 2);
        QVERIFY2(history->exportJson(exported, "current.test", error), qPrintable(error));
        QCOMPARE(readJson(exported).value("hostname").toString(), QString("current.test"));
    }

    void rejectsInvalidFilesWithoutReplacingHistory_data() {
        QTest::addColumn<QString>("part");
        QTest::newRow("malformed document") << QString("json");
        QTest::newRow("newer version") << QString("version");
        QTest::newRow("cell count") << QString("cells");
        QTest::newRow("out of range cursor") << QString("cursorRow");
        QTest::newRow("invalid graphics") << QString("graphicsPlane");
    }

    void rejectsInvalidFilesWithoutReplacingHistory() {
        QFETCH(QString, part);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("history.json");

        Q5250ScreenWidget widget;
        record(widget, 0xC1);
        record(widget, 0xC2);
        widget.historyBack();
        const int viewed = widget.historyIndex();
        QCOMPARE(viewed, 1);
        QString error;
        QVERIFY2(widget.screenHistory()->exportJson(path, "example.test", error), qPrintable(error));
        auto root = readJson(path);
        QVERIFY(!root.isEmpty());

        if (part == "json") {
            QVERIFY(writeFile(path, "{"));
        } else {
            if (part == "version") {
                root["version"] = 2;
            } else {
                auto screens = root.value("snapshots").toArray();
                auto latest = screens.at(1).toObject();
                if (part == "cells")
                    latest[part] = QJsonArray{};
                else if (part == "cursorRow")
                    latest[part] = 100;
                else
                    latest[part] = "not-valid-base64!";
                screens[1] = latest;
                root["snapshots"] = screens;
            }
            QVERIFY(writeFile(path, QJsonDocument(root).toJson()));
        }

        QVERIFY(!widget.importHistoryJson(path, error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(widget.historyIndex(), viewed);
        QCOMPARE(widget.screenHistory()->count(), 2);
        QVERIFY(widget.screenHistory()->at(0).cellData.startsWith('B'));
        QVERIFY(widget.screenHistory()->at(1).cellData.startsWith('A'));
    }

    void keepsNewestEntriesAndMasksImportedHiddenText() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("history.json");

        Q5250ScreenWidget source;
        record(source, 0xC1);
        record(source, 0xC2);
        record(source, 0xC3);
        QString error;
        QVERIFY2(source.screenHistory()->exportJson(path, "example.test", error), qPrintable(error));
        auto root = readJson(path);
        auto screens = root.value("snapshots").toArray();
        QCOMPARE(screens.size(), 3);
        auto last = screens.at(2).toObject();
        auto cells = last.value("cells").toArray();
        auto hidden = cells.at(0).toObject();
        hidden["nonDisplay"] = true;
        cells[0] = hidden;
        last["cells"] = cells;
        last["text"] = "PRIVATE TEXT";
        screens[2] = last;
        root["snapshots"] = screens;
        QVERIFY(writeFile(path, QJsonDocument(root).toJson()));

        core::ScreenHistory loaded(2);
        QVERIFY2(loaded.importJson(path, error), qPrintable(error));
        QCOMPARE(loaded.count(), 2);
        QVERIFY(loaded.at(1).cellData.startsWith('B'));
        QVERIFY(loaded.at(0).cellData.startsWith(' '));
        QVERIFY(loaded.search("PRIVATE TEXT").isEmpty());
        const auto *raw = reinterpret_cast<const ScreenCell *>(loaded.at(0).rawCells.constData());
        QVERIFY(raw[0].attributes.nonDisplay);
        QCOMPARE(raw[0].character, uint8_t(0x40));
    }
};

QTEST_MAIN(TestHistoryJson)
#include "test_history_json.moc"
