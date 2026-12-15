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

#include "agent/markdown_converter.h"

#include <QColor>
#include <QTextBlock>
#include <QTextCursor>
#include <QAbstractTextDocumentLayout>
#include <QPainter>
#include <QTextDocument>
#include <QTextLayout>
#include <QTextList>
#include <QTextTable>
#include <QtTest/QtTest>

static const agent::MarkdownColors testColors{"#333333", "#eeeeee", "#99ccff", "#999999"};

class TestAgentMarkdown : public QObject {
    Q_OBJECT

  private slots:
    void angleBracketTextIsPreserved() {
        const QString reply = "Press <Enter> then <F3> to exit, or type <library>/<file>.";
        QTextDocument rendered;
        rendered.setHtml(agent::markdownToHtml(reply, testColors));
        QCOMPARE(rendered.toPlainText(), reply);
    }

    void tablesCanFollowAnUnseparatedParagraph() {
        const QString table = "| # | Option |\n|---|--------|\n| 1 | User tasks |";
        for (const QString &prefix : {QString(), QString("### Options\n"),
                                     QString("Options\n\n"), QString("Options\n"),
                                     QString("**Options**\r\n")}) {
            const QString html = agent::markdownToHtml(prefix + table, testColors);
            QVERIFY2(html.contains("<table"), qPrintable(html));
            QTextDocument rendered;
            rendered.setHtml(html);
            QVERIFY(rendered.toPlainText().contains("User tasks"));
        }
    }

    void tableLikeCodeIsPreserved() {
        for (const QString &fence : {QString("```"), QString("~~~")}) {
            QStringList copied;
            const QString code = "Options\n| # | Option |\n|---|--------|\n| 1 | User tasks |";
            const QString html = agent::markdownToHtml(
                fence + '\n' + code + '\n' + fence, testColors,
                [&copied](const QString &snippet) {
                    copied.append(snippet);
                    return QString("copy:test");
                });
            QTextDocument rendered;
            rendered.setHtml(html);
            const auto *box = rendered.find("Options").currentTable();
            QVERIFY(box);
            QCOMPARE(box->rows(), 1);
            QVERIFY(rendered.toPlainText().contains(code));
            QCOMPARE(copied, QStringList{code});
        }
    }

    void delimiterLikeBodyRowsStayInTheExistingTable() {
        const QString reply = "| One | Two |\n|---|---|\n| A | B |\n|---|---|";
        const QString html = agent::markdownToHtml(reply, testColors);
        QCOMPARE(html.count("<table"), 1);
        QTextDocument rendered;
        rendered.setHtml(html);
        QVERIFY(rendered.toPlainText().contains("---"));
    }

    void aQuotedFenceDoesNotHideLaterTables() {
        const QString html = agent::markdownToHtml(
            "> ```\n> code\n\nOptions\n| One | Two |\n|---|---|\n| A | B |",
            testColors);
        QVERIFY(html.contains("<table"));
    }

    void indentedTopLevelTablesRenderWithoutChangingNestedFences() {
        const QString directed = "  Options\n  | One | Two |\n  |---|---|\n  | A | B |";
        QVERIFY(agent::markdownToHtml(directed, testColors).contains("<table"));
        QStringList copied;
        const QString fenced = "- list\n    ```\n  Prose\n  | One | Two |\n  |---|---|\n    ```";
        agent::markdownToHtml(fenced, testColors, [&](const QString &snippet) {
            copied.append(snippet);
            return QString("copy:test");
        });
        QCOMPARE(copied, QStringList{QString("Prose\n| One | Two |\n|---|---|")});
    }

    void inlineCodeUsesTheThemeColors() {
        QTextDocument rendered;
        rendered.setHtml(agent::markdownToHtml("Run `DSPJOB` now.", {"#172033", "#f0e0d0", {}, {}}));
        const QTextCursor code = rendered.find("DSPJOB");
        QVERIFY(!code.isNull());
        QCOMPARE(code.charFormat().background().color(), QColor("#172033"));
        QCOMPARE(code.charFormat().foreground().color(), QColor("#f0e0d0"));
        const QTextCursor normal = rendered.find("now.");
        QVERIFY(!normal.isNull());
        QVERIFY(normal.charFormat().background().style() == Qt::NoBrush);
    }

