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

#include "script_generator.h"
#include "config.h"
#include "screen_context.h"
#include "auth/auth_method.h"
#include "provider.h"
#include "providers/openai_provider.h"
#include "providers/local_api_provider.h"
#include <5250script/script_parser.h>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkRequest>

namespace agent {

ScriptGeneratorSubagent::ScriptGeneratorSubagent(QObject *parent)
    : QObject(parent) {}

void ScriptGeneratorSubagent::configure(const Provider &provider) {
    m_providerId = provider.id();
    m_localFlavor = provider.localApiFlavor();
    m_model = provider.model();
    m_apiKey = provider.apiKey();
    m_endpoint = provider.inferenceEndpoint();
    m_authMethod = m_providerId == kLocalProviderId ? nullptr : provider.authMethod();
}

void ScriptGeneratorSubagent::generate(const QString &task,
                                       const QString &screenContext) {
    cancel();
    if (m_authMethod && m_authMethod->type() == AuthType::OAuth && !m_authMethod->isAuthenticated()) {
        emit generationError(QStringLiteral("Sign in again before generating a script."));
        return;
    }
    if (m_providerId == kLocalProviderId && (m_endpoint.isEmpty() || m_model.trimmed().isEmpty())) {
        emit generationError("Enter a server URL and model before generating a script with a local provider.");
        return;
    }

    QString promptTemplate = loadPromptTemplate();
    if (promptTemplate.isEmpty()) {
        emit generationError("Could not load 5250script prompt template.");
        return;
    }

    const QString request = QStringLiteral("Task: %1"
        "\n\nGenerate a 5250script that accomplishes this task. "
        "Output ONLY the script code, no explanations.").arg(task);
    const QString userMessage = userMessageWithScreen(request, screenContext);
    promptTemplate += kUntrustedScreenInstructions;

    if (m_providerId == kLocalProviderId && m_localFlavor != LocalApiFlavor::ChatCompletions) {
        sendLocalRequest(promptTemplate, userMessage);
    } else if (m_providerId == "anthropic") {
        sendAnthropicRequest(promptTemplate, userMessage);
    } else {
        sendOpenAiRequest(promptTemplate, userMessage);
    }
}

void ScriptGeneratorSubagent::cancel() {
    if (m_activeReply) {
        m_activeReply->disconnect(this);
        m_activeReply->abort();
        m_activeReply->deleteLater();
        m_activeReply = nullptr;
    }
}

// ---------------------------------------------------------------------------
// Anthropic
// ---------------------------------------------------------------------------

void ScriptGeneratorSubagent::sendAnthropicRequest(
    const QString &systemPrompt, const QString &userMessage) {

    QJsonArray messages;
    QJsonObject userMsg;
    userMsg["role"] = "user";
    userMsg["content"] = userMessage;
    messages.append(userMsg);

    QJsonObject body;
    body["model"] = m_model;
    const int limit = AgentConfig::instance().responseTokenLimit();
    body["max_tokens"] = limit > 0 ? limit : kDefaultAnthropicResponseTokens;
    body["messages"] = messages;
    body["system"] = systemPrompt;

    QNetworkRequest request(
        QUrl("https://api.anthropic.com/v1/messages"));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setTransferTimeout(kInferenceTransferTimeoutMs);
    request.setRawHeader("anthropic-version", "2023-06-01");
    if (m_authMethod) {
        m_authMethod->applyAuth(request);
    } else {
        request.setRawHeader("x-api-key", m_apiKey.toUtf8());
    }

    m_activeReply = m_nam.post(
        request, QJsonDocument(body).toJson(QJsonDocument::Compact));

    connect(m_activeReply, &QNetworkReply::finished, this, [this]() {
        QNetworkReply *reply = m_activeReply;
        m_activeReply = nullptr;
        if (!reply) return;
        reply->deleteLater();

        if (reply->error() != QNetworkReply::NoError) {
            QByteArray data = reply->readAll();
            QJsonDocument doc = QJsonDocument::fromJson(data);
            QString detail;
            if (doc.isObject() && doc.object().contains("error"))
                detail = doc.object()["error"].toObject()["message"].toString();
            if (detail.isEmpty())
                detail = reply->errorString();
            emit generationError("Anthropic error: " + detail);
            return;
        }

        QByteArray data = reply->readAll();
        QJsonDocument doc = QJsonDocument::fromJson(data);
        if (!doc.isObject()) {
            emit generationError("Invalid response from Anthropic subagent.");
            return;
        }

        const QString stopReason = doc.object()["stop_reason"].toString();
        if (stopReason == "max_tokens" || stopReason == "model_context_window_exceeded") {
            emit generationError("The generated script reached a token limit. Ask for a shorter script.");
            return;
        }

        QJsonArray content = doc.object()["content"].toArray();
        QString text;
        for (const QJsonValue &block : content) {
            if (block.toObject()["type"].toString() == "text") {
                if (!text.isEmpty()) text += '\n';
                text += block.toObject()["text"].toString();
            }
        }

        if (text.isEmpty()) {
            emit generationError("Empty response from Anthropic subagent.");
            return;
        }

        acceptGeneratedScript(text);
    });
}

// ---------------------------------------------------------------------------
// OpenAI
// ---------------------------------------------------------------------------

void ScriptGeneratorSubagent::sendOpenAiRequest(
    const QString &systemPrompt, const QString &userMessage) {

    QJsonArray messages;
    QJsonObject sysMsg;
    sysMsg["role"] = "system";
    sysMsg["content"] = systemPrompt;
    messages.append(sysMsg);

    QJsonObject userMsg;
    userMsg["role"] = "user";
    userMsg["content"] = userMessage;
    messages.append(userMsg);

    QJsonObject body;
    body["model"] = m_model;
    body["messages"] = messages;

    const bool local = m_providerId == kLocalProviderId;
    const int limit = AgentConfig::instance().responseTokenLimit();
    if (limit > 0)
        body[local ? "max_tokens" : "max_completion_tokens"] = limit;
    const QString providerName = local ? QStringLiteral("local AI server") : QStringLiteral("OpenAI subagent");
    QNetworkRequest request(local || !m_endpoint.isEmpty()
        ? m_endpoint : OpenAiProvider::defaultChatEndpoint());
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setTransferTimeout(kInferenceTransferTimeoutMs);
    if (local) {
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::SameOriginRedirectPolicy);
    }
    if (m_authMethod) {
        m_authMethod->applyAuth(request);
    } else if (!local || !m_apiKey.isEmpty()) {
        request.setRawHeader("Authorization",
                             ("Bearer " + m_apiKey).toUtf8());
    }

