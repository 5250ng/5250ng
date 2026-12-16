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

#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringView>
#include <optional>

namespace agent {

struct SendKeyItem {
    QString value;
    bool literalText;
};

/// Valid key names for send_keys, press_key, and press_keys.
inline const QSet<QString> &validKeyNames() {
    static const QSet<QString> keys = {
        // AID keys
        "ENTER", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9",
        "F10", "F11", "F12", "F13", "F14", "F15", "F16", "F17", "F18",
        "F19", "F20", "F21", "F22", "F23", "F24",
        "PAGEUP", "PAGEDOWN", "ATTN", "SYSREQ", "HELP", "CLEAR", "PRINT",
        // Local keys
        "TAB", "BACKTAB", "BACKSPACE", "DELETE", "INSERT", "HOME", "END",
        "ESC", "ESCAPE",
        "FIELDPLUS", "FIELDMINUS", "FIELDEXIT", "DUP",
        "ERASEINPUT", "ERASEFIELD", "ERASEEOF",
        // Cursor movement
        "UP", "DOWN", "LEFT", "RIGHT",
    };
    return keys;
}

inline bool isSendKeyName(const QString &key) {
    return validKeyNames().contains(key);
}

inline std::optional<QList<SendKeyItem>> sendKeyItems(QStringView keys, bool escapeQuotes = false,
                                                    bool (*isKeyName)(const QString &) = isSendKeyName) {
    if (!escapeQuotes) {
        // A trailing backslash used to be literal. Preserve any sequence the
        // old grammar could execute unless the caller explicitly opts in.
        static const QRegularExpression pattern(QStringLiteral("\"([^\"]*)\"|\\S+"));
        auto matches = pattern.globalMatch(keys.toString());
        QList<SendKeyItem> legacy;
        bool valid = true;
        while (matches.hasNext()) {
            const auto match = matches.next();
            if (match.capturedStart(1) >= 0) {
                legacy.append({match.captured(1), true});
            } else if (isKeyName(match.captured(0).toUpper())) {
                legacy.append({match.captured(0), false});
            } else {
                valid = false;
                break;
            }
        }
        if (valid)
            return legacy;
    }

    QList<SendKeyItem> items;
    qsizetype pos = 0;
    while (pos < keys.size()) {
        if (keys.at(pos).isSpace()) {
            ++pos;
            continue;
        }
        if (keys.at(pos) != QLatin1Char('"')) {
            const qsizetype begin = pos;
            while (pos < keys.size() && !keys.at(pos).isSpace())
                ++pos;
            items.append({keys.sliced(begin, pos - begin).toString(), false});
            continue;
        }
        ++pos;
        QString value;
        while (pos < keys.size() && keys.at(pos) != QLatin1Char('"')) {
            if (keys.at(pos) != QLatin1Char('\\')) {
                value += keys.at(pos++);
                continue;
            }
            // Backslashes are literal except directly before a quote. There,
            // pairs represent backslashes and a final odd backslash escapes the quote.
            const qsizetype begin = pos;
            while (pos < keys.size() && keys.at(pos) == QLatin1Char('\\'))
                ++pos;
            const auto backslashes = pos - begin;
            if (pos == keys.size() || keys.at(pos) != QLatin1Char('"')) {
                value += keys.sliced(begin, backslashes);
            } else {
                value += QString(backslashes / 2, QLatin1Char('\\'));
                if (backslashes % 2)
                    value += keys.at(pos++);
            }
        }
        if (pos == keys.size())
            return std::nullopt;
        ++pos;
        items.append({value, true});
    }
    return items;
}

} // namespace agent