    void fencedCodeHasPaddingAndAnExactCopyLink() {
        const QString firstLine = QStringLiteral("  a  b ") + QStringLiteral("wrapped code ").repeated(5).trimmed();
        const QString snippet = firstLine + QStringLiteral("\n\n<c>");
        QTextImageFormat icon;
        icon.setName(QStringLiteral("agent-icon:/copy.svg"));
        icon.setWidth(16);
        icon.setHeight(16);
        icon.setProperty(QTextFormat::ImageTitle, QStringLiteral("Copy code"));

        QStringList copied;
        const QString html = agent::markdownToHtml(
            QStringLiteral("Example\n\n```text\n%1\n```\n").arg(snippet), testColors,
            [&copied](const QString &code) {
                copied.append(code);
                return QStringLiteral("agent-copy:test");
            }, icon);
        QCOMPARE(copied, QStringList{snippet});
        QTextDocument rendered;
        rendered.setHtml(html);
        rendered.setTextWidth(220);
        QVERIFY(rendered.toPlainText().contains(snippet));
        QVERIFY(!rendered.toPlainText().contains("Copy"));
        const auto code = rendered.find("a  b");
        auto *box = code.currentTable();
        QVERIFY(box);
        QCOMPARE(box->format().background().color(), QColor(testColors.codeBackground));
        QCOMPARE(box->format().cellPadding(), qreal(8));
        QCOMPARE(code.charFormat().foreground().color(), QColor(testColors.codeText));
        QCOMPARE(rendered.find("<c>").currentTable(), box);

        // Qt's table frame bounds start at the first cell's text origin.
        // Measure the actual background edge in the painted document.
        QImage painted(rendered.size().toSize(), QImage::Format_RGB32);
        painted.fill(Qt::white);
        QPainter painter(&painted);
        rendered.drawContents(&painter);
        painter.end();
        const int boxLeft = qRound(rendered.documentMargin());
        int boxTop = 0;
        while (boxTop < painted.height() && painted.pixelColor(boxLeft, boxTop) != QColor(testColors.codeBackground))
            ++boxTop;
        QVERIFY(boxTop < painted.height());
        int boxEnd = boxTop;
        while (boxEnd < painted.height() && painted.pixelColor(boxLeft, boxEnd) == QColor(testColors.codeBackground))
            ++boxEnd;

        const auto lineBounds = rendered.documentLayout()->blockBoundingRect(code.block());
        const auto *layout = code.block().layout();
        QVERIFY(layout->lineCount() > 1);
        for (int line = 0; line < layout->lineCount(); ++line)
            QVERIFY(lineBounds.left() + layout->lineAt(line).x() - boxLeft >= 8);
        QCOMPARE(qRound(lineBounds.top()) - boxTop, 8);
        const auto lastLine = rendered.documentLayout()->blockBoundingRect(rendered.find("<c>").block());
        QCOMPARE(boxEnd - qRound(lastLine.bottom()), 8);

        const auto copy = box->cellAt(0, 1).firstCursorPosition().block().begin().fragment().charFormat();
        QCOMPARE(copy.anchorHref(), QStringLiteral("agent-copy:test"));
        QVERIFY(copy.isImageFormat());
        QCOMPARE(copy.toImageFormat().name(), QStringLiteral("agent-icon:/copy.svg"));
        QCOMPARE(copy.toImageFormat().width(), qreal(16));
        QCOMPARE(copy.stringProperty(QTextFormat::ImageTitle), QStringLiteral("Copy code"));
    }

    void tableHeaderUsesTheCodeSurface() {
        QTextDocument rendered;
        rendered.setHtml(agent::markdownToHtml("| Option | Action |\n|---|---|\n| F3 | Exit |", testColors));
        const auto *table = rendered.find("Option").currentTable();
        QVERIFY(table);
        QCOMPARE(table->format().headerRowCount(), 1);
        QCOMPARE(table->cellAt(0, 0).format().background().color(), QColor(testColors.codeBackground));
        QCOMPARE(table->cellAt(1, 0).format().background().style(), Qt::NoBrush);
    }

    void adjacentFencesAndIndentedCodeHaveSeparateCopies() {
        QStringList copied;
        agent::markdownToHtml(
            "```text\nfirst\n```\n\n```text\nsecond\n```\n\n    indented\n",
            {"#172033", "#f0e0d0", {}, {}}, [&copied](const QString &code) {
                copied.append(code);
                return QStringLiteral("copy:test");
            });
        QCOMPARE(copied, (QStringList{"first", "second", "indented"}));
    }

