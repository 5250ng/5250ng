// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkRequest>
#include <QString>
#include <QUrl>
#include <functional>

namespace agent {

enum class LocalApiFlavor { Auto, ChatCompletions, Responses, Messages, Ollama };

inline QString localApiId(LocalApiFlavor flavor) {
    switch (flavor) {
    case LocalApiFlavor::ChatCompletions: return QStringLiteral("chat-completions");
    case LocalApiFlavor::Responses: return QStringLiteral("responses");
    case LocalApiFlavor::Messages: return QStringLiteral("messages");
    case LocalApiFlavor::Ollama: return QStringLiteral("ollama");
    case LocalApiFlavor::Auto: return QStringLiteral("auto");
    }
    return {};
}

inline LocalApiFlavor localApiFlavorFromId(const QString &id) {
    for (auto flavor : {LocalApiFlavor::ChatCompletions, LocalApiFlavor::Responses,
                        LocalApiFlavor::Messages, LocalApiFlavor::Ollama}) {
        if (id == localApiId(flavor))
            return flavor;
    }
    return LocalApiFlavor::Auto;
}

QString localApiName(LocalApiFlavor flavor);
QUrl localServerUrl(const QString &server);
bool sameLocalOrigin(const QUrl &left, const QUrl &right);
bool isProbeableLocalUrl(const QUrl &server);
LocalApiFlavor localFlavorFromPath(const QUrl &server);
QUrl localInferenceEndpoint(const QUrl &server, LocalApiFlavor flavor);
QUrl localModelEndpoint(const QUrl &server, LocalApiFlavor flavor);
QNetworkRequest localApiRequest(const QUrl &url, LocalApiFlavor flavor, const QString &key);
QJsonObject localRequestBody(LocalApiFlavor flavor, const QString &model, const QString &system,
                             QJsonArray messages, int limit, bool tools = false);

// The returned object owns the requests. Destroy it to cancel a stale probe.
// Completion runs exactly once after all replies or the shared deadline.
QObject *probeLocalApi(const QUrl &server, const QString &key, QObject *parent,
                       std::function<void(LocalApiFlavor)> completed);

} // namespace agent
