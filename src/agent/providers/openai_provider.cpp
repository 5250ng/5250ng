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

#include "openai_provider.h"
#include "agent/config.h"
#include "agent/auth/auth_method.h"
#include "agent/tool_definitions.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkRequest>
#include <QRegularExpression>

namespace agent {

static const auto dsmlPrefix = QStringLiteral("<\uFF5CDSML\uFF5C");

static bool hasRawDsmlToolCall(const QString &content) {
    // DeepSeek-compatible servers can return unparsed DSML as assistant prose.
    static const QRegularExpression marker(QStringLiteral(
        R"((?:^|\n)[ \t]*<\x{FF5C}DSML\x{FF5C}[ \t]*(?:tool_calls|calls|invoke|parameter)\b)"));
    return marker.match(content).hasMatch();
}

static std::function<QString(const QString &)> localChatPreview() {
    return [tail = QString(), blocked = false](const QString &chunk) mutable -> QString {
        if (blocked)
            return {};
        tail += chunk;
        const auto marker = tail.indexOf(dsmlPrefix);
        if (marker >= 0) {
            blocked = true;
            return tail.left(marker);
        }

        // A server can split the marker across separate SSE events.
        auto held = qMin(tail.size(), dsmlPrefix.size() - 1);
        while (held > 0 && !tail.endsWith(QStringView(dsmlPrefix).first(held)))
            --held;
        const QString visible = tail.chopped(held);
        tail = tail.right(held);
        return visible;
    };
}

static const auto rawToolCallError = QStringLiteral(
    "The local model returned a tool call that could not be parsed or was cut off. "
    "The tool call was not run.");


OpenAiProvider::OpenAiProvider(QObject *parent)
    : Provider(parent), m_endpoint(defaultChatEndpoint()) {}

OpenAiProvider::OpenAiProvider(const QString &localServerUrl, QObject *parent)
    : OpenAiProvider(localChatEndpoint(localServerUrl), parent) {}

OpenAiProvider::OpenAiProvider(const QUrl &localEndpoint, QObject *parent)
    : Provider(parent), m_local(true), m_endpoint(localEndpoint) {}

QUrl OpenAiProvider::defaultChatEndpoint() {
    return QUrl(QStringLiteral("https://api.openai.com/v1/chat/completions"));
}

QUrl OpenAiProvider::localChatEndpoint(const QString &serverUrl) {
    QUrl url(serverUrl.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https") ||
        url.host().isEmpty() || url.authority().contains('@') || url.hasQuery() ||
        url.hasFragment() || url.port() == 0)
        return {};

    QString path = url.path(QUrl::FullyEncoded);
    while (path.endsWith('/'))
        path.chop(1);
    if (path.isEmpty())
        path = "/v1";
    if (!path.endsWith("/chat/completions"))
        path += "/chat/completions";
    url.setPath(path, QUrl::StrictMode);
    return url;
}

QStringList OpenAiProvider::availableModels() const {
    if (m_local)
        return {};
    return {
        "gpt-4o",
        "gpt-4o-mini",
        "gpt-4-turbo",
        "gpt-3.5-turbo",
    };
}

bool OpenAiProvider::isConfigured() const {
    if (m_local)
        return !m_endpoint.isEmpty() && !m_model.trimmed().isEmpty();
    if (m_authMethod && m_authMethod->isAuthenticated() && !m_model.isEmpty())
        return true;
    return !m_apiKey.isEmpty() && !m_model.isEmpty();
}

void OpenAiProvider::sendMessage(const QString &userMessage, const QString &systemContext) {
    sendMessage(userMessage, systemContext, true);
}

void OpenAiProvider::testLocalConnection() {
    sendMessage("Say OK.", "Reply with only the word OK.", false);
}

void OpenAiProvider::sendMessage(const QString &userMessage, const QString &systemContext,
                                 bool includeTools) {
    if (!isConfigured()) {
        emit responseError(m_local
            ? QStringLiteral("Enter a server URL and model in Settings \u2192 AI \u2192 Provider.")
            : QStringLiteral("OpenAI provider is not configured. Set up authentication and a model in Settings \u2192 AI \u2192 Provider."));
        return;
    }

    cancel();
    m_systemContext = systemContext;

    // Append user message to conversation history
    QJsonObject userMsg;
    userMsg["role"] = "user";
    userMsg["content"] = userMessage;
    m_conversationHistory.append(userMsg);

    sendRequest(includeTools);
}

void OpenAiProvider::sendToolResult(const ToolResult &result) {
    // Append the assistant message that contained the tool_calls
    if (!m_pendingAssistantMessage.isEmpty()) {
        m_conversationHistory.append(m_pendingAssistantMessage);
        m_pendingAssistantMessage = QJsonObject();
    }

    // Append tool result message
    QJsonObject toolMsg;
    toolMsg["role"] = "tool";
    toolMsg["tool_call_id"] = result.toolCallId;
    toolMsg["content"] = result.success
        ? result.output
        : QStringLiteral("Error: %1").arg(result.output);
    m_conversationHistory.append(toolMsg);

    if (result.continueTurn)
        sendRequest();
}

void OpenAiProvider::clearHistory() {
    m_conversationHistory = QJsonArray();
    m_pendingAssistantMessage = QJsonObject();
}

void OpenAiProvider::sendRequest(bool includeTools) {
    cancel();
    if (m_authMethod && m_authMethod->type() == AuthType::OAuth && !m_authMethod->isAuthenticated()) {
        emit responseError(QStringLiteral("Sign in again before sending another request."));
        return;
    }


    // Build messages array: system + conversation history
    QJsonArray messages;
    if (!m_systemContext.isEmpty()) {
        QJsonObject sysMsg;
        sysMsg["role"] = "system";
        sysMsg["content"] = m_systemContext;
        messages.append(sysMsg);
    }
    for (const QJsonValue &msg : m_conversationHistory) {
        messages.append(msg);
    }

    QJsonObject body;
    body["model"] = m_model;
    body["messages"] = messages;
    const int limit = AgentConfig::instance().responseTokenLimit();
    if (limit > 0)
        body[m_local ? "max_tokens" : "max_completion_tokens"] = limit;
    if (includeTools && AgentConfig::instance().streamResponses())
        body["stream"] = true;
    if (includeTools) {
        const auto tools = openaiToolsArray();
        if (!m_local || !tools.isEmpty())
            body["tools"] = tools;
        // The hosted API supports requesting only one tool call. Compatible
        // local servers often require that this parameter be omitted.
        if (!m_local)
            body["parallel_tool_calls"] = false;
    }

    QNetworkRequest request(m_endpoint);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setTransferTimeout(kInferenceTransferTimeoutMs);
    if (m_local) {
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::SameOriginRedirectPolicy);
    }
    if (!m_local && m_authMethod) {
        m_authMethod->applyAuth(request);
    } else if (!m_apiKey.isEmpty()) {
        request.setRawHeader("Authorization", ("Bearer " + m_apiKey).toUtf8());
    }

