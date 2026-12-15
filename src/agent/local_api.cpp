// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "local_api.h"
#include "config.h"
#include "provider.h"
#include "tool_definitions.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTimer>
#include <algorithm>
#include <array>
#include <utility>

namespace agent {

namespace {
constexpr std::array candidates{LocalApiFlavor::ChatCompletions, LocalApiFlavor::Ollama,
                                LocalApiFlavor::Messages, LocalApiFlavor::Responses};

QString encodedPath(const QUrl &url) {
    QString path = url.path(QUrl::FullyEncoded);
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    return path;
}

QString routeFor(LocalApiFlavor flavor) {
    switch (flavor) {
    case LocalApiFlavor::ChatCompletions: return QStringLiteral("/chat/completions");
    case LocalApiFlavor::Responses: return QStringLiteral("/responses");
    case LocalApiFlavor::Messages: return QStringLiteral("/messages");
    case LocalApiFlavor::Ollama: return QStringLiteral("/api/chat");
    case LocalApiFlavor::Auto: return {};
    }
    return {};
}

QUrl withPath(QUrl server, const QString &path) {
    server.setPath(path, QUrl::StrictMode);
    return server;
}
} // namespace

QString localApiName(LocalApiFlavor flavor) {
    switch (flavor) {
    case LocalApiFlavor::ChatCompletions: return QCoreApplication::translate("LocalApi", "OpenAI Chat Completions");
    case LocalApiFlavor::Responses: return QCoreApplication::translate("LocalApi", "OpenAI Responses");
    case LocalApiFlavor::Messages: return QCoreApplication::translate("LocalApi", "Anthropic Messages");
    case LocalApiFlavor::Ollama: return QCoreApplication::translate("LocalApi", "Ollama native");
    case LocalApiFlavor::Auto: return QCoreApplication::translate("LocalApi", "Auto-detect");
    }
    return {};
}

QUrl localServerUrl(const QString &server) {
    const QUrl url(server.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https") ||
        url.host().isEmpty() || url.authority().contains('@') || url.hasQuery() ||
        url.hasFragment() || url.port() == 0)
        return {};
    return url;
}

bool sameLocalOrigin(const QUrl &left, const QUrl &right) {
    const int defaultPort = left.scheme() == "https" ? 443 : 80;
    return !left.isEmpty() && !right.isEmpty() &&
        left.scheme() == right.scheme() && left.host() == right.host() &&
        left.port(defaultPort) == right.port(defaultPort);
}

bool isProbeableLocalUrl(const QUrl &server) {
    const auto path = encodedPath(server);
    return !server.isEmpty() && (path.isEmpty() || path == "/v1");
}

LocalApiFlavor localFlavorFromPath(const QUrl &server) {
    const auto path = encodedPath(server);
    if (path == "/api")
        return LocalApiFlavor::Ollama;
    for (auto flavor : candidates) {
        if (path.endsWith(routeFor(flavor)))
            return flavor;
    }
    return LocalApiFlavor::Auto;
}

QUrl localInferenceEndpoint(const QUrl &server, LocalApiFlavor flavor) {
    if (server.isEmpty() || flavor == LocalApiFlavor::Auto)
        return {};
    auto path = encodedPath(server);
    const auto typedFlavor = localFlavorFromPath(server);
    if (typedFlavor == flavor && !(flavor == LocalApiFlavor::Ollama && path == "/api"))
        return server;

    // An explicit choice can replace the API route while retaining a proxy prefix.
    if (typedFlavor != LocalApiFlavor::Auto)
        path.chop(path == "/api" ? 4 : routeFor(typedFlavor).size());
    if (flavor == LocalApiFlavor::Ollama) {
        if (path.endsWith("/v1"))
            path.chop(3);
        return withPath(server, path + routeFor(flavor));
    }
    if (path.isEmpty() || typedFlavor == LocalApiFlavor::Ollama)
        path += "/v1";
    return withPath(server, path + routeFor(flavor));
}

QUrl localModelEndpoint(const QUrl &server, LocalApiFlavor flavor) {
    const auto endpoint = localInferenceEndpoint(server, flavor);
    if (endpoint.isEmpty())
        return {};
    auto path = encodedPath(endpoint);
    path.chop(routeFor(flavor).size());
    return withPath(endpoint, path + (flavor == LocalApiFlavor::Ollama ? "/api/tags" : "/models"));
}

QNetworkRequest localApiRequest(const QUrl &url, LocalApiFlavor flavor, const QString &key) {
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(kInferenceTransferTimeoutMs);
    if (flavor == LocalApiFlavor::Messages) {
        request.setRawHeader("anthropic-version", "2023-06-01");
        if (!key.isEmpty())
            request.setRawHeader("x-api-key", key.toUtf8());
    } else if (!key.isEmpty()) {
        request.setRawHeader("Authorization", (QStringLiteral("Bearer ") + key).toUtf8());
    }
    return request;
}

QJsonObject localRequestBody(LocalApiFlavor flavor, const QString &model, const QString &system,
                             QJsonArray messages, int limit, bool tools) {
    QJsonObject body{{"model", model}};
    if (flavor == LocalApiFlavor::Messages) {
        body["messages"] = messages;
        if (!system.isEmpty())
            body["system"] = system;
        body["max_tokens"] = limit > 0 ? limit : kDefaultAnthropicResponseTokens;
        if (tools) {
            const auto definitions = anthropicToolsArray();
            if (!definitions.isEmpty()) {
                body["tools"] = definitions;
                body["tool_choice"] = QJsonObject{{"type", "auto"}, {"disable_parallel_tool_use", true}};
            }
        }
    } else if (flavor == LocalApiFlavor::Responses) {
        body["input"] = messages;
        if (!system.isEmpty())
            body["instructions"] = system;
        body["store"] = false;
        if (tools)
            body["include"] = QJsonArray{QStringLiteral("reasoning.encrypted_content")};
        if (limit > 0)
            body["max_output_tokens"] = limit;
        if (tools) {
            QJsonArray definitions;
            for (const auto &definition : openaiToolsArray()) {
                auto function = definition.toObject().value("function").toObject();
                function["type"] = "function";
                function["strict"] = false;
                definitions.append(function);
            }
            if (!definitions.isEmpty()) {
                body["tools"] = definitions;
                body["parallel_tool_calls"] = false;
            }
        }
    } else {
        if (!system.isEmpty())
            messages.prepend(QJsonObject{{"role", "system"}, {"content", system}});
        body["messages"] = messages;
        if (flavor == LocalApiFlavor::Ollama) {
            body["stream"] = false;
            if (limit > 0)
                body["options"] = QJsonObject{{"num_predict", limit}};
        } else if (limit > 0) {
            body["max_tokens"] = limit;
        }
        if (tools) {
            const auto definitions = openaiToolsArray();
            if (!definitions.isEmpty())
                body["tools"] = definitions;
        }
    }
    return body;
}

namespace {
struct ProbeReply {
    int status = 0;
    QByteArray data;
    QByteArray signature;
    bool candidate = false;
};

bool hasRequestValidation(const ProbeReply &reply) {
    if (reply.status != 400 && reply.status != 422)
        return false;
    static const QRegularExpression requiredField(QStringLiteral(
        R"rx(\b(?:model|messages|max_tokens|input)\b['"]?\s+(?:(?:is|are)\s+)?required\b|\bmissing\s+(?:a\s+)?required\s+(?:field|parameter)\s*[:=]?\s*['"]?(?:model|messages|max_tokens|input)\b)rx"));
    static const QRegularExpression bodyField(QStringLiteral(
        R"rx("loc":\["body","(?:model|messages|max_tokens|input)"\])rx"));
    const QString detail = QString::fromUtf8(reply.signature).toLower();
    return requiredField.match(detail).hasMatch() ||
        (detail.contains(QStringLiteral("\"type\":\"missing\"")) && bodyField.match(detail).hasMatch());
}

class ApiProbe final : public QObject {
  public:
    ApiProbe(const QUrl &server, const QString &key, QObject *parent,
             std::function<void(LocalApiFlavor)> completed)
        : QObject(parent), m_completed(std::move(completed)) {
        const auto origin = withPath(server, {});
        for (size_t i = 0; i < candidates.size(); ++i) {
            const auto flavor = candidates[i];
            const bool ollama = flavor == LocalApiFlavor::Ollama;
            const auto url = ollama ? localModelEndpoint(origin, flavor)
                                    : localInferenceEndpoint(origin, flavor);
            auto request = localApiRequest(url, flavor, key);
            auto *reply = ollama ? m_network.get(request) : m_network.post(request, QByteArray("{}"));
            auto &state = m_replies[i];
            constexpr qsizetype limit = 64 * 1024;
            reply->setReadBufferSize(limit + 1);
            const auto read = [reply, &state] {
                state.data += reply->readAll();
                return state.data.size() <= limit;
            };
            connect(reply, &QNetworkReply::readyRead, this, [reply, read] {
                if (!read())
                    reply->abort();
            });
            connect(reply, &QNetworkReply::finished, this, [this, reply, read, &state, ollama] {
                const bool bounded = read();
                const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                state.status = code;
                if (bounded) {
                    const auto doc = QJsonDocument::fromJson(state.data);
                    state.signature = doc.toJson(QJsonDocument::Compact);
                    // Ignore the requested path when a catch-all echoes it.
                    state.signature.replace(reply->url().path(QUrl::FullyEncoded).toUtf8(), "[route]");
                    state.candidate = ollama
                        ? code >= 200 && code < 300 && doc.object().value("models").isArray()
                        : code == 401 || code == 403 || ((code == 400 || code == 422) && !doc.isNull());
                }
                reply->deleteLater();
                if (++m_finished == candidates.size())
                    finish();
            });
        }
        QTimer::singleShot(2500, this, [this] { finish(); });
    }

  private:
    void finish() {
        auto completed = std::exchange(m_completed, {});
        if (!completed)
            return;
        auto found = LocalApiFlavor::Auto;
        for (size_t i = 0; i < candidates.size(); ++i) {
            const auto &reply = m_replies[i];
            if (!reply.candidate)
                continue;
            if (candidates[i] != LocalApiFlavor::Ollama) {
                // Shared auth and catch-all routers can answer all POSTs alike.
                // A duplicate undifferentiated error provides no route evidence.
                const bool ambiguous = std::any_of(m_replies.cbegin(), m_replies.cend(),
                    [&](const ProbeReply &other) {
                        return &other != &reply && other.candidate && other.status == reply.status &&
                               other.signature == reply.signature;
                    });
                if (ambiguous && !hasRequestValidation(reply))
                    continue;
            }
            found = candidates[i];
            break;
        }
        deleteLater();
        completed(found);
    }

    QNetworkAccessManager m_network;
    std::function<void(LocalApiFlavor)> m_completed;
    std::array<ProbeReply, candidates.size()> m_replies;
    size_t m_finished = 0;
};
} // namespace

QObject *probeLocalApi(const QUrl &server, const QString &key, QObject *parent,
                       std::function<void(LocalApiFlavor)> completed) {
    return new ApiProbe(server, key, parent, std::move(completed));
}

} // namespace agent
