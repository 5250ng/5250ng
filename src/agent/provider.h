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

#include "tool_call.h"
#include "chat_sse.h"
#include "local_api.h"
#include <QJsonArray>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <functional>

class QNetworkReply;

namespace agent {

inline constexpr int kInferenceTransferTimeoutMs = 120000;
inline constexpr int kDefaultAnthropicResponseTokens = 4096;

class AuthMethod;
class AgentConfig;
struct LocalProviderConfig;

inline const QString kLocalProviderId = QStringLiteral("local");

class Provider : public QObject {
    Q_OBJECT

  public:
    explicit Provider(QObject *parent = nullptr) : QObject(parent) {}
    virtual ~Provider() = default;

    virtual QString id() const = 0;
    virtual QString displayName() const = 0;
    virtual QStringList availableModels() const = 0;
    virtual QUrl inferenceEndpoint() const { return {}; }
    virtual LocalApiFlavor localApiFlavor() const { return LocalApiFlavor::Auto; }
    virtual void testLocalConnection() { sendMessage("Say OK.", "Reply with only the word OK."); }
    virtual void sendMessage(const QString &userMessage, const QString &systemContext) = 0;
    virtual void sendToolResult(const ToolResult &result) = 0;
    virtual void clearHistory() = 0;
    virtual void cancel() = 0;
    virtual bool isConfigured() const = 0;

    virtual void setApiKey(const QString &key) = 0;
    virtual void setModel(const QString &model) = 0;
    virtual QString apiKey() const = 0;
    virtual QString model() const = 0;

    /// Set an authentication method. Takes ownership.
    /// When set, providers should delegate auth header logic to this object.
    void setAuthMethod(AuthMethod *auth);
    AuthMethod *authMethod() const { return m_authMethod; }

    /// Adopt new credentials and model without clearing the conversation.
    void applySettingsFrom(Provider &configured);

  signals:
    void responseReceived(const QString &text);
    void responseError(const QString &error);
    void authenticationFailed(const QString &error);
    void tokenRefreshed();
    void streamingChunk(const QString &chunk);
    void toolCallReceived(const agent::ToolCall &call);

  protected:
    void limitReplyBuffer(QNetworkReply *reply, bool allowEventStream);
    bool reportOversizedReply(QNetworkReply *reply, const ChatSse *stream);
    void watchChatReply(QNetworkReply *reply, ChatSse::Format format,
                        const std::function<void(QNetworkReply *, const ChatSse *, bool)> &done,
                        std::function<QString(const QString &)> preview = {});
    bool completeChatStream(QNetworkReply *reply, const ChatSse *stream, bool closedAtTerminalEvent,
                            const std::function<void(const QByteArray &)> &process);
    AuthMethod *m_authMethod = nullptr;
    QJsonArray m_conversationHistory;
};

Provider *createConfiguredLocalProvider(const LocalProviderConfig &config, QObject *parent);
Provider *createConfiguredProvider(const AgentConfig &config, QObject *parent);

} // namespace agent
