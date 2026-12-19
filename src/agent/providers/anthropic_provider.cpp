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

#include "anthropic_provider.h"
#include "agent/config.h"
#include "agent/auth/auth_method.h"
#include "agent/tool_definitions.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkRequest>

namespace agent {

AnthropicProvider::AnthropicProvider(QObject *parent) : Provider(parent) {}

QStringList AnthropicProvider::availableModels() const {
    return {
        "claude-sonnet-4-20250514",
        "claude-haiku-4-5-20251001",
    };
}

bool AnthropicProvider::isConfigured() const {
    if (m_authMethod && m_authMethod->isAuthenticated() && !m_model.isEmpty())
        return true;
    return !m_apiKey.isEmpty() && !m_model.isEmpty();
}

void AnthropicProvider::sendMessage(const QString &userMessage, const QString &systemContext) {
    if (!isConfigured()) {
        emit responseError("Anthropic provider is not configured. Set up authentication and a model in Settings \u2192 AI \u2192 Provider.");
        return;
    }

    cancel();
    m_systemContext = systemContext;

    // Append user message to conversation history
    QJsonObject userMsg;
    userMsg["role"] = "user";
    userMsg["content"] = userMessage;
    m_conversationHistory.append(userMsg);

    sendRequest();
}

void AnthropicProvider::sendToolResult(const ToolResult &result) {
    // Append the assistant message that contained the tool_use
    if (!m_pendingAssistantMessage.isEmpty()) {
        m_conversationHistory.append(m_pendingAssistantMessage);
        m_pendingAssistantMessage = QJsonObject();
    }

    // Append tool result as a user message
    QJsonObject toolResultBlock;
    toolResultBlock["type"] = "tool_result";
    toolResultBlock["tool_use_id"] = result.toolCallId;
    toolResultBlock["content"] = result.success
        ? result.output
        : QStringLiteral("Error: %1").arg(result.output);

    QJsonObject userMsg;
    userMsg["role"] = "user";
    userMsg["content"] = QJsonArray{toolResultBlock};
    m_conversationHistory.append(userMsg);

    if (result.continueTurn)
        sendRequest();
}

void AnthropicProvider::clearHistory() {
    m_conversationHistory = QJsonArray();
    m_pendingAssistantMessage = QJsonObject();
}

void AnthropicProvider::sendRequest() {
    cancel();
    if (m_authMethod && m_authMethod->type() == AuthType::OAuth && !m_authMethod->isAuthenticated()) {
        emit responseError(QStringLiteral("Sign in again before sending another request."));
        return;
    }


    QJsonObject body;
    body["model"] = m_model;
    const int limit = AgentConfig::instance().responseTokenLimit();
    body["max_tokens"] = limit > 0 ? limit : kDefaultAnthropicResponseTokens;
    body["messages"] = m_conversationHistory;
    if (AgentConfig::instance().streamResponses())
        body["stream"] = true;
    body["tools"] = anthropicToolsArray();
    // This client executes exactly one tool call per turn (handleResponse
    // forwards a single ToolCall and sendToolResult appends a single
    // tool_result block). A turn with multiple tool_use blocks would leave
    // unanswered tool_use ids in the continuation, which the Messages API
    // rejects — so disable parallel tool use.
    QJsonObject toolChoice;
    toolChoice["type"] = "auto";
    toolChoice["disable_parallel_tool_use"] = true;
    body["tool_choice"] = toolChoice;

    if (!m_systemContext.isEmpty()) {
        body["system"] = m_systemContext;
    }

    QNetworkRequest request(QUrl("https://api.anthropic.com/v1/messages"));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setTransferTimeout(kInferenceTransferTimeoutMs);
    request.setRawHeader("anthropic-version", "2023-06-01");
    if (m_authMethod) {
        m_authMethod->applyAuth(request);
    } else {
        request.setRawHeader("x-api-key", m_apiKey.toUtf8());
    }

    m_activeReply = m_nam.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    watchChatReply(m_activeReply, ChatSse::Format::Anthropic,
                   [this](QNetworkReply *reply, const ChatSse *stream, bool closedAtTerminalEvent) {
        if (reply == m_activeReply)
            handleResponse(reply, stream, closedAtTerminalEvent);
    });
}

void AnthropicProvider::handleResponse(QNetworkReply *reply, const ChatSse *stream, bool closedAtTerminalEvent) {
    m_activeReply = nullptr;
    if (!reply) return;
    reply->deleteLater();
    if (reportOversizedReply(reply, stream))
        return;
    if (completeChatStream(reply, stream, closedAtTerminalEvent,
                           [this](const QByteArray &body) { processResponseBody(body); }))
        return;

    if (reply->error() != QNetworkReply::NoError) {
        QByteArray responseData = reply->readAll();
        QJsonDocument doc = QJsonDocument::fromJson(responseData);
        QString detail;
        if (doc.isObject() && doc.object().contains("error")) {
            detail = doc.object()["error"].toObject()["message"].toString();
        }
        if (detail.isEmpty()) {
            detail = reply->errorString();
        }
        emit responseError("Anthropic error: " + detail);
        return;
    }

    processResponseBody(reply->readAll());
}

void AnthropicProvider::processResponseBody(const QByteArray &responseData) {
    QJsonDocument doc = QJsonDocument::fromJson(responseData);
    if (!doc.isObject()) {
        emit responseError("Invalid response from Anthropic.");
        return;
    }

    QJsonObject root = doc.object();
    QJsonArray content = root["content"].toArray();
    QString stopReason = root["stop_reason"].toString();

    // Collect text blocks and find tool_use blocks
    QString combinedText;
    ToolCall toolCall;
    bool hasToolUse = false;

    for (const QJsonValue &block : content) {
        QJsonObject obj = block.toObject();
        QString type = obj["type"].toString();

        if (type == "text") {
            if (!combinedText.isEmpty())
                combinedText += "\n";
            combinedText += obj["text"].toString();
        } else if (type == "tool_use") {
            hasToolUse = true;
            toolCall.id = obj["id"].toString();
            toolCall.name = obj["name"].toString();
            toolCall.arguments = QString::fromUtf8(
                QJsonDocument(obj["input"].toObject()).toJson(QJsonDocument::Compact));
            toolCall.textBefore = combinedText;
        }
    }

    if (hasToolUse && stopReason == "tool_use") {
        // Save the full assistant message for the continuation
        QJsonObject assistantMsg;
        assistantMsg["role"] = "assistant";
        assistantMsg["content"] = content;
        m_pendingAssistantMessage = assistantMsg;

        emit toolCallReceived(toolCall);
    } else {
        // A tool_use block in a response that stopped for another reason
        // (max_tokens) is cut off: it is not run, and the API rejects every
        // later request while history holds a tool_use without its
        // tool_result, so only the text blocks are kept
        QJsonArray textOnly;
        for (const QJsonValue &block : content) {
            if (block.toObject()["type"].toString() != "tool_use")
                textOnly.append(block);
        }
        if (!textOnly.isEmpty()) {
            QJsonObject assistantMsg;
            assistantMsg["role"] = "assistant";
            assistantMsg["content"] = textOnly;
            m_conversationHistory.append(assistantMsg);
        }

        if (hasToolUse) {
            if (!combinedText.isEmpty())
                emit responseReceived(combinedText);
            emit responseError(QStringLiteral("The response was cut off (%1) before its tool call "
                                              "was complete; the tool call was not run.")
                                   .arg(stopReason.isEmpty() ? QStringLiteral("no stop reason") : stopReason));
        } else if (stopReason == "max_tokens" || stopReason == "model_context_window_exceeded") {
            if (!combinedText.isEmpty())
                emit responseReceived(combinedText);
            emit responseError("The reply reached a token limit and may be incomplete.");
        } else if (combinedText.isEmpty()) {
            emit responseError("No response from Anthropic.");
        } else {
            emit responseReceived(combinedText);
        }
    }
}

void AnthropicProvider::cancel() {
    m_pendingAssistantMessage = {};
    if (m_activeReply) {
        m_activeReply->disconnect(this);
        m_activeReply->abort();
        m_activeReply->deleteLater();
        m_activeReply = nullptr;
    }
}

} // namespace agent
