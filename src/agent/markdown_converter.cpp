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

#include "markdown_converter.h"
#include <QColor>
#include <QRegularExpression>
#include <QSet>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFrame>

namespace agent {

static const QRegularExpression codeFence(QStringLiteral(
    "^([\\t ]*(?:>[\\t ]*)*(?:(?:[-+*]|[0-9]+[.)])[\\t ]+)?)"
    "(`{3,}|~{3,})([^\\r]*)\\r?$"));

static bool indentedHeaderIsProse(const QString &markdown, qsizetype position,
                                  QTextDocument::MarkdownFeatures features) {
    // Ask Qt about the same source position. A two-space header can also
    // be literal code within a fenced list item.
    QString marker = QStringLiteral("5250ngTableHeader");
    while (markdown.contains(marker))
        marker += QLatin1Char('x');
    QString tagged = markdown;
    tagged.insert(position, marker);
    QTextDocument original;
    original.setMarkdown(tagged, features);
    const auto location = original.find(marker);
    if (location.isNull() || location.currentTable())
        return false;
    const auto format = location.blockFormat();
    return !format.nonBreakableLines() && !format.hasProperty(QTextFormat::BlockCodeLanguage);
}

// md4c requires a blank line before a table that interrupts a paragraph.
static QString separateTablesFromParagraphs(const QString &markdown,
                                            QTextDocument::MarkdownFeatures features) {
    static const QRegularExpression tableDelimiter(QStringLiteral(
        R"(^ {0,3}\|?[ \t]*:?-+:?[ \t]*(?:\|[ \t]*:?-+:?[ \t]*)*\|?[ \t]*\r?$)"));
    static const QRegularExpression topLevelFence(QStringLiteral(
        "^ {0,3}(`{3,}|~{3,})([^\r]*)\r?$"));
    const auto lines = markdown.split(QLatin1Char('\n'));
    QStringList separated;
    QString openingFence;
    bool inTable = false;
    qsizetype offset = 0;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const auto &line = lines.at(i);
        const auto start = offset;
        offset += line.size() + 1;
        const auto fence = topLevelFence.match(line);
        if (fence.hasMatch()) {
            const QString marker = fence.captured(1);
            const QString info = fence.captured(2).trimmed();
            if (openingFence.isEmpty()) {
                if (marker.front() != QLatin1Char('`') || !info.contains(marker.front()))
                    openingFence = marker;
            } else if (marker.front() == openingFence.front() &&
                       marker.size() >= openingFence.size() && info.isEmpty()) {
                openingFence.clear();
            }
            inTable = false;
        } else if (openingFence.isEmpty()) {
            if (!line.contains(QLatin1Char('|')))
                inTable = false;
            qsizetype indent = 0;
            while (indent < line.size() && line.at(indent) == QLatin1Char(' '))
                ++indent;
            if (!inTable && indent <= 3 && indent < line.size() && !line.at(indent).isSpace() &&
                line.contains(QLatin1Char('|')) && i + 1 < lines.size() &&
                tableDelimiter.match(lines.at(i + 1)).hasMatch()) {
                QTextDocument candidate;
                candidate.setMarkdown(line + QLatin1Char('\n') + lines.at(i + 1), features);
                const auto frames = candidate.rootFrame()->childFrames();
                if (!frames.isEmpty() && frames.constFirst()->frameFormat().isTableFormat()) {
                    if (i > 0 && !lines.at(i - 1).trimmed().isEmpty()) {
                        const auto marker = start + indent + (line.at(indent) == QLatin1Char('|') ? 1 : 0);
                        if (indent == 0 || indentedHeaderIsProse(markdown, marker, features))
                            separated.append(QString());
                    }
                    inTable = true;
                }
            }
        }
        separated.append(line);
    }
    return separated.join(QLatin1Char('\n'));
}

// Qt gives adjacent fences with the same language identical block metadata.
 // Number their opening fences in an analysis copy so their Copy links remain separate.
static QString markdownWithNumberedFences(const QString &markdown, const QTextDocument &original,
                                          QTextDocument::MarkdownFeatures features) {
    QSet<QString> indentedCodeLines;
    for (QTextBlock block = original.begin(); block.isValid(); block = block.next()) {
        const auto format = block.blockFormat();
        if (format.hasProperty(QTextFormat::BlockCodeLanguage) &&
            !format.hasProperty(QTextFormat::BlockCodeFence))
            indentedCodeLines.insert(block.text().trimmed());
    }

    QStringList lines = markdown.split('\n');
    QString openingFence;
    int fenceId = 0;
    for (qsizetype index = 0; index < lines.size(); ++index) {
        QString &line = lines[index];
        const auto match = codeFence.match(line);
        if (!match.hasMatch())
            continue;
        const QString marker = match.captured(2);
        const QString info = match.captured(3).trimmed();
        if (openingFence.isEmpty()) {
            const QString prefix = match.captured(1);
            const auto indentation = prefix.section('>', -1);
            if (marker.front() == QLatin1Char('`') && info.contains(marker.front()))
                continue;
            const QString label = QStringLiteral("agent-fence-%1").arg(++fenceId);
            const QString numberedLine = prefix + marker + QLatin1Char(' ') + label;
            if (indentation.trimmed().isEmpty() && (indentation.size() >= 4 || indentation.contains('\t')) &&
                indentedCodeLines.contains((marker + match.captured(3)).trimmed())) {
                // Identical text can also be a real fence nested under a list.
                // Ask Qt to disambiguate without changing the displayed Markdown.
                auto probeLines = lines;
                probeLines[index] = numberedLine;
                QTextDocument probe;
                probe.setMarkdown(probeLines.join('\n'), features);
                bool isFence = false;
                for (auto block = probe.begin(); block.isValid(); block = block.next()) {
                    if (block.blockFormat().stringProperty(QTextFormat::BlockCodeLanguage) == label) {
                        isFence = true;
                        break;
                    }
                }
                if (!isFence)
                    continue;
            }
            openingFence = marker;
            line = numberedLine;
        } else if (marker.front() == openingFence.front() &&
                   marker.size() >= openingFence.size() && info.isEmpty()) {
            openingFence.clear();
        }
    }
    return lines.join('\n');
}

