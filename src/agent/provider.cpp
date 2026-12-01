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
#include <utility>

namespace agent {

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

Provider *createConfiguredProvider(const AgentConfig &config, QObject *parent) {
    if (config.activeProviderId() == kLocalProviderId) {
        const auto local = config.localProvider();
        auto *provider = new OpenAiProvider(local.serverUrl, parent);
        provider->setModel(local.model);
        provider->setApiKey(local.apiKey);
        return provider;
    }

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