    m_activeReply = m_nam.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    watchChatReply(m_activeReply, ChatSse::Format::OpenAi,
                   [this](QNetworkReply *reply, const ChatSse *stream, bool closedAtTerminalEvent) {
        if (reply == m_activeReply)
            handleResponse(reply, stream, closedAtTerminalEvent);
    }, m_local ? localChatPreview() : std::function<QString(const QString &)>{});
}

void OpenAiProvider::handleResponse(QNetworkReply *reply, const ChatSse *stream, bool closedAtTerminalEvent) {
    m_activeReply = nullptr;
    if (!reply) return;
    reply->deleteLater();
    if (reportOversizedReply(reply, stream))
        return;
    if (m_local && stream && hasRawDsmlToolCall(stream->visibleText()) &&
        (!stream->isFinished() || (!closedAtTerminalEvent && reply->error() != QNetworkReply::NoError) ||
         stream->responseBody().isEmpty())) {
        emit responseError(rawToolCallError);
        return;
    }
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
        emit responseError(displayName() + " error: " + detail);
        return;
    }

    processResponseBody(reply->readAll());
}

void OpenAiProvider::processResponseBody(const QByteArray &responseData) {
    QJsonDocument doc = QJsonDocument::fromJson(responseData);
    if (!doc.isObject()) {
        emit responseError(QStringLiteral("Invalid response from %1.").arg(displayName()));
        return;
    }

    QJsonArray choices = doc.object()["choices"].toArray();
    if (choices.isEmpty()) {
        emit responseError(QStringLiteral("No response from %1.").arg(displayName()));
        return;
    }

    QJsonObject choice = choices[0].toObject();
    QJsonObject message = choice["message"].toObject();
    QString finishReason = choice["finish_reason"].toString();

    // Check for tool calls
    QJsonArray toolCalls = message["tool_calls"].toArray();
    const QString content = message["content"].toString();
    if (m_local && (toolCalls.isEmpty() || finishReason != "tool_calls") &&
        hasRawDsmlToolCall(content)) {
        emit responseError(rawToolCallError);
        return;
    }
    if (!toolCalls.isEmpty() && finishReason == "tool_calls") {
        // Save the full assistant message for continuation
        m_pendingAssistantMessage = message;
        if (m_local && toolCalls.size() > 1)
            m_pendingAssistantMessage["tool_calls"] = QJsonArray{toolCalls.at(0)};

        QJsonObject tc = toolCalls[0].toObject();
        QJsonObject function = tc["function"].toObject();

        ToolCall toolCall;
        toolCall.id = tc["id"].toString();
        toolCall.name = function["name"].toString();
        toolCall.arguments = function["arguments"].toString();
        // OpenAI may include text content alongside tool calls
        toolCall.textBefore = message["content"].toString();

        emit toolCallReceived(toolCall);
    } else {
        // tool_calls in a response that stopped for another reason (length)
        // are cut off: they are not run, and the API rejects every later
        // request while history holds tool calls without their tool
        // messages, so they are dropped from the stored message
        const bool cutOffToolCall = !toolCalls.isEmpty();
        QJsonObject stored = message;
        stored.remove("tool_calls");
        // An assistant message without content or tool calls is invalid in
        // history too (content_filter gives one)
        if (!content.isEmpty())
            m_conversationHistory.append(stored);

        if (cutOffToolCall) {
            if (!content.isEmpty())
                emit responseReceived(content);
            emit responseError(QStringLiteral("The response was cut off (%1) before its tool call "
                                              "was complete; the tool call was not run.")
                                   .arg(finishReason.isEmpty() ? QStringLiteral("no finish reason") : finishReason));
        } else if (finishReason == "length") {
            if (!content.isEmpty())
                emit responseReceived(content);
            emit responseError("The reply reached a token limit and may be incomplete.");
        } else if (content.isEmpty()) {
            emit responseError(QStringLiteral("No response from %1.").arg(displayName()));
        } else {
            emit responseReceived(content);
        }
    }
}

void OpenAiProvider::cancel() {
    m_pendingAssistantMessage = {};
    if (m_activeReply) {
        m_activeReply->disconnect(this);
        m_activeReply->abort();
        m_activeReply->deleteLater();
        m_activeReply = nullptr;
    }
}

} // namespace agent
