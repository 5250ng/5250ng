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
#include <QTextTable>
#include <utility>

namespace agent {

static const QString blockPrefix = QStringLiteral(
    "[\\t ]*(?:>[\\t ]*)*(?:(?:[-+*]|[0-9]+[.)])[\\t ]+(?:>[\\t ]*)*)?");
static const QRegularExpression codeFence(
    QStringLiteral("^(%1)(`{3,}|~{3,})([^\\r]*)\\r?$").arg(blockPrefix));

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
    qsizetype openingQuoteDepth = 0;
    static const QRegularExpression quotePrefix(QStringLiteral("^%1").arg(blockPrefix));
    int fenceId = 0;
    for (qsizetype index = 0; index < lines.size(); ++index) {
        QString &line = lines[index];
        const auto quoteDepth = quotePrefix.match(line).capturedView().count('>');
        if (!openingFence.isEmpty() && quoteDepth < openingQuoteDepth)
            openingFence.clear();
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
            openingQuoteDepth = quoteDepth;
            line = numberedLine;
        } else if (quoteDepth == openingQuoteDepth && marker.front() == openingFence.front() &&
                   marker.size() >= openingFence.size() && info.isEmpty()) {
            openingFence.clear();
        }
    }
    return lines.join('\n');
}

static bool isCodeBlock(const QTextBlock &block) {
    const auto format = block.blockFormat();
    if (!format.nonBreakableLines() && !format.hasProperty(QTextFormat::BlockCodeLanguage))
        return false;
    if (!block.textList() || format.topMargin() == 0 || block.text().isEmpty())
        return true;

    // Qt can retain fence metadata on the prose list item after a fence.
    // In this case only code lines use the fence's monospace run format.
    const auto textFormat = block.begin().fragment().charFormat();
    return !textFormat.fontFixedPitch() &&
        textFormat.fontFamilies().toStringList().contains(QStringLiteral("monospace"));
}

static void formatCodeBlocks(QTextDocument &doc, const QTextDocument &fenceMetadata,
                             const MarkdownColors &colors,
                             const std::function<QString(const QString &)> &copyLink,
                             const QTextImageFormat &copyIcon) {
    struct CodeBlock {
        QTextBlock firstLine;
        QTextBlock lastLine;
        QStringList lines;
        QString language;
        QString copyUrl;
    };
    QList<CodeBlock> codeBlocks;
    for (QTextBlock block = doc.begin(); block.isValid(); block = block.next()) {
        const auto format = block.blockFormat();
        if (!isCodeBlock(block))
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
            codeBlocks.append({block, block, {}, language, {}});
        }
        codeBlocks.last().lastLine = block;
        codeBlocks.last().lines.append(block.text());
    }

    if (copyLink) {
        for (auto &block : codeBlocks)
            block.copyUrl = copyLink(block.lines.join('\n'));
    }

    // Work backwards to keep the earlier code ranges intact as frames are inserted.
    for (auto it = codeBlocks.crbegin(); it != codeBlocks.crend(); ++it) {
        const auto &block = *it;
        QTextCharFormat literal;
        literal.setFontFamilies({QStringLiteral("monospace")});
        literal.setFontFixedPitch(true);
        literal.setForeground(QColor(colors.codeText));

        auto original = block.firstLine.blockFormat();
        const bool listItem = block.firstLine.textList() && original.topMargin() == 0;
        QTextCursor cursor(block.firstLine);
        cursor.setPosition(block.lastLine.position() + block.lastLine.length() - 1,
                           QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
        if (listItem) {
            original.setNonBreakableLines(false);
            original.clearProperty(QTextFormat::BlockCodeLanguage);
            original.clearProperty(QTextFormat::BlockCodeFence);
            cursor.setBlockFormat(original);
            // Keep the list marker when the fence is the item's only content.
            cursor.insertText(QString(QChar(0x200b)), QTextCharFormat{});
        } else {
            cursor.setBlockFormat(QTextBlockFormat{});
        }

        const bool hasCopy = !block.copyUrl.isEmpty() && !copyIcon.name().isEmpty();
        QTextTableFormat box;
        box.setWidth(QTextLength(QTextLength::PercentageLength, 100));
        box.setBorder(0);
        box.setCellSpacing(0);
        box.setCellPadding(8);
        box.setBackground(QColor(colors.codeBackground));
        // Qt applies the list's indent when it imports a table inside the list.
        box.setLeftMargin(original.intProperty(QTextFormat::BlockQuoteLevel) * 12);
        if (hasCopy) {
            box.setColumnWidthConstraints({QTextLength(QTextLength::VariableLength, 0),
                                           QTextLength(QTextLength::FixedLength, copyIcon.width() + 16)});
        }
        auto *table = cursor.insertTable(1, hasCopy ? 2 : 1, box);

        cursor = table->cellAt(0, 0).firstCursorPosition();
        cursor.setBlockCharFormat(literal);
        cursor.insertText(block.lines.constFirst(), literal);
        for (qsizetype i = 1; i < block.lines.size(); ++i) {
            cursor.insertBlock(QTextBlockFormat{}, literal);
            cursor.insertText(block.lines.at(i), literal);
        }
        if (hasCopy) {
            cursor = table->cellAt(0, 1).firstCursorPosition();
            QTextBlockFormat position;
            position.setAlignment(Qt::AlignRight);
            cursor.setBlockFormat(position);
            QTextImageFormat icon = copyIcon;
            icon.setAnchor(true);
            icon.setAnchorHref(block.copyUrl);
            cursor.insertImage(icon);
        }
    }
}