    m_activeReply = m_nam.post(
        request, QJsonDocument(body).toJson(QJsonDocument::Compact));

    connect(m_activeReply, &QNetworkReply::finished, this, [this, local, providerName]() {
        QNetworkReply *reply = m_activeReply;
        m_activeReply = nullptr;
        if (!reply) return;
        reply->deleteLater();

        if (reply->error() != QNetworkReply::NoError) {
            QByteArray data = reply->readAll();
            QJsonDocument doc = QJsonDocument::fromJson(data);
            QString detail;
            if (doc.isObject() && doc.object().contains("error"))
                detail = doc.object()["error"].toObject()["message"].toString();
            if (detail.isEmpty())
                detail = reply->errorString();
            const QString source = local ? QStringLiteral("Local AI server") : QStringLiteral("OpenAI");
            emit generationError(QStringLiteral("%1 error: %2").arg(source, detail));
            return;
        }

        QByteArray data = reply->readAll();
        QJsonDocument doc = QJsonDocument::fromJson(data);
        if (!doc.isObject()) {
            emit generationError(QStringLiteral("Invalid response from %1.").arg(providerName));
            return;
        }

        QJsonArray choices = doc.object()["choices"].toArray();
        if (choices.isEmpty()) {
            emit generationError(QStringLiteral("Empty response from %1.").arg(providerName));
            return;
        }

        const QJsonObject choice = choices.at(0).toObject();
        if (choice["finish_reason"].toString() == "length") {
            emit generationError("The generated script reached a token limit. Ask for a shorter script.");
            return;
        }

        QString text = choice["message"].toObject()["content"].toString();
        if (text.isEmpty()) {
            emit generationError(QStringLiteral("Empty content from %1.").arg(providerName));
            return;
        }

        acceptGeneratedScript(text);
    });
}

void ScriptGeneratorSubagent::sendLocalRequest(const QString &systemPrompt, const QString &userMessage) {
    const QJsonArray messages{QJsonObject{{"role", "user"}, {"content", userMessage}}};
    const auto body = localRequestBody(m_localFlavor, m_model, systemPrompt, messages,
                                       AgentConfig::instance().responseTokenLimit());
    const auto request = localApiRequest(m_endpoint, m_localFlavor, m_apiKey);
    auto *reply = m_nam.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_activeReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        if (m_activeReply != reply)
            return;
        m_activeReply = nullptr;
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300) {
            emit generationError(status > 0
                ? QStringLiteral("Local AI (%1) returned HTTP %2.").arg(localApiName(m_localFlavor)).arg(status)
                : QStringLiteral("Could not reach Local AI (%1).").arg(localApiName(m_localFlavor)));
            return;
        }
        const auto response = parseLocalApiReply(m_localFlavor, reply->readAll());
        if (!response.error.isEmpty())
            emit generationError(response.error);
        else if (response.call)
            emit generationError("The script generator returned a tool call instead of a script.");
        else
            acceptGeneratedScript(response.text);
    });
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

void ScriptGeneratorSubagent::acceptGeneratedScript(const QString &text) {
    const QString script = stripCodeFences(text);
    if (script.isEmpty()) {
        emit generationError("The generated script is empty.");
        return;
    }
    core::scripting::ScriptParser parser;
    const auto parsed = parser.parse(script);
    if (parsed.hasErrors()) {
        QStringList errors;
        for (const auto &error : parsed.errors)
            errors << QStringLiteral("Line %1: %2").arg(error.line).arg(error.message);
        emit generationError("The generated script has syntax errors. Correct them and try again.\n" +
                             errors.join('\n'));
        return;
    }
    if (!parsed.root || (parsed.root->children.isEmpty() && parsed.functions.isEmpty())) {
        emit generationError(QStringLiteral("The generated script must contain at least one statement."));
        return;
    }
    emit scriptGenerated(script);
}

QString ScriptGeneratorSubagent::loadPromptTemplate() {
    QFile f(":/agent/5250script_prompt.md");
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.readAll());
}

QString ScriptGeneratorSubagent::stripCodeFences(const QString &text) {
    QString result = text.trimmed();
    // Remove leading ```... line
    if (result.startsWith("```")) {
        int newline = result.indexOf('\n');
        if (newline >= 0)
            result = result.mid(newline + 1);
    }
    // Remove trailing ``` line
    if (result.endsWith("```")) {
        int lastNewline = result.lastIndexOf('\n');
        if (lastNewline >= 0)
            result = result.left(lastNewline);
    }
    return result.trimmed();
}

} // namespace agent
