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

#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <limits>
#include <optional>

namespace agent {

// Apply a default only to an omitted argument. Present values must be
// integers representable by int, including when the supplied value is zero.
inline std::optional<int> integerToolArgument(const QJsonValue &value,
                                              std::optional<int> omitted = std::nullopt) {
    if (value.isUndefined())
        return omitted;
    const auto number = value.toInteger(std::numeric_limits<qint64>::min());
    if (number < std::numeric_limits<int>::min() || number > std::numeric_limits<int>::max())
        return std::nullopt;
    return static_cast<int>(number);
}

struct ToolCall {
    QString id;         // "toolu_xxx" (Anthropic) or "call_xxx" (OpenAI)
    QString name;       // "run_5250script"
    QString arguments;  // raw JSON string of arguments
    QString textBefore; // any text the LLM emitted alongside the tool call

    /// Parse the arguments JSON and return the "script" field.
    QString scriptText() const {
        QJsonObject obj = QJsonDocument::fromJson(arguments.toUtf8()).object();
        return obj.value("script").toString();
    }

    /// Parse the arguments JSON and return the "task" field.
    QString taskText() const {
        QJsonObject obj = QJsonDocument::fromJson(arguments.toUtf8()).object();
        return obj.value("task").toString();
    }

    /// Parse the arguments JSON and return the "path" field.
    QString filePath() const {
        QJsonObject obj = QJsonDocument::fromJson(arguments.toUtf8()).object();
        return obj.value("path").toString();
    }

    /// Parse the arguments JSON and return the "content" field.
    QString fileContent() const {
        QJsonObject obj = QJsonDocument::fromJson(arguments.toUtf8()).object();
        return obj.value("content").toString();
    }

    /// Parse the arguments JSON and return the "text" field.
    QString typeText() const {
        QJsonObject obj = QJsonDocument::fromJson(arguments.toUtf8()).object();
        return obj.value("text").toString();
    }

    /// Parse the arguments JSON and return the "keys" field.
    QString keysText() const {
        QJsonObject obj = QJsonDocument::fromJson(arguments.toUtf8()).object();
        return obj.value("keys").toString();
    }

    std::optional<bool> escapeKeyQuotes() const {
        const auto value = QJsonDocument::fromJson(arguments.toUtf8()).object().value("escape_quotes");
        if (!value.isUndefined() && !value.isBool())
            return std::nullopt;
        return value.toBool();
    }

    std::optional<int> row() const { return coordinate(QStringLiteral("row")); }
    std::optional<int> col() const { return coordinate(QStringLiteral("col")); }

  private:
    std::optional<int> coordinate(const QString &key) const {
        const auto args = QJsonDocument::fromJson(arguments.toUtf8()).object();
        return integerToolArgument(args.value(key));
    }
};

struct ToolResult {
    QString toolCallId;
    bool success;
    QString output; // log messages, error text, etc.
    bool continueTurn = true; // Keep the result in history without a new request when false.
};

} // namespace agent
