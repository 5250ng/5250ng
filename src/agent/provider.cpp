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

#include "provider.h"
#include "auth/auth_method.h"
#include "auth/oauth_auth.h"
#include "config.h"
#include "providers/anthropic_provider.h"
#include "providers/openai_provider.h"
#include "providers/local_api_provider.h"
#include <QNetworkReply>
#include <memory>
#include <utility>

namespace agent {

static bool isChatEventStream(const QNetworkReply *reply) {
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status < 200 || status >= 300)
        return false;
    return reply->header(QNetworkRequest::ContentTypeHeader).toString()
        .section(';', 0, 0).trimmed().compare(QLatin1String("text/event-stream"), Qt::CaseInsensitive) == 0;
}

static constexpr qint64 maxJsonResponseBytes = 16 * 1024 * 1024;
static constexpr auto oversizedReplyProperty = "oversizedInferenceReply";

void Provider::limitReplyBuffer(QNetworkReply *reply, bool allowEventStream) {
    // Leave room for one byte beyond the limit so a stalled oversized
    // response can be distinguished from an exactly sized valid one.
    reply->setReadBufferSize(maxJsonResponseBytes + 1);
    connect(reply, &QNetworkReply::readyRead, this, [reply, allowEventStream] {
        if (allowEventStream && isChatEventStream(reply))
            return;
        if (reply->bytesAvailable() > maxJsonResponseBytes) {
            reply->setProperty(oversizedReplyProperty, true);
            reply->abort();
        }
    });
}

bool Provider::reportOversizedReply(QNetworkReply *reply, const ChatSse *stream) {
    if (reply->property(oversizedReplyProperty).toBool()
        || (!stream && reply->bytesAvailable() > maxJsonResponseBytes)) {
        emit responseError(QStringLiteral("%1: The provider response exceeded 16 MiB.").arg(displayName()));
        return true;
    }
    return false;
}

bool Provider::completeChatStream(QNetworkReply *reply, const ChatSse *stream, bool closedAtTerminalEvent,
                                   const std::function<void(const QByteArray &)> &process) {
    if (!stream)
        return false;
    const QByteArray body = stream->responseBody();
    const bool transportComplete = closedAtTerminalEvent || reply->error() == QNetworkReply::NoError;
    if (!body.isEmpty() && transportComplete) {
        process(body);
    } else {
        if (!stream->visibleText().isEmpty())
            emit responseReceived(stream->visibleText());
        QString error = stream->error();
        if (error.isEmpty()) {
            error = transportComplete
                ? QStringLiteral("The response stream ended before it finished.") : reply->errorString();
        }
        emit responseError(QStringLiteral("%1: %2").arg(displayName(), error));
    }
    return true;
}

void Provider::watchChatReply(QNetworkReply *reply, ChatSse::Format format,
                              const std::function<void(QNetworkReply *, const ChatSse *, bool)> &done,
                              std::function<QString(const QString &)> preview) {
    limitReplyBuffer(reply, true);
    struct StreamState {
        ChatSse stream;
        std::function<QString(const QString &)> preview;
        bool closedAtTerminalEvent = false;
    };
    const auto state = std::make_shared<StreamState>(StreamState{ChatSse(format), std::move(preview)});
    const auto consume = [this, reply, state] {
        if (state->stream.error().isEmpty() && !state->stream.isFinished() && isChatEventStream(reply)) {
            const auto chunks = state->stream.feed(reply->readAll());
            for (const auto &chunk : chunks) {
                const auto visible = state->preview ? state->preview(chunk) : chunk;
                if (!visible.isEmpty())
                    emit streamingChunk(visible);
            }
        }
    };
    connect(reply, &QNetworkReply::readyRead, this, [reply, state, consume] {
        consume();
        if (!reply->isRunning())
            return;
        // A terminal SSE event completes the application reply. Closing the
        // HTTP request here also stops peers that keep the stream open.
        state->closedAtTerminalEvent = state->stream.isFinished() && reply->error() == QNetworkReply::NoError;
        if (state->closedAtTerminalEvent || !state->stream.error().isEmpty())
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [reply, state, consume, done] {
        consume();
        done(reply, isChatEventStream(reply) ? &state->stream : nullptr, state->closedAtTerminalEvent);
    });
}

void Provider::setAuthMethod(AuthMethod *auth) {
    if (m_authMethod == auth)
        return;
    if (m_authMethod && m_authMethod->parent() == this) {
        disconnect(m_authMethod, nullptr, this, nullptr);
        m_authMethod->deleteLater();
    }
    m_authMethod = auth;
    if (m_authMethod) {
        m_authMethod->setParent(this);
        connect(m_authMethod, &AuthMethod::authenticationFailed, this, &Provider::authenticationFailed);
        connect(m_authMethod, &AuthMethod::tokenRefreshed, this, &Provider::tokenRefreshed);
    }
}

void Provider::applySettingsFrom(Provider &configured) {
    setModel(configured.model());
    setApiKey(configured.apiKey());
    auto *auth = std::exchange(configured.m_authMethod, nullptr);
    if (auth)
        disconnect(auth, nullptr, &configured, nullptr);
    setAuthMethod(auth);
}

Provider *createConfiguredLocalProvider(const LocalProviderConfig &config, QObject *parent) {
    const auto server = localServerUrl(config.serverUrl);
    const auto fromPath = localFlavorFromPath(server);
    auto flavor = config.flavor;
    if (flavor == LocalApiFlavor::Auto)
        flavor = fromPath == LocalApiFlavor::Auto ? config.detectedFlavor : fromPath;
    const auto endpoint = localInferenceEndpoint(server, flavor);

    Provider *provider;
    if (flavor == LocalApiFlavor::ChatCompletions)
        provider = new OpenAiProvider(endpoint, parent);
    else
        provider = new LocalApiProvider(flavor, endpoint, parent);
    provider->setModel(config.model);
    provider->setApiKey(config.apiKey);
    return provider;
}

Provider *createConfiguredProvider(const AgentConfig &config, QObject *parent) {
    if (config.activeProviderId() == kLocalProviderId)
        return createConfiguredLocalProvider(config.localProvider(), parent);

    const bool anthropic = config.activeProviderId() == "anthropic";
    Provider *provider = anthropic
        ? static_cast<Provider *>(new AnthropicProvider(parent))
        : new OpenAiProvider(parent);
    provider->setModel(anthropic ? config.anthropicModel() : config.openaiModel());
    const auto authType = anthropic ? config.anthropicAuthType() : config.openaiAuthType();
    if (authType == AuthType::OAuth) {
        auto *auth = new OAuthAuth(
            anthropic ? config.anthropicOAuthConfig() : config.openaiOAuthConfig(),
            provider->id(), provider);
        auth->loadFromStorage();
        provider->setAuthMethod(auth);
    } else {
        provider->setApiKey(anthropic ? config.anthropicApiKey() : config.openaiApiKey());
    }
    return provider;
}

} // namespace agent