static void addCodeCopyLinks(QTextDocument &doc, const QTextDocument &fenceMetadata,
                             const QString &linkColor,
                             const std::function<QString(const QString &)> &copyLink) {
    struct CodeBlock {
        QTextBlock lastLine;
        QStringList lines;
        QString language;
    };
    QList<CodeBlock> codeBlocks;
    for (QTextBlock block = doc.begin(); block.isValid(); block = block.next()) {
        const auto format = block.blockFormat();
        if (!format.nonBreakableLines() && !format.hasProperty(QTextFormat::BlockCodeLanguage))
            continue;
        const auto tagged = fenceMetadata.findBlockByNumber(block.blockNumber());
        const auto taggedFormat = tagged.blockFormat();
        const bool sameCode = tagged.text() == block.text() &&
            taggedFormat.stringProperty(QTextFormat::BlockCodeFence) ==
                format.stringProperty(QTextFormat::BlockCodeFence);
        const auto language = (sameCode ? taggedFormat : format)
            .stringProperty(QTextFormat::BlockCodeLanguage);
        if (codeBlocks.isEmpty() || codeBlocks.last().lastLine.next() != block ||
            codeBlocks.last().language != language ||
            codeBlocks.last().lastLine.blockFormat().stringProperty(QTextFormat::BlockCodeFence)
                != format.stringProperty(QTextFormat::BlockCodeFence)) {
            codeBlocks.append({block, {}, language});
        }
        codeBlocks.last().lastLine = block;
        codeBlocks.last().lines.append(block.text());
    }

    for (const auto &block : codeBlocks) {
        QTextCursor cursor(block.lastLine);
        cursor.movePosition(QTextCursor::EndOfBlock);
        cursor.insertBlock(QTextBlockFormat{});
        QTextCharFormat link;
        link.setAnchor(true);
        link.setAnchorHref(copyLink(block.lines.join('\n')));
        link.setForeground(QColor(linkColor));
        link.setFontUnderline(true);
        cursor.insertText(QStringLiteral("Copy"), link);
    }
}

QString markdownToHtml(const QString &markdown,
                       const QString &codeBgColor,
                       const QString &codeTextColor,
                       const std::function<QString(const QString &)> &copyLink) {
    QTextDocument doc;
    const auto features = QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) |
        QTextDocument::MarkdownNoHTML;
    const QString normalized = separateTablesFromParagraphs(markdown, features);
    doc.setMarkdown(normalized, features);

    // QTextDocument exports inline code as styled text runs, not <code>.
    QList<QPair<int, int>> inlineCodeRanges;
    for (QTextBlock block = doc.begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            if (fragment.charFormat().fontFixedPitch())
                inlineCodeRanges.append({fragment.position(), fragment.length()});
        }
    }
    QTextCharFormat inlineCodeFormat;
    inlineCodeFormat.setBackground(QColor(codeBgColor));
    inlineCodeFormat.setForeground(QColor(codeTextColor));
    QTextCursor cursor(&doc);
    for (const auto &[position, length] : inlineCodeRanges) {
        cursor.setPosition(position);
        cursor.setPosition(position + length, QTextCursor::KeepAnchor);
        cursor.mergeCharFormat(inlineCodeFormat);
    }

    if (copyLink) {
        QTextDocument numbered;
        const QString tagged = markdownWithNumberedFences(normalized, doc, features);
        if (tagged != normalized)
            numbered.setMarkdown(tagged, features);
        // Keep the original display document. Some prefixes that resemble
        // fences can instead belong to a quoted or indented code line.
        const bool aligned = tagged != normalized && numbered.blockCount() == doc.blockCount();
        addCodeCopyLinks(doc, aligned ? numbered : doc, codeTextColor, copyLink);
    }

    QString html = doc.toHtml();

    // Strip the outer wrapper that QTextDocument::toHtml() produces.
    // We only want the inner body content.
    static const QRegularExpression bodyOpen(
        QStringLiteral("<body[^>]*>"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression bodyClose(
        QStringLiteral("</body>"), QRegularExpression::CaseInsensitiveOption);

    int start = -1;
    auto m = bodyOpen.match(html);
    if (m.hasMatch())
        start = m.capturedEnd();
    int end = -1;
    m = bodyClose.match(html);
    if (m.hasMatch())
        end = m.capturedStart();

    if (start >= 0 && end > start)
        html = html.mid(start, end - start).trimmed();

    // Style <pre> blocks (fenced code blocks) with background color.
    // Qt's toHtml() emits <pre> for code blocks.
    QString preStyle = QStringLiteral(
        "style=\"background-color:%1; color:%2; padding:8px; "
        "font-family:'Courier New',monospace;\"")
        .arg(codeBgColor, codeTextColor);
    html.replace(QStringLiteral("<pre "), QStringLiteral("<pre ") + preStyle + ' ');
    // Handle bare <pre> without attributes
    html.replace(QStringLiteral("<pre>"),
                 QStringLiteral("<pre %1>").arg(preStyle));

    return html;
}

} // namespace agent