static void styleMarkdown(QTextDocument &doc, const MarkdownColors &colors) {
    struct StyledRange {
        int position;
        int length;
        bool fixedPitch;
        bool anchor;
    };
    QTextCharFormat code;
    code.setForeground(QColor(colors.codeText));
    QTextCharFormat inlineCode = code;
    inlineCode.setBackground(QColor(colors.codeBackground));
    QTextCharFormat link;
    if (!colors.link.isEmpty()) {
        link.setForeground(QColor(colors.link));
        link.setFontUnderline(true);
    }

    QTextCursor cursor(&doc);
    QSet<QTextTable *> tables;
    for (QTextBlock block = doc.begin(); block.isValid(); block = block.next()) {
        cursor.setPosition(block.position());
        if (auto *table = cursor.currentTable())
            tables.insert(table);
        auto format = block.blockFormat();
        if (isCodeBlock(block))
            continue;
        if (format.hasProperty(QTextFormat::BlockCodeFence)) {
            format.clearProperty(QTextFormat::BlockCodeLanguage);
            format.clearProperty(QTextFormat::BlockCodeFence);
            format.setNonBreakableLines(false);
            cursor.setBlockFormat(format);
        }
        const int quoteLevel = format.intProperty(QTextFormat::BlockQuoteLevel);
        if (quoteLevel > 0) {
            format.setLeftMargin(12 * quoteLevel);
            format.setRightMargin(0);
            cursor.setBlockFormat(format);
        }

        // Qt represents inline code as fixed-pitch text runs.
        QList<StyledRange> fragments;
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto fragment = it.fragment();
            const auto format = fragment.charFormat();
            if (format.fontFixedPitch() || format.isAnchor())
                fragments.append({fragment.position(), fragment.length(),
                                  format.fontFixedPitch(), format.isAnchor()});
        }
        for (const auto &fragment : fragments) {
            cursor.setPosition(fragment.position);
            cursor.setPosition(fragment.position + fragment.length, QTextCursor::KeepAnchor);
            if (fragment.anchor)
                cursor.mergeCharFormat(link);
            if (fragment.fixedPitch)
                cursor.mergeCharFormat(inlineCode);
        }
    }

    for (auto *table : std::as_const(tables)) {
        auto format = table->format();
        format.setCellSpacing(0);
        format.setCellPadding(5);
        format.setTopMargin(6);
        format.setBottomMargin(6);
        format.setHeaderRowCount(1);
        if (!colors.border.isEmpty()) {
            format.setBorderBrush(QColor(colors.border));
            format.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
            format.setBorderCollapse(true);
        }
        table->setFormat(format);
        for (int column = 0; column < table->columns(); ++column) {
            auto cell = table->cellAt(0, column);
            auto header = cell.format();
            header.setBackground(QColor(colors.codeBackground));
            cell.setFormat(header);
        }
    }
}

QString markdownToHtml(const QString &markdown,
                       const MarkdownColors &colors,
                       const std::function<QString(const QString &)> &copyLink,
                       const QTextImageFormat &copyIcon) {
    QTextDocument doc;
    const auto features = QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) |
        QTextDocument::MarkdownNoHTML;
    const QString normalized = separateTablesFromParagraphs(markdown, features);
    doc.setMarkdown(normalized, features);

    styleMarkdown(doc, colors);
    if (!doc.isEmpty()) {
        QTextDocument numbered;
        const QString tagged = markdownWithNumberedFences(normalized, doc, features);
        if (tagged != normalized)
            numbered.setMarkdown(tagged, features);
        // Keep the original display document. Some prefixes that resemble
        // fences can instead belong to a quoted or indented code line.
        const bool aligned = tagged != normalized && numbered.blockCount() == doc.blockCount();
        formatCodeBlocks(doc, aligned ? numbered : doc, colors, copyLink, copyIcon);
    }
    const QString html = doc.toHtml();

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

    if (start < 0 || end <= start)
        return html;
    return QStringLiteral("<style>p, li { white-space: pre-wrap; }</style>") +
        html.mid(start, end - start).trimmed();
}

} // namespace agent