    void aLiteralFenceDoesNotMergeLaterCodeBlocks() {
        QStringList copied;
        agent::markdownToHtml(
            "    ```text\n    a literal fence\n    ```\n\n"
            "```text\nfirst\n```\n\n```text\nsecond\n```\n",
            {"#172033", "#f0e0d0", {}, {}}, [&copied](const QString &code) {
                copied.append(code);
                return QStringLiteral("copy:test");
            });
        QCOMPARE(copied, (QStringList{"```text\na literal fence\n```", "first", "second"}));
    }

    void unclosedLiteralFenceDoesNotHideLaterFenceBoundaries() {
        QStringList copied;
        agent::markdownToHtml(
            "    ~~~text\n    a literal fence\n\n"
            "```text\nfirst\n```\n\n```text\nsecond\n```\n",
            {"#172033", "#f0e0d0", {}, {}}, [&copied](const QString &code) {
                copied.append(code);
                return QStringLiteral("copy:test");
            });
        QCOMPARE(copied, (QStringList{"~~~text\na literal fence", "first", "second"}));
    }

    void literalAndNestedFenceCanUseIdenticalMarkers() {
        QStringList copied;
        agent::markdownToHtml(
            "    ```text\n    a literal fence\n    ```\n\n"
            "100. list\n\n     ```text\n     first\n     ```\n\n"
            "     ```text\n     second\n     ```\n",
            {"#172033", "#f0e0d0", {}, {}}, [&copied](const QString &code) {
                copied.append(code);
                return QStringLiteral("copy:test");
            });
        QCOMPARE(copied, (QStringList{"```text\na literal fence\n```", "first", "second"}));
    }

    void quotedFenceDoesNotMergeLaterCodeBoxes() {
        QStringList copied;
        const QString html = agent::markdownToHtml(
            "> ```text\n> first\n\n~~~text\nsecond\n~~~\n~~~text\nthird\n~~~", testColors,
            [&](const QString &code) {
                copied.append(code);
                return QStringLiteral("copy:test");
            });
        QCOMPARE(copied, (QStringList{"first", "second", "third"}));
        QCOMPARE(html.count("<table"), 3);
    }

    void adjacentQuotedFencesKeepTheirOwnCode() {
        for (const auto &reply : {
                 QStringLiteral("> ```text\n> > ```\n> first\n> ```\n> ```text\n> second\n> ```"),
                 QStringLiteral("- > ```text\n  > > ```\n  > first\n  > ```\n"
                                "  > ```text\n  > second\n  > ```\n- other"),
             }) {
            QStringList copied;
            const QString html = agent::markdownToHtml(reply, testColors, [&](const QString &code) {
                copied.append(code);
                return QStringLiteral("copy:test");
            });
            QCOMPARE(copied, (QStringList{"> ```\nfirst", "second"}));
            QCOMPARE(html.count("<table"), 2);
        }
    }

    void aFencedListItemPreservesItsSiblings() {
        QStringList copied;
        QTextDocument rendered;
        rendered.setHtml(agent::markdownToHtml(
            "1. ```text\n   first\n   ```\n2. ```text\n   second\n   ```\n3. `last`", testColors,
            [&](const QString &code) {
                copied.append(code);
                return QStringLiteral("copy:test");
            }));
        QCOMPARE(copied, (QStringList{"first", "second"}));
        const auto last = rendered.find("last");
        QVERIFY(!last.currentTable());
        QVERIFY(last.block().textList());
        QCOMPARE(last.block().textList()->itemNumber(last.block()), 2);
    }

    void onlyMarkdownCreatesLinks() {
        const QString reply = R"(<a href="docs:guide">Literal markup</a> and [the guide](https://example.test/guide).)";
        const QString html = agent::markdownToHtml(reply, testColors);
        const QString rawAnchor = QStringLiteral("<a href=\"docs:guide\"");
        const QString markdownAnchor = QStringLiteral("<a href=\"https://example.test/guide\"");
        QVERIFY(!html.contains(rawAnchor));
        QVERIFY(html.contains(markdownAnchor));
        QTextDocument rendered;
        rendered.setHtml(html);
        QVERIFY(rendered.toPlainText().contains("<a href="));
        QVERIFY(rendered.toPlainText().endsWith("and the guide."));
        const auto guide = rendered.find("the guide");
        QCOMPARE(guide.charFormat().foreground().color(), QColor(testColors.link));
        QVERIFY(guide.charFormat().fontUnderline());
    }
};

QTEST_MAIN(TestAgentMarkdown)
#include "test_agent_markdown.moc"
