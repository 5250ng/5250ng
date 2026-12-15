// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../local_api.h"
#include "../provider.h"
#include <QNetworkAccessManager>
#include <optional>

namespace agent {

struct LocalApiReply {
    QString text;
    QString error;
    std::optional<ToolCall> call;
    QJsonArray history;
};

LocalApiReply parseLocalApiReply(LocalApiFlavor flavor, const QByteArray &body);

class LocalApiProvider final : public Provider {
  public:
    LocalApiProvider(LocalApiFlavor flavor, const QUrl &endpoint, QObject *parent);

    QString id() const override { return kLocalProviderId; }
    QString displayName() const override;
    QStringList availableModels() const override { return {}; }
    QUrl inferenceEndpoint() const override { return m_endpoint; }
    LocalApiFlavor localApiFlavor() const override { return m_flavor; }
    bool isConfigured() const override;
    QString apiKey() const override { return m_key; }
    QString model() const override { return m_model; }
    void setApiKey(const QString &key) override { m_key = key; }
    void setModel(const QString &model) override { m_model = model; }
    void sendMessage(const QString &message, const QString &system) override;
    void sendToolResult(const ToolResult &result) override;
    void testLocalConnection() override;
    void clearHistory() override;
    void cancel() override;

  private:
    void sendRequest(bool includeTools);
    void processResponse(const QByteArray &body);

    const LocalApiFlavor m_flavor;
    const QUrl m_endpoint;
    QString m_model;
    QString m_key;
    QString m_system;
    QNetworkAccessManager m_network;
    QNetworkReply *m_reply = nullptr;
    std::optional<ToolCall> m_pendingCall;
    QJsonArray m_pendingHistory;
};

} // namespace agent
