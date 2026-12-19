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

#include "match_replace_engine.h"
#include "logger/logger.h"

namespace core {

namespace {

// Leave room for rules that temporarily expand a 132-column screen row.
// Bound both intermediate allocations and repeated replacement expansion.
constexpr qsizetype maxRowUnits = 8192;
constexpr qsizetype maxRowWork = 256 * 1024;

bool appendBounded(QString &output, QStringView text) {
    if (text.size() > maxRowUnits - output.size())
        return false;
    output.append(text);
    return true;
}

bool spend(qsizetype &budget, qsizetype units) {
    if (units > budget)
        return false;
    budget -= units;
    return true;
}

bool appendRegexReplacement(QString &output, QStringView replacement,
                            const QRegularExpressionMatch &match, int captures) {
    while (!replacement.isEmpty()) {
        const qsizetype slash = replacement.indexOf(u'\\');
        if (slash < 0)
            return appendBounded(output, replacement);
        if (!appendBounded(output, replacement.left(slash)))
            return false;
        replacement = replacement.sliced(slash);

        int capture = replacement.size() > 1 ? replacement.at(1).digitValue() : -1;
        if (capture < 1 || capture > captures) {
            if (!appendBounded(output, replacement.left(1)))
                return false;
            replacement = replacement.sliced(1);
            continue;
        }

        // Use a second digit only when it refers to an existing capture.
        qsizetype length = 2;
        if (replacement.size() > 2) {
            const int second = replacement.at(2).digitValue();
            if (second >= 0 && capture * 10 + second <= captures) {
                capture = capture * 10 + second;
                ++length;
            }
        }
        if (!appendBounded(output, match.capturedView(capture)))
            return false;
        replacement = replacement.sliced(length);
    }
    return true;
}

} // namespace

MatchReplaceEngine::MatchReplaceEngine(QObject *parent) : QObject(parent) {}

void MatchReplaceEngine::setEnabled(bool on) {
    if (m_enabled != on) {
        m_enabled = on;
        emit enabledChanged(on);
    }
}

void MatchReplaceEngine::setRules(const QVector<MatchReplaceRule> &rules) {
    m_rules = rules;
    m_limitReported = false;
    // Compile each regex once here, not on every line of every rebuild
    m_compiled.clear();
    m_compiled.reserve(m_rules.size());
    for (const auto &rule : m_rules) {
        QRegularExpression::PatternOptions opts = QRegularExpression::NoPatternOption;
        if (!rule.caseSensitive)
            opts |= QRegularExpression::CaseInsensitiveOption;
        m_compiled.append(rule.isRegex ? QRegularExpression(rule.pattern, opts) : QRegularExpression());
    }
    emit rulesChanged();
}

void MatchReplaceEngine::rebuildOverlay(const QVector<QString> &decodedLines, int rows, int cols) {
    m_rows = rows;
    m_cols = cols;
    int total = rows * cols;
    m_overlay.resize(total);
    m_overlayActive.resize(total);
    m_overlayActive.fill(false);

    if (!m_enabled || m_rules.isEmpty()) {
        emit overlayRebuilt();
        return;
    }

    for (int r = 0; r < rows && r < decodedLines.size(); ++r) {
        const QString &original = decodedLines[r];
        auto replacement = applyRules(original);
        if (!replacement && !m_limitReported) {
            m_limitReported = true;
            LOG_WARNING(QStringLiteral("Match and Replace exceeded its per-row processing limit. Affected rows are blank."));
        }
        const QString replaced = replacement.value_or(QString());
        if (replaced == original) continue;

        int base = r * cols;
        // Cover the full extent of both lines: when the replacement shrinks
        // the row, the cells past the end of `replaced` must be overlaid
        // with blanks, otherwise the original (now shifted-out) characters
        // keep showing there — leaking exactly the text the rule rewrote.
        int len = qMin(qMax(replaced.size(), original.size()), qsizetype(cols));
        for (int c = 0; c < len; ++c) {
            QChar origCh = (c < original.size()) ? original[c] : QChar(' ');
            QChar replCh = (c < replaced.size()) ? replaced[c] : QChar(' ');
            if (replCh != origCh) {
                m_overlay[base + c] = replCh;
                m_overlayActive[base + c] = true;
            }
        }
        // If replacement is longer than cols, truncated (grid is fixed-width)
    }
    emit overlayRebuilt();
}

bool MatchReplaceEngine::hasOverlay(int row, int col) const {
    int idx = row * m_cols + col;
    if (idx < 0 || idx >= m_overlayActive.size()) return false;
    return m_overlayActive[idx];
}

QChar MatchReplaceEngine::overlayChar(int row, int col) const {
    int idx = row * m_cols + col;
    if (idx < 0 || idx >= m_overlay.size()) return QChar(' ');
    return m_overlay[idx];
}

std::optional<QString> MatchReplaceEngine::applyRules(const QString &line) const {
    QString text = line;
    qsizetype budget = maxRowWork;
    for (qsizetype i = 0; i < m_rules.size(); ++i) {
        const auto &rule = m_rules[i];
        if (!rule.enabled || rule.pattern.isEmpty())
            continue;
        if (!spend(budget, text.size() + 1))
            return std::nullopt;

        const QStringView input(text);
        QString output;
        qsizetype previousEnd = 0;
        bool matched = false;
        if (rule.isRegex) {
            const auto &expression = m_compiled[i];
            if (!expression.isValid())
                continue;
            auto matches = expression.globalMatch(text);
            while (matches.hasNext()) {
                const auto match = matches.next();
                const qsizetype start = match.capturedStart();
                if (!spend(budget, rule.replacement.size() + 1)
                    || !appendBounded(output, input.mid(previousEnd, start - previousEnd))
                    || !appendRegexReplacement(output, rule.replacement, match, expression.captureCount()))
                    return std::nullopt;
                matched = true;
                previousEnd = match.capturedEnd();
            }
        } else {
            const auto sensitivity = rule.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
            qsizetype start;
            while ((start = input.indexOf(rule.pattern, previousEnd, sensitivity)) >= 0) {
                if (!spend(budget, rule.replacement.size() + 1)
                    || !appendBounded(output, input.mid(previousEnd, start - previousEnd))
                    || !appendBounded(output, rule.replacement))
                    return std::nullopt;
                matched = true;
                previousEnd = start + rule.pattern.size();
            }
        }
        if (matched) {
            if (!appendBounded(output, input.sliced(previousEnd)))
                return std::nullopt;
            text = std::move(output);
        }
    }
    return text;
}

} // namespace core
