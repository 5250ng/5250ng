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

#include "config.h"
#include "tool_definitions.h"
#include "core/settings_permissions.h"
#include <QDir>
#include <QFileInfo>
#include <QSettings>

namespace agent {

static const QString kSystemPromptIntro = QStringLiteral(
    "You are an assistant integrated into a TN5250 terminal emulator (5250ng). "
    "You help users navigate IBM AS/400 (iSeries / IBM i) systems. "
    "When the user sends a message, you will also receive the current screen content "
    "so you can see what they are looking at. Provide concise, helpful answers about "
    "5250 commands, CL commands, RPG, COBOL, DDS, and general IBM i administration.\n\n");

// Match the original narrow literal conversion for prompts saved by older builds.
static const QString kLegacyBaseSystemPrompt = kSystemPromptIntro + QString::fromUtf8(
    "You have two tools for terminal automation:\n"
    "- generate_5250script: Generate a script from a task description using a specialized subagent. "
    "Always use this tool to create scripts — the subagent has the complete 5250script language reference.\n"
    "- run_5250script: Execute a 5250script on the terminal. Use this to run scripts returned by generate_5250script.\n\n"
    "Typical flow: call generate_5250script with the task description, then call run_5250script with the generated script. "
    "If a task requires many steps, break it into smaller scripts.");

static const QString kApprovalInstructions = QStringLiteral(
    "\n\nBefore running commands that create, change or delete objects on the host, "
    "use request_approval when available. Describe the planned action and include the "
    "exact commands or changes. Proceed only when the tool returns approved: true. "
    "Treat a rejection or cancellation as a decision to stop the proposed action. "
    "If the tool is unavailable, ask the user to confirm before proceeding.");

static const QString kLegacyDefaultSystemPrompt = kLegacyBaseSystemPrompt + kApprovalInstructions;

static const QString kDefaultSystemPrompt = kSystemPromptIntro + QStringLiteral(
    "For terminal automation that needs a script, prefer generate_5250script. The subagent "
    "has the complete 5250script language reference. Pass its script unchanged to run_5250script. "
    "Break tasks with many steps into smaller scripts.\n\n"
    "If you need to write or edit a script directly, follow 5250script syntax. ")
    + kRunScriptSyntax + QStringLiteral(" ") + kRunScriptUsage + kApprovalInstructions;

AgentConfig::AgentConfig()
    : m_activeProviderId("openai"),
      m_openaiModel("gpt-4o"),
      m_anthropicModel("claude-sonnet-4-20250514") {
    // Default Anthropic OAuth endpoints
    m_anthropicOAuth.authorizationEndpoint = "https://console.anthropic.com/oauth/authorize";
    m_anthropicOAuth.tokenEndpoint = "https://console.anthropic.com/v1/oauth/token";
    m_anthropicOAuth.scope = "user:inference";
    m_anthropicOAuth.providerName = "Claude (Anthropic)";
}

AgentConfig &AgentConfig::instance() {
    static AgentConfig s;
    return s;
}

QString AgentConfig::systemPrompt() const {
    return m_customSystemPrompt.isEmpty() ? kDefaultSystemPrompt : m_customSystemPrompt;
}

void AgentConfig::setSystemPrompt(const QString &prompt) {
    if (prompt == kDefaultSystemPrompt || prompt == kLegacyBaseSystemPrompt
        || prompt == kLegacyDefaultSystemPrompt || prompt.trimmed().isEmpty()) {
        m_customSystemPrompt.clear();
    } else {
        m_customSystemPrompt = prompt;
    }
}

static AuthType stringToAuthType(const QString &s) {
    if (s == "oauth") return AuthType::OAuth;
    return AuthType::ApiKey;
}

static QString authTypeToString(AuthType t) {
    switch (t) {
    case AuthType::OAuth: return "oauth";
    default: return "apikey";
    }
}

static void loadOAuthConfig(QSettings &settings, const QString &prefix, OAuthConfig &cfg) {
    cfg.authorizationEndpoint = settings.value(prefix + "AuthEndpoint", cfg.authorizationEndpoint).toString();
    cfg.tokenEndpoint = settings.value(prefix + "TokenEndpoint", cfg.tokenEndpoint).toString();
    cfg.clientId = settings.value(prefix + "ClientId", cfg.clientId).toString();
    cfg.scope = settings.value(prefix + "Scope", cfg.scope).toString();
    cfg.providerName = settings.value(prefix + "ProviderName", cfg.providerName).toString();
}

static void saveOAuthConfig(QSettings &settings, const QString &prefix, const OAuthConfig &cfg) {
    settings.setValue(prefix + "AuthEndpoint", cfg.authorizationEndpoint);
    settings.setValue(prefix + "TokenEndpoint", cfg.tokenEndpoint);
    settings.setValue(prefix + "ClientId", cfg.clientId);
    settings.setValue(prefix + "Scope", cfg.scope);
    settings.setValue(prefix + "ProviderName", cfg.providerName);
}

void AgentConfig::load() {
    QSettings settings;
    // Settings written before secrets were protected may still be readable
    // by other users
    core::restrictSettingsToOwner(settings);
    settings.beginGroup("AI");
    m_activeProviderId = settings.value("activeProvider", m_activeProviderId).toString();
    m_openaiApiKey = settings.value("openaiApiKey").toString();
    m_openaiModel = settings.value("openaiModel", m_openaiModel).toString();
    m_anthropicApiKey = settings.value("anthropicApiKey").toString();
    m_anthropicModel = settings.value("anthropicModel", m_anthropicModel).toString();
    m_localProvider.serverUrl = settings.value("localServerUrl").toString();
    m_localProvider.model = settings.value("localModel").toString();
    m_localProvider.apiKey = settings.value("localApiKey").toString();
    m_localProvider.flavor = localApiFlavorFromId(settings.value("localApiFlavor").toString());
    m_localProvider.detectedFlavor = settings.contains("localApiFlavor")
        ? localApiFlavorFromId(settings.value("localDetectedApiFlavor").toString())
        : LocalApiFlavor::ChatCompletions;
    setResponseTokenLimit(settings.value("responseTokenLimit", 0).toInt());
    m_streamResponses = settings.value("streamResponses", false).toBool();
    m_showPanelForNewSessions = settings.value("showPanelForNewSessions", false).toBool();
    setSystemPrompt(settings.value("systemPrompt").toString());
    if (m_customSystemPrompt.isEmpty() && settings.contains("systemPrompt"))
        settings.remove("systemPrompt");

    m_anthropicAuthType = stringToAuthType(settings.value("anthropicAuthType", "apikey").toString());
    m_openaiAuthType = stringToAuthType(settings.value("openaiAuthType", "apikey").toString());

    loadOAuthConfig(settings, "anthropicOAuth", m_anthropicOAuth);
    loadOAuthConfig(settings, "openaiOAuth", m_openaiOAuth);

    m_autoAcceptToolCalls = settings.value("autoAcceptToolCalls", false).toBool();
    m_allowedFileFolders = settings.value("allowedFileFolders").toStringList();
    // mcpServerEnabled is runtime-only — never persisted.
    settings.remove("mcpServerEnabled"); // clean up stale key from older versions
    m_mcpAutoStart = settings.value("mcpAutoStart", false).toBool();
    // A CLI-pinned port must survive this reload (MainWindow calls load() again
    // after main() has applied the --mcp-server-port override).
    if (!m_mcpServerPortPinned)
        m_mcpServerPort = static_cast<quint16>(settings.value("mcpServerPort", 9250).toUInt());

    // Per-tool config
    settings.beginGroup("tools");
    for (const auto &tool : providerToolDefinitions()) {
        settings.beginGroup(tool.name);
        ToolConfig tc;
        tc.enabled = settings.value("enabled", true).toBool();
        tc.customDescription = settings.value("customDescription").toString();
        m_toolConfigs[tool.name] = tc;
        settings.endGroup();
    }
    settings.endGroup();

    settings.endGroup();
}

void AgentConfig::save() {
    QSettings settings;
    settings.beginGroup("AI");
    settings.setValue("activeProvider", m_activeProviderId);
    settings.setValue("openaiApiKey", m_openaiApiKey);
    settings.setValue("openaiModel", m_openaiModel);
    settings.setValue("anthropicApiKey", m_anthropicApiKey);
    settings.setValue("anthropicModel", m_anthropicModel);
    settings.setValue("localServerUrl", m_localProvider.serverUrl);
    settings.setValue("localModel", m_localProvider.model);
    settings.setValue("localApiKey", m_localProvider.apiKey);
    settings.setValue("localApiFlavor", localApiId(m_localProvider.flavor));
    settings.setValue("localDetectedApiFlavor", localApiId(m_localProvider.detectedFlavor));
    settings.setValue("responseTokenLimit", m_responseTokenLimit);
    settings.setValue("streamResponses", m_streamResponses);
    if (m_customSystemPrompt.isEmpty())
        settings.remove("systemPrompt");
    else
        settings.setValue("systemPrompt", m_customSystemPrompt);
    settings.setValue("showPanelForNewSessions", m_showPanelForNewSessions);

    settings.setValue("anthropicAuthType", authTypeToString(m_anthropicAuthType));
    settings.setValue("openaiAuthType", authTypeToString(m_openaiAuthType));

    saveOAuthConfig(settings, "anthropicOAuth", m_anthropicOAuth);
    saveOAuthConfig(settings, "openaiOAuth", m_openaiOAuth);

    settings.setValue("autoAcceptToolCalls", m_autoAcceptToolCalls);
    settings.remove("autoAcceptFileEdits");
    settings.setValue("allowedFileFolders", m_allowedFileFolders);
    settings.setValue("mcpAutoStart", m_mcpAutoStart);
    settings.setValue("mcpServerPort", m_mcpServerPort);

    // Per-tool config
    settings.beginGroup("tools");
    for (auto it = m_toolConfigs.constBegin(); it != m_toolConfigs.constEnd(); ++it) {
        settings.beginGroup(it.key());
        settings.setValue("enabled", it.value().enabled);
        settings.setValue("customDescription", it.value().customDescription);
        settings.endGroup();
    }
    settings.endGroup();

    settings.endGroup();
    // The API keys above must not be readable by other users
    core::restrictSettingsToOwner(settings);
}

bool AgentConfig::allowsFilePath(const QString &canonicalPath) const {
    if (m_allowedFileFolders.isEmpty())
        return true;
    for (const QString &folder : m_allowedFileFolders) {
        const QFileInfo root(folder);
        if (!root.isAbsolute() || !root.isDir() || root.canonicalFilePath() != folder)
            continue;
        const QString relative = QDir(folder).relativeFilePath(canonicalPath);
        if (!QDir::isAbsolutePath(relative) && relative != ".." && !relative.startsWith("../"))
            return true;
    }
    return false;
}

ToolConfig AgentConfig::toolConfig(const QString &toolName) const {
    return m_toolConfigs.value(toolName);
}

void AgentConfig::setToolConfig(const QString &toolName, const ToolConfig &cfg) {
    m_toolConfigs[toolName] = cfg;
}

} // namespace agent
