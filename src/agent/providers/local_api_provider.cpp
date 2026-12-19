// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "local_api_provider.h"
#include "../config.h"
#include <QJsonDocument>
#include <QNetworkReply>
#include <QUuid>
#include <utility>

namespace agent {

namespace {
QJsonObject message(const QString &role, const QJsonValue &content) {
    return {{"role", role}, {"content", content}};
}

bool addCall(LocalApiReply &reply, const QString &id, const QString &name, const QJsonValue &arguments) {
    if (reply.call || !reply.error.isEmpty())
        return false;
    const auto json = arguments.isObject()
        ? QJsonDocument(arguments.toObject()) : QJsonDocument::fromJson(arguments.toString().toUtf8());
    if (id.isEmpty() || name.isEmpty() || !json.isObject()) {
        reply.error = QStringLiteral("The local server returned an invalid tool call. The tool call was not run.");
        return false;
    }
    reply.call = ToolCall{id, name, QString::fromUtf8(json.toJson(QJsonDocument::Compact)), {}};
    return true;
}

void addText(QString &text, const QString &part) {
    if (part.isEmpty())
        return;
    if (!text.isEmpty())
        text += QLatin1Char('\n');
    text += part;
}
} // namespace

LocalApiReply parseLocalApiReply(LocalApiFlavor flavor, const QByteArray &body) {
    const auto doc = QJsonDocument::fromJson(body);
    const auto root = doc.object();
    LocalApiReply reply;
    if (!doc.isObject() || (root.contains("error") && !root.value("error").isNull())) {
        reply.error = QStringLiteral("The local server returned an invalid response.");
        return reply;
    }

    bool incomplete = false;
    if (flavor == LocalApiFlavor::Ollama) {
        auto assistant = root.value("message").toObject();
        reply.text = assistant.value("content").toString();
        incomplete = !root.value("done").toBool() || root.value("done_reason").toString() == "length";
        const auto calls = assistant.value("tool_calls").toArray();
        assistant.remove("tool_calls");
        if (!calls.isEmpty()) {
            const auto first = calls.at(0).toObject();
            const auto function = first.value("function").toObject();
            const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            if (addCall(reply, id, function.value("name").toString(), function.value("arguments")))
                assistant["tool_calls"] = QJsonArray{first};
        }
        assistant["role"] = "assistant";
        reply.history.append(assistant);
    } else if (flavor == LocalApiFlavor::Messages) {
        const auto stopReason = root.value("stop_reason").toString();
        incomplete = stopReason == "max_tokens" || stopReason == "model_context_window_exceeded";
        QJsonArray blocks;
        for (const auto &entry : root.value("content").toArray()) {
            const auto block = entry.toObject();
            const auto type = block.value("type").toString();
            if (type == "tool_use") {
                if (stopReason != "tool_use") {
                    incomplete = true;
                    continue;
                }
                if (!addCall(reply, block.value("id").toString(), block.value("name").toString(), block.value("input")))
                    continue;
            } else if (type == "text") {
                addText(reply.text, block.value("text").toString());
            }
            blocks.append(block);
        }
        if (!blocks.isEmpty())
            reply.history.append(message("assistant", blocks));
    } else {
        const auto status = root.value("status").toString();
        incomplete = status != "completed";
        for (const auto &entry : root.value("output").toArray()) {
            const auto item = entry.toObject();
            const auto type = item.value("type").toString();
            if (type == "function_call") {
                if (!addCall(reply, item.value("call_id").toString(), item.value("name").toString(),
                             item.value("arguments")))
                    continue;
            } else if (type == "message") {
                for (const auto &part : item.value("content").toArray()) {
                    const auto block = part.toObject();
                    if (block.value("type").toString() == "output_text")
                        addText(reply.text, block.value("text").toString());
                    else if (block.value("type").toString() == "refusal")
                        addText(reply.text, block.value("refusal").toString());
                }
            } else if (type != "reasoning" || !item.contains("encrypted_content")) {
                continue;
            }
            reply.history.append(item);
        }
    }

    if (incomplete)
        reply.error = QStringLiteral("The local model did not complete its response. No tool call was run.");
    if (!reply.error.isEmpty()) {
        reply.call.reset();
        reply.history = {};
    } else if (reply.call) {
        reply.call->textBefore = reply.text;
    } else if (reply.text.isEmpty()) {
        reply.error = QStringLiteral("The local model returned no response text.");
    }
    return reply;
}

LocalApiProvider::LocalApiProvider(LocalApiFlavor flavor, const QUrl &endpoint, QObject *parent)
    : Provider(parent), m_flavor(flavor), m_endpoint(endpoint) {}

QString LocalApiProvider::displayName() const {
    return QStringLiteral("Local AI (%1)").arg(localApiName(m_flavor));
}

bool LocalApiProvider::isConfigured() const {
    return !m_endpoint.isEmpty() && !m_model.trimmed().isEmpty();
}

void LocalApiProvider::sendMessage(const QString &text, const QString &system) {
    m_pendingCall.reset();
    m_pendingHistory = {};
    m_system = system;
    m_conversationHistory.append(message("user", text));
    sendRequest(true);
}

void LocalApiProvider::testLocalConnection() {
    clearHistory();
    m_system = QStringLiteral("Reply with only the word OK.");
    m_conversationHistory.append(message("user", "Say OK."));
    sendRequest(false);
}

void LocalApiProvider::sendToolResult(const ToolResult &result) {
    if (!m_pendingCall || m_pendingCall->id != result.toolCallId)
        return;

    for (const auto &entry : std::as_const(m_pendingHistory))
        m_conversationHistory.append(entry);
    const auto output = result.success ? result.output : QStringLiteral("Error: %1").arg(result.output);
    if (m_flavor == LocalApiFlavor::Messages) {
        const QJsonObject block{{"type", "tool_result"}, {"tool_use_id", result.toolCallId},
                                {"content", output}, {"is_error", !result.success}};
        m_conversationHistory.append(message("user", QJsonArray{block}));
    } else if (m_flavor == LocalApiFlavor::Responses) {
        m_conversationHistory.append(QJsonObject{{"type", "function_call_output"},
                                                 {"call_id", result.toolCallId}, {"output", output}});
    } else {
        auto tool = message("tool", output);
        tool["tool_name"] = m_pendingCall->name;
        m_conversationHistory.append(tool);
    }
    m_pendingCall.reset();
    m_pendingHistory = {};
    if (result.continueTurn)
        sendRequest(true);
}

void LocalApiProvider::clearHistory() {
    cancel();
    m_pendingCall.reset();
    m_pendingHistory = {};
    m_conversationHistory = {};
}

void LocalApiProvider::cancel() {
    if (m_reply) {
        auto *reply = std::exchange(m_reply, nullptr);
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
}

void LocalApiProvider::sendRequest(bool includeTools) {
    cancel();
    if (!isConfigured()) {
        emit responseError(QStringLiteral("Choose a local API flavour and model in Settings → AI → Provider."));
        return;
    }
    const auto &config = AgentConfig::instance();
    auto body = localRequestBody(m_flavor, m_model, m_system, m_conversationHistory,
                                 config.responseTokenLimit(), includeTools);
    if (m_flavor == LocalApiFlavor::Messages && includeTools && config.streamResponses())
        body["stream"] = true;

    const auto request = localApiRequest(m_endpoint, m_flavor, m_key);
    auto *reply = m_network.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_reply = reply;
    const auto done = [this](QNetworkReply *finished, const ChatSse *sse, bool closedAtTerminalEvent) {
            if (finished != m_reply)
                return;
            m_reply = nullptr;
            finished->deleteLater();
            if (reportOversizedReply(finished, sse))
                return;
            if (m_flavor == LocalApiFlavor::Messages &&
                completeChatStream(finished, sse, closedAtTerminalEvent,
                                   [this](const QByteArray &data) { processResponse(data); }))
                return;
            const int status = finished->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (finished->error() != QNetworkReply::NoError || status < 200 || status >= 300) {
                emit responseError(status > 0
                    ? QStringLiteral("%1 returned HTTP %2.").arg(displayName()).arg(status)
                    : QStringLiteral("Could not reach %1.").arg(displayName()));
                return;
            }
            processResponse(finished->readAll());
        };
    if (m_flavor == LocalApiFlavor::Messages) {
        watchChatReply(reply, ChatSse::Format::Anthropic, done);
    } else {
        limitReplyBuffer(reply, false);
        connect(reply, &QNetworkReply::finished, this, [reply, done] { done(reply, nullptr, false); });
    }
}

void LocalApiProvider::processResponse(const QByteArray &body) {
    auto parsed = parseLocalApiReply(m_flavor, body);
    if (!parsed.error.isEmpty()) {
        emit responseError(parsed.error);
        return;
    }
    if (parsed.call) {
        m_pendingHistory = std::move(parsed.history);
        m_pendingCall = std::move(parsed.call);
        const auto call = *m_pendingCall;
        emit toolCallReceived(call);
        return;
    }
    for (const auto &entry : std::as_const(parsed.history))
        m_conversationHistory.append(entry);
    emit responseReceived(parsed.text);
}

} // namespace agent
