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

#include "auth/auth_method.h"
#include "auth/oauth_config.h"
#include "local_api.h"
#include <QMap>
#include <QString>
#include <QStringList>

namespace agent {

struct ToolConfig {
    bool enabled = true;
    QString customDescription; // empty = use default from tool_definitions.h
};

struct LocalProviderConfig {
    QString serverUrl;
    QString model;
    QString apiKey;
    LocalApiFlavor flavor = LocalApiFlavor::Auto;
    LocalApiFlavor detectedFlavor = LocalApiFlavor::ChatCompletions;
};

class AgentConfig {
  public:
    static AgentConfig &instance();

    void load();
    void save();

    QString activeProviderId() const { return m_activeProviderId; }
    void setActiveProviderId(const QString &id) { m_activeProviderId = id; }

    QString openaiApiKey() const { return m_openaiApiKey; }
    void setOpenaiApiKey(const QString &key) { m_openaiApiKey = key; }

    QString openaiModel() const { return m_openaiModel; }
    void setOpenaiModel(const QString &model) { m_openaiModel = model; }

    QString anthropicApiKey() const { return m_anthropicApiKey; }
    void setAnthropicApiKey(const QString &key) { m_anthropicApiKey = key; }

    QString anthropicModel() const { return m_anthropicModel; }
    void setAnthropicModel(const QString &model) { m_anthropicModel = model; }

    LocalProviderConfig localProvider() const { return m_localProvider; }
    void setLocalProvider(const LocalProviderConfig &provider) { m_localProvider = provider; }

    int responseTokenLimit() const { return m_responseTokenLimit; }
    void setResponseTokenLimit(int limit) { m_responseTokenLimit = qMax(0, limit); }

    bool streamResponses() const { return m_streamResponses; }
    void setStreamResponses(bool stream) { m_streamResponses = stream; }

    bool showPanelForNewSessions() const { return m_showPanelForNewSessions; }
    void setShowPanelForNewSessions(bool show) { m_showPanelForNewSessions = show; }

    QString systemPrompt() const { return m_systemPrompt; }
    void setSystemPrompt(const QString &prompt) { m_systemPrompt = prompt; }

    // Auth type per provider (defaults to ApiKey)
    AuthType anthropicAuthType() const { return m_anthropicAuthType; }
    void setAnthropicAuthType(AuthType type) { m_anthropicAuthType = type; }

    AuthType openaiAuthType() const { return m_openaiAuthType; }
    void setOpenaiAuthType(AuthType type) { m_openaiAuthType = type; }

    // OAuth configuration per provider
    OAuthConfig anthropicOAuthConfig() const { return m_anthropicOAuth; }
    void setAnthropicOAuthConfig(const OAuthConfig &cfg) { m_anthropicOAuth = cfg; }

    OAuthConfig openaiOAuthConfig() const { return m_openaiOAuth; }
    void setOpenaiOAuthConfig(const OAuthConfig &cfg) { m_openaiOAuth = cfg; }

    bool autoAcceptToolCalls() const { return m_autoAcceptToolCalls; }
    void setAutoAcceptToolCalls(bool enabled) { m_autoAcceptToolCalls = enabled; }

    const QStringList &allowedFileFolders() const { return m_allowedFileFolders; }
    void setAllowedFileFolders(const QStringList &folders) { m_allowedFileFolders = folders; }
    bool allowsFilePath(const QString &canonicalPath) const;

    // Per-tool configuration
    ToolConfig toolConfig(const QString &toolName) const;
    void setToolConfig(const QString &toolName, const ToolConfig &cfg);

    // MCP server (runtime-only state — not persisted)
    bool mcpServerEnabled() const { return m_mcpServerEnabled; }
    void setMcpServerEnabled(bool enabled) { m_mcpServerEnabled = enabled; }
    quint16 mcpServerPort() const { return m_mcpServerPort; }
    // Explicit user-driven change (e.g. the settings dialog): releases any CLI
    // pin so the value tracks the persisted setting again.
    void setMcpServerPort(quint16 port) {
        m_mcpServerPort = port;
        m_mcpServerPortPinned = false;
    }
    // CLI override: pinned so a later load() cannot discard it.
    void pinMcpServerPort(quint16 port) {
        m_mcpServerPort = port;
        m_mcpServerPortPinned = true;
    }

    // MCP auto-start on launch (persisted)
    bool mcpAutoStart() const { return m_mcpAutoStart; }
    void setMcpAutoStart(bool enabled) { m_mcpAutoStart = enabled; }

  private:
    AgentConfig();

    QString m_activeProviderId;
    QString m_openaiApiKey;
    QString m_openaiModel;
    QString m_anthropicApiKey;
    QString m_anthropicModel;
    LocalProviderConfig m_localProvider;
    int m_responseTokenLimit = 0;
    bool m_streamResponses = false;
    QString m_systemPrompt;
    bool m_showPanelForNewSessions = false;

    AuthType m_anthropicAuthType = AuthType::ApiKey;
    AuthType m_openaiAuthType = AuthType::ApiKey;
    OAuthConfig m_anthropicOAuth;
    OAuthConfig m_openaiOAuth;
    bool m_autoAcceptToolCalls = false;
    QStringList m_allowedFileFolders;

    QMap<QString, ToolConfig> m_toolConfigs;

    bool m_mcpServerEnabled = false;
    bool m_mcpAutoStart = false;
    quint16 m_mcpServerPort = 9250;
    bool m_mcpServerPortPinned = false;
};

} // namespace agent
