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
#include <QTextCursor>
#include <QTextDocument>
#include <QtTest/QtTest>

class TestAgentMarkdown : public QObject {
    Q_OBJECT

  private slots:
    void angleBracketTextIsPreserved() {
        const QString reply = "Press <Enter> then <F3> to exit, or type <library>/<file>.";
        QTextDocument rendered;
        rendered.setHtml(agent::markdownToHtml(reply, "#333333", "#eeeeee"));
        QCOMPARE(rendered.toPlainText(), reply);
    }

    void tablesCanFollowAnUnseparatedParagraph() {
        const QString table = "| # | Option |\n|---|--------|\n| 1 | User tasks |";
        for (const QString &prefix : {QString(), QString("### Options\n"),
                                     QString("Options\n\n"), QString("Options\n"),
                                     QString("**Options**\r\n")}) {
            const QString html = agent::markdownToHtml(prefix + table, "#333333", "#eeeeee");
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
                fence + '\n' + code + '\n' + fence, "#333333", "#eeeeee",
                [&copied](const QString &snippet) {
                    copied.append(snippet);
                    return QString("copy:test");
                });
            QVERIFY(!html.contains("<table"));
            QCOMPARE(copied, QStringList{code});
        }
    }

    void delimiterLikeBodyRowsStayInTheExistingTable() {
        const QString reply = "| One | Two |\n|---|---|\n| A | B |\n|---|---|";
        const QString html = agent::markdownToHtml(reply, "#333333", "#eeeeee");
        QCOMPARE(html.count("<table"), 1);
        QTextDocument rendered;
        rendered.setHtml(html);
        QVERIFY(rendered.toPlainText().contains("---"));
    }

    void aQuotedFenceDoesNotHideLaterTables() {
        const QString html = agent::markdownToHtml(
            "> ```\n> code\n\nOptions\n| One | Two |\n|---|---|\n| A | B |",
            "#333333", "#eeeeee");
        QVERIFY(html.contains("<table"));
    }

    void indentedTopLevelTablesRenderWithoutChangingNestedFences() {
        const QString directed = "  Options\n  | One | Two |\n  |---|---|\n  | A | B |";
        QVERIFY(agent::markdownToHtml(directed, "#333333", "#eeeeee").contains("<table"));
        QStringList copied;
        const QString fenced = "- list\n    ```\n  Prose\n  | One | Two |\n  |---|---|\n    ```";
        agent::markdownToHtml(fenced, "#333333", "#eeeeee", [&](const QString &snippet) {
            copied.append(snippet);
            return QString("copy:test");
        });
        QCOMPARE(copied, QStringList{QString("Prose\n| One | Two |\n|---|---|")});
    }

    void inlineCodeUsesTheThemeColors() {
        QTextDocument rendered;
        rendered.setHtml(agent::markdownToHtml("Run `DSPJOB` now.", "#172033", "#f0e0d0"));
        const QTextCursor code = rendered.find("DSPJOB");
        QVERIFY(!code.isNull());
        QCOMPARE(code.charFormat().background().color(), QColor("#172033"));
        QCOMPARE(code.charFormat().foreground().color(), QColor("#f0e0d0"));
        const QTextCursor normal = rendered.find("now.");
        QVERIFY(!normal.isNull());
        QVERIFY(normal.charFormat().background().style() == Qt::NoBrush);
    }

    void fencedCodeCopyUsesExactPlainText() {
        QStringList copied;
        const QString html = agent::markdownToHtml(
            "Example\n\n```text\n  a  b\n\n<c>\n```\n", "#172033", "#f0e0d0",
            [&copied](const QString &code) {
                copied.append(code);
                return QStringLiteral("copy:test");
            });
        QCOMPARE(copied, QStringList{QString("  a  b\n\n<c>")});
        QTextDocument rendered;
        rendered.setHtml(html);
        QVERIFY(rendered.toPlainText().contains("Copy"));
        QVERIFY(rendered.toPlainText().contains("  a  b"));
    }

    void adjacentFencesAndIndentedCodeHaveSeparateCopies() {
        QStringList copied;
        agent::markdownToHtml(
            "```text\nfirst\n```\n\n```text\nsecond\n```\n\n    indented\n",
            "#172033", "#f0e0d0", [&copied](const QString &code) {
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
            "#172033", "#f0e0d0", [&copied](const QString &code) {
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
            "#172033", "#f0e0d0", [&copied](const QString &code) {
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
            "#172033", "#f0e0d0", [&copied](const QString &code) {
                copied.append(code);
                return QStringLiteral("copy:test");
            });
        QCOMPARE(copied, (QStringList{"```text\na literal fence\n```", "first", "second"}));
    }

    void onlyMarkdownCreatesLinks() {
        const QString reply = R"(<a href="docs:guide">Literal markup</a> and [guide](https://example.test/guide).)";
        const QString html = agent::markdownToHtml(reply, "#333333", "#eeeeee");
        const QString rawAnchor = QStringLiteral("<a href=\"docs:guide\"");
        const QString markdownAnchor = QStringLiteral("<a href=\"https://example.test/guide\"");
        QVERIFY(!html.contains(rawAnchor));
        QVERIFY(html.contains(markdownAnchor));
        QTextDocument rendered;
        rendered.setHtml(html);
        QVERIFY(rendered.toPlainText().contains("<a href="));
        QVERIFY(rendered.toPlainText().endsWith("and guide."));
    }
};

QTEST_MAIN(TestAgentMarkdown)
#include "test_agent_markdown.moc"
