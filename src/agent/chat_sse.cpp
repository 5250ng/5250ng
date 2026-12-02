// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "chat_sse.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <utility>

namespace agent {

QStringList ChatSse::feed(const QByteArray &bytes) {
    QStringList chunks;
    if (m_finished || !m_error.isEmpty() || bytes.isEmpty())
        return chunks;
    constexpr qint64 maxStreamBytes = 16 * 1024 * 1024;
    m_totalBytes += bytes.size();
    if (m_totalBytes > maxStreamBytes) {
        m_error = QStringLiteral("The provider response stream exceeded 16 MiB.");
        return chunks;
    }

    m_input.append(bytes);
    qsizetype start = std::exchange(m_skipNextLf, false) && m_input.startsWith('\n') ? 1 : 0;
    qsizetype cursor = qMax(start, m_scanned);
    while (cursor < m_input.size() && !m_finished && m_error.isEmpty()) {
        const char separator = m_input.at(cursor++);
        if (separator != '\r' && separator != '\n')
            continue;

        QByteArrayView line = QByteArrayView(m_input).sliced(start, cursor - start - 1);
        if (separator == '\r') {
            if (cursor == m_input.size())
                m_skipNextLf = true;
            else if (m_input.at(cursor) == '\n')
                ++cursor;
        }
        start = cursor;
        if (std::exchange(m_firstLine, false) && line.startsWith("\xEF\xBB\xBF"))
            line = line.sliced(3);
        if (line.isEmpty() && !m_event.isEmpty()) {
            const QString text = processEvent(m_event);
            m_event.clear();
            if (!text.isEmpty()) {
                m_text += text;
                chunks.append(text);
            }
        } else if (line.startsWith("data:")) {
            line = line.sliced(5);
            if (line.startsWith(' '))
                line = line.sliced(1);
            if (!m_event.isEmpty())
                m_event.append('\n');
            m_event.append(line.data(), line.size());
        }
    }
    m_scanned = cursor - start;
    m_input.remove(0, start);
    return chunks;
}

QString ChatSse::invalidEvent() {
    m_error = QStringLiteral("The provider returned an invalid response stream.");
    return {};
}

QString ChatSse::processEvent(const QByteArray &data) {
    if (m_format == Format::OpenAi && data == "[DONE]") {
        m_finished = !m_reason.isEmpty();
        return m_finished ? QString() : invalidEvent();
    }

    const auto doc = QJsonDocument::fromJson(data);
    if (!doc.isObject())
        return invalidEvent();
    const QJsonObject event = doc.object();
    if (event.contains("error")) {
        m_error = event.value("error").toObject().value("message").toString();
        if (m_error.isEmpty())
            m_error = QStringLiteral("The provider stopped the response stream.");
        return {};
    }
    return m_format == Format::OpenAi ? processOpenAi(event) : processAnthropic(event);
}

QString ChatSse::processOpenAi(const QJsonObject &event) {
    const auto choices = event.value("choices").toArray();
    if (choices.isEmpty())
        return {}; // usage-only chunk
    const auto choice = choices.at(0).toObject();
    const auto delta = choice.value("delta").toObject();
    const auto reason = choice.value("finish_reason").toString();
    if (!reason.isEmpty())
        m_reason = reason;

    for (const auto &entry : delta.value("tool_calls").toArray()) {
        const auto tool = entry.toObject();
        if (tool.value("index").toInt() != 0)
            return invalidEvent(); // The panel handles one tool per turn.
        const QString id = tool.value("id").toString();
        if (!id.isEmpty())
            m_tool["id"] = id;
        m_tool["type"] = "function";
        const auto function = tool.value("function").toObject();
        const auto name = function.value("name").toString();
        if (!name.isEmpty())
            m_tool["name"] = m_tool.value("name").toString() + name;
        m_toolArguments += function.value("arguments").toString();
    }
    return delta.value("content").toString();
}

QString ChatSse::processAnthropic(const QJsonObject &event) {
    const QString type = event.value("type").toString();
    if (type == "message_stop") {
        for (const auto &block : std::as_const(m_blocks)) {
            if (!block.closed)
                return invalidEvent();
        }
        m_finished = !m_reason.isEmpty();
        return m_finished ? QString() : invalidEvent();
    }
    if (type == "message_delta") {
        const QString reason = event.value("delta").toObject().value("stop_reason").toString();
        if (!reason.isEmpty())
            m_reason = reason;
        return {};
    }
    if (type != "content_block_start" && type != "content_block_delta" && type != "content_block_stop")
        return {}; // message metadata, ping, or future event types

    const int index = event.value("index").toInt(-1);
    if (index < 0 || index > 10000)
        return invalidEvent();
    if (type == "content_block_start") {
        if (m_blocks.contains(index))
            return invalidEvent();
        const QJsonObject block = event.value("content_block").toObject();
        m_blocks.insert(index, {block, {}, false});
        if (block.value("type").toString() == "text") {
            const QString prefix = m_text.isEmpty() ? QString() : QStringLiteral("\n");
            return prefix + block.value("text").toString();
        }
        return {};
    }

    auto block = m_blocks.find(index);
    if (block == m_blocks.end() || block->closed)
        return invalidEvent();
    if (type == "content_block_stop") {
        block->closed = true;
        return {};
    }
    const auto delta = event.value("delta").toObject();
    const QString deltaType = delta.value("type").toString();
    if (deltaType == "input_json_delta") {
        block->json += delta.value("partial_json").toString();
        return {};
    }
    if (deltaType == "text_delta" && block->content.value("type").toString() == "text") {
        const QString part = delta.value("text").toString();
        block->content["text"] = block->content.value("text").toString() + part;
        return part;
    }
    if (deltaType == "thinking_delta")
        block->content["thinking"] = block->content.value("thinking").toString() + delta.value("thinking").toString();
    if (deltaType == "signature_delta")
        block->content["signature"] = delta.value("signature");
    return {};
}

QByteArray ChatSse::responseBody() const {
    if (!m_finished || !m_error.isEmpty())
        return {};
    if (m_format == Format::OpenAi) {
        QJsonObject message{{"role", "assistant"}, {"content", m_text}};
        if (!m_tool.isEmpty()) {
            const auto name = m_tool.value("name");
            if (m_reason == "tool_calls" &&
                (name.toString().isEmpty() || m_tool.value("id").toString().isEmpty() ||
                 !QJsonDocument::fromJson(m_toolArguments.toUtf8()).isObject()))
                return {};
            QJsonObject tool = m_tool;
            tool.remove("name");
            tool["function"] = QJsonObject{{"name", name}, {"arguments", m_toolArguments}};
            message["tool_calls"] = QJsonArray{tool};
        }
        return QJsonDocument(QJsonObject{{"choices", QJsonArray{
            QJsonObject{{"message", message}, {"finish_reason", m_reason}},
        }}}).toJson(QJsonDocument::Compact);
    }

    QJsonArray content;
    int tools = 0;
    for (const auto &block : m_blocks) {
        auto item = block.content;
        if (item.value("type").toString() == "tool_use") {
            const auto parsed = QJsonDocument::fromJson(block.json.toUtf8());
            if (m_reason == "tool_use" && (++tools != 1 || item.value("id").toString().isEmpty() ||
                item.value("name").toString().isEmpty() || (!block.json.isEmpty() && !parsed.isObject())))
                return {};
            if (parsed.isObject())
                item["input"] = parsed.object();
        }
        content.append(item);
    }
    return QJsonDocument(QJsonObject{{"content", content}, {"stop_reason", m_reason}})
        .toJson(QJsonDocument::Compact);
}

} // namespace agent
