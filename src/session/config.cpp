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

#include "session/config.h"
#include "ui/themes/theme_ids.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace session {

void SessionConfig::setAssociatedPrinter(const QString &name) {
    static const QRegularExpression deviceName(QStringLiteral("^[A-Z$#@][A-Z0-9_$#@]{0,9}$"));
    const auto candidate = name.trimmed().toUpper();
    m_associatedPrinter = deviceName.match(candidate).hasMatch() ? candidate : QString();
}

SessionConfig::SessionConfig(QObject *parent) : QObject(parent), m_name("New Session"), m_hostname(""), m_port(23), m_useTLS(false), m_deviceType("IBM-3179-2"), m_deviceName(""), m_screenRows(24), m_screenCols(80), m_codePage(core::CodePage::ID::CP037), m_terminalThemeId(ui::themes::defaultTerminalThemeId()) {}

SessionConfig::SessionConfig(const SessionConfig &other) : QObject(other.parent()), m_name(other.m_name), m_hostname(other.m_hostname), m_port(other.m_port), m_useTLS(other.m_useTLS), m_allowInvalidCertificates(other.m_allowInvalidCertificates), m_deviceType(other.m_deviceType), m_deviceName(other.m_deviceName), m_associatedPrinter(other.m_associatedPrinter), m_screenRows(other.m_screenRows), m_screenCols(other.m_screenCols), m_codePage(other.m_codePage), m_terminalThemeId(other.m_terminalThemeId), m_viewOptions(other.m_viewOptions), m_terminalZoomPercent(other.m_terminalZoomPercent), m_startupScriptSource(other.m_startupScriptSource), m_startupScriptName(other.m_startupScriptName), m_startupScriptPath(other.m_startupScriptPath), m_startupScriptLinked(other.m_startupScriptLinked), m_startupScriptTrigger(other.m_startupScriptTrigger), m_startupScriptOnReconnect(other.m_startupScriptOnReconnect), m_sessionVariables(other.m_sessionVariables), m_username(other.m_username), m_password(other.m_password), m_signOnOptions(other.m_signOnOptions), m_mcpAllowed(other.m_mcpAllowed), m_pcCommandPolicy(other.m_pcCommandPolicy), m_linkOpenConfirm(other.m_linkOpenConfirm), m_connectTimeoutSeconds(other.m_connectTimeoutSeconds), m_keepaliveIntervalSeconds(other.m_keepaliveIntervalSeconds), m_autoReconnect(other.m_autoReconnect), m_autoReconnectDelaySeconds(other.m_autoReconnectDelaySeconds), m_autoReconnectMaxAttempts(other.m_autoReconnectMaxAttempts), m_tlsCaCertificateFile(other.m_tlsCaCertificateFile), m_tlsClientCertificateFile(other.m_tlsClientCertificateFile), m_tlsClientKeyFile(other.m_tlsClientKeyFile), m_replayPcapFile(other.m_replayPcapFile), m_selectedReplay(other.m_selectedReplay), m_replayGeometryOverride(other.m_replayGeometryOverride), m_matchReplaceEnabled(other.m_matchReplaceEnabled), m_matchReplaceRules(other.m_matchReplaceRules) {}

SessionConfig &SessionConfig::operator=(const SessionConfig &other) {
    if (this != &other) {
        m_name = other.m_name;
        m_hostname = other.m_hostname;
        m_port = other.m_port;
        m_useTLS = other.m_useTLS;
        m_allowInvalidCertificates = other.m_allowInvalidCertificates;
        m_deviceType = other.m_deviceType;
        m_deviceName = other.m_deviceName;
        m_associatedPrinter = other.m_associatedPrinter;
        m_screenRows = other.m_screenRows;
        m_screenCols = other.m_screenCols;
        m_codePage = other.m_codePage;
        m_terminalThemeId = other.m_terminalThemeId;
        m_viewOptions = other.m_viewOptions;
        m_terminalZoomPercent = other.m_terminalZoomPercent;
        m_startupScriptSource = other.m_startupScriptSource;
        m_startupScriptName = other.m_startupScriptName;
        m_startupScriptPath = other.m_startupScriptPath;
        m_startupScriptLinked = other.m_startupScriptLinked;
        m_startupScriptTrigger = other.m_startupScriptTrigger;
        m_startupScriptOnReconnect = other.m_startupScriptOnReconnect;
        m_sessionVariables = other.m_sessionVariables;
        m_username = other.m_username;
        m_password = other.m_password;
        m_signOnOptions = other.m_signOnOptions;
        m_mcpAllowed = other.m_mcpAllowed;
        m_pcCommandPolicy = other.m_pcCommandPolicy;
        m_linkOpenConfirm = other.m_linkOpenConfirm;
        m_connectTimeoutSeconds = other.m_connectTimeoutSeconds;
        m_keepaliveIntervalSeconds = other.m_keepaliveIntervalSeconds;
        m_autoReconnect = other.m_autoReconnect;
        m_autoReconnectDelaySeconds = other.m_autoReconnectDelaySeconds;
        m_autoReconnectMaxAttempts = other.m_autoReconnectMaxAttempts;
        m_tlsCaCertificateFile = other.m_tlsCaCertificateFile;
        m_tlsClientCertificateFile = other.m_tlsClientCertificateFile;
        m_tlsClientKeyFile = other.m_tlsClientKeyFile;
        m_replayPcapFile = other.m_replayPcapFile;
        m_selectedReplay = other.m_selectedReplay;
        m_replayGeometryOverride = other.m_replayGeometryOverride;
        m_matchReplaceEnabled = other.m_matchReplaceEnabled;
        m_matchReplaceRules = other.m_matchReplaceRules;
        emit changed();
    }
    return *this;
}

namespace {

// String tags persisted in JSON for each PcCommandPolicy. Strings are stable
// over time and self-documenting in saved config files; an int would be
// shorter but harder to grep and easy to misread when comparing files.
QString pcCommandPolicyToString(PcCommandPolicy policy) {
    switch (policy) {
    case PcCommandPolicy::Deny:            return QStringLiteral("deny");
    case PcCommandPolicy::DenyAndAlert:    return QStringLiteral("denyAlert");
    case PcCommandPolicy::AllowWithPrompt: return QStringLiteral("allowPrompt");
    case PcCommandPolicy::AllowAlways:     return QStringLiteral("allowAlways");
    }
    return QStringLiteral("deny");
}

// Returns the default DenyAndAlert on any unrecognised string. This keeps the
// fall-through path safe (never run) while also surfacing the typo/unknown
// value to the user via the alert, instead of silently swallowing it.
PcCommandPolicy pcCommandPolicyFromString(const QString &s) {
    if (s == QStringLiteral("deny"))         return PcCommandPolicy::Deny;
    if (s == QStringLiteral("allowPrompt"))  return PcCommandPolicy::AllowWithPrompt;
    if (s == QStringLiteral("allowAlways"))  return PcCommandPolicy::AllowAlways;
    return PcCommandPolicy::DenyAndAlert;
}

constexpr struct {
    const char *key;
    SessionViewOption member;
} kViewOptions[] = {
    {"hotspots", &SessionViewOptions::hotspots},
    {"cursorRules", &SessionViewOptions::cursorRules},
    {"links", &SessionViewOptions::links},
    {"fieldProtection", &SessionViewOptions::fieldProtection},
    {"inputFields", &SessionViewOptions::inputFields},
    {"cellGrid", &SessionViewOptions::cellGrid},
    {"agentPanelVisible", &SessionViewOptions::agentPanelVisible},
    {"readOnly", &SessionViewOptions::readOnly},
};

} // namespace

void SessionConfig::setDeviceType(const QString &type) {
    // Older profiles could select models whose double-byte presentation
    // space is unsupported. Keep their 24x80 color/mono terminal choice.
    const QString model = type.trimmed();
    if (model.compare(QStringLiteral("IBM-5555-C01"), Qt::CaseInsensitive) == 0) {
        m_deviceType = QStringLiteral("IBM-3179-2");
    } else if (model.compare(QStringLiteral("IBM-5555-B01"), Qt::CaseInsensitive) == 0) {
        m_deviceType = QStringLiteral("IBM-5291-1");
    } else {
        m_deviceType = type;
    }
}

void SessionConfig::setTerminalZoomPercent(int percent) {
    m_terminalZoomPercent = qBound(kMinimumTerminalZoom, percent, kMaximumTerminalZoom);
}

QJsonObject SessionConfig::toJson() const {
    QJsonObject json;
    json["name"] = m_name;
    json["hostname"] = m_hostname;
    json["port"] = m_port;
    json["useTLS"] = m_useTLS;
    if (m_allowInvalidCertificates)
        json["allowInvalidCertificates"] = m_allowInvalidCertificates;
    json["deviceType"] = m_deviceType;
    if (!m_deviceName.isEmpty())
        json["deviceName"] = m_deviceName;
    if (!m_associatedPrinter.isEmpty())
        json["associatedPrinter"] = m_associatedPrinter;
    json["screenRows"] = m_screenRows;
    json["screenCols"] = m_screenCols;
    json["codePage"] = static_cast<int>(m_codePage);
    json["terminalTheme"] = m_terminalThemeId;
    QJsonObject viewOptions;
    for (const auto &option : kViewOptions) {
        const auto value = m_viewOptions.*option.member;
        if (value.has_value())
            viewOptions[QLatin1String(option.key)] = *value;
    }
    if (!viewOptions.isEmpty())
        json["viewOptions"] = viewOptions;
    if (m_terminalZoomPercent != kDefaultTerminalZoom)
        json["terminalZoomPercent"] = m_terminalZoomPercent;
    if (!m_startupScriptSource.isEmpty()) {
        json["startupScriptSource"] = m_startupScriptSource;
        json["startupScriptName"] = m_startupScriptName;
        if (!m_startupScriptPath.isEmpty())
            json["startupScriptPath"] = m_startupScriptPath;
        if (m_startupScriptLinked)
            json["startupScriptLinked"] = true;
        if (m_startupScriptTrigger == StartupScriptTrigger::FirstScreen)
            json["startupScriptTrigger"] = QStringLiteral("firstScreen");
        if (!m_startupScriptOnReconnect)
            json["startupScriptOnReconnect"] = false;
    }
    if (!m_sessionVariables.isEmpty()) {
        QJsonObject vars;
        for (auto it = m_sessionVariables.constBegin(); it != m_sessionVariables.constEnd(); ++it)
            vars[it.key()] = it.value();
        json["sessionVariables"] = vars;
    }
    if (!m_signOnOptions.kerberos && !m_username.isEmpty())
        json["username"] = m_username;
    if (!m_signOnOptions.kerberos && !m_password.isEmpty())
        json["password"] = m_password;
    using tn5250::client::PasswordSubstitute;
    if (m_signOnOptions.passwordSubstitute != PasswordSubstitute::Des)
        json["passwordSubstitute"] = static_cast<int>(m_signOnOptions.passwordSubstitute);
    if (m_signOnOptions.kerberos)
        json["kerberosSignOn"] = true;
    if (!m_signOnOptions.currentLibrary.isEmpty())
        json["currentLibrary"] = m_signOnOptions.currentLibrary;
    if (!m_signOnOptions.initialMenu.isEmpty())
        json["initialMenu"] = m_signOnOptions.initialMenu;
    if (!m_signOnOptions.initialProgram.isEmpty())
        json["initialProgram"] = m_signOnOptions.initialProgram;
    if (!m_signOnOptions.keyboardType.isEmpty())
        json["keyboardType"] = m_signOnOptions.keyboardType;
    if (m_mcpAllowed)
        json["mcpAllowed"] = true;
    // Only persist the policy when it diverges from the default (DenyAndAlert),
    // so existing config files do not gain a surprising new key on first save.
    if (m_pcCommandPolicy != PcCommandPolicy::DenyAndAlert)
        json["pcCommandPolicy"] = pcCommandPolicyToString(m_pcCommandPolicy);
    if (!m_linkOpenConfirm)
        json["linkOpenConfirm"] = false;
    if (m_connectTimeoutSeconds != kDefaultConnectTimeoutSeconds)
        json["connectTimeout"] = m_connectTimeoutSeconds;
    if (m_keepaliveIntervalSeconds != kDefaultKeepaliveIntervalSeconds)
        json["keepaliveInterval"] = m_keepaliveIntervalSeconds;
    if (m_autoReconnect)
        json["autoReconnect"] = true;
    if (m_autoReconnectDelaySeconds != kDefaultAutoReconnectDelaySeconds)
        json["autoReconnectDelay"] = m_autoReconnectDelaySeconds;
    if (m_autoReconnectMaxAttempts != kDefaultAutoReconnectMaxAttempts)
        json["autoReconnectMaxAttempts"] = m_autoReconnectMaxAttempts;
    if (!m_tlsCaCertificateFile.isEmpty())
        json["tlsCaCertificateFile"] = m_tlsCaCertificateFile;
    if (!m_tlsClientCertificateFile.isEmpty())
        json["tlsClientCertificateFile"] = m_tlsClientCertificateFile;
    if (!m_tlsClientKeyFile.isEmpty())
        json["tlsClientKeyFile"] = m_tlsClientKeyFile;
    if (m_matchReplaceEnabled || !m_matchReplaceRules.isEmpty()) {
        QJsonArray rules;
        for (const auto &rule : m_matchReplaceRules) {
            QJsonObject r;
            r["pattern"] = rule.pattern;
            r["replacement"] = rule.replacement;
            if (rule.isRegex) r["regex"] = true;
            if (rule.caseSensitive) r["caseSensitive"] = true;
            if (!rule.enabled) r["enabled"] = false;
            rules.append(r);
        }
        QJsonObject matchReplace;
        matchReplace["enabled"] = m_matchReplaceEnabled;
        matchReplace["rules"] = rules;
        json["matchReplace"] = matchReplace;
    }
    return json;
}

bool SessionConfig::fromJson(const QJsonObject &json) {
    // Validate numeric fields up front so the object is not mutated into a
    // half-populated state when JSON carries out-of-range values.
    const bool hasPort = json.contains("port") && json["port"].isDouble();
    const bool hasRows = json.contains("screenRows") && json["screenRows"].isDouble();
    const bool hasCols = json.contains("screenCols") && json["screenCols"].isDouble();
    const bool hasCp = json.contains("codePage") && json["codePage"].isDouble();
    int port = m_port;
    int rows = m_screenRows;
    int cols = m_screenCols;
    int cp = static_cast<int>(m_codePage);
    if (hasPort) {
        port = json["port"].toInt();
        if (port < 1 || port > 65535) return false;
    }
    if (hasRows) {
        rows = json["screenRows"].toInt();
        if (rows < 1 || rows > 132) return false;
    }
    if (hasCols) {
        cols = json["screenCols"].toInt();
        if (cols < 1 || cols > 200) return false;
    }
    if (hasCp) {
        cp = json["codePage"].toInt();
        if (!core::CodePage::isKnownId(cp)) return false;
    }

    if (json.contains("name") && json["name"].isString()) {
        m_name = json["name"].toString();
    }
    if (json.contains("hostname") && json["hostname"].isString()) {
        m_hostname = json["hostname"].toString();
    }
    if (hasPort) {
        m_port = static_cast<quint16>(port);
    }
    if (json.contains("useTLS") && json["useTLS"].isBool()) {
        m_useTLS = json["useTLS"].toBool();
    }
    if (json.contains("allowInvalidCertificates") && json["allowInvalidCertificates"].isBool()) {
        m_allowInvalidCertificates = json["allowInvalidCertificates"].toBool();
    } else {
        m_allowInvalidCertificates = false;
    }
    if (json.contains("deviceType") && json["deviceType"].isString()) {
        setDeviceType(json["deviceType"].toString());
    } else if (json.contains("deviceName") && json["deviceName"].isString()) {
        // Backward compat: old configs stored the device type in "deviceName"
        setDeviceType(json["deviceName"].toString());
    }
    if (json.contains("deviceName") && json["deviceName"].isString()
        && json.contains("deviceType")) {
        // New format: deviceName is the workstation identifier
        m_deviceName = json["deviceName"].toString();
    }
    setAssociatedPrinter(json["associatedPrinter"].toString());
    if (hasRows) {
        m_screenRows = rows;
    }
    if (hasCols) {
        m_screenCols = cols;
    }
    if (hasCp) {
        m_codePage = static_cast<core::CodePage::ID>(cp);
    }
    if (json.contains("terminalTheme") && json["terminalTheme"].isString()) {
        m_terminalThemeId = ui::themes::canonicalTerminalThemeId(json["terminalTheme"].toString());
    }
    const auto viewOptions = json["viewOptions"].toObject();
    m_viewOptions = {};
    for (const auto &option : kViewOptions) {
        const auto value = viewOptions.value(QLatin1String(option.key));
        if (value.isBool())
            m_viewOptions.*option.member = value.toBool();
    }
    const int zoom = json["terminalZoomPercent"].toInt(kDefaultTerminalZoom);
    m_terminalZoomPercent = zoom >= kMinimumTerminalZoom && zoom <= kMaximumTerminalZoom
        ? zoom : kDefaultTerminalZoom;
    if (json.contains("startupScriptSource") && json["startupScriptSource"].isString()) {
        m_startupScriptSource = json["startupScriptSource"].toString();
    }
    if (json.contains("startupScriptName") && json["startupScriptName"].isString()) {
        m_startupScriptName = json["startupScriptName"].toString();
    }
    if (json.contains("startupScriptPath") && json["startupScriptPath"].isString()) {
        m_startupScriptPath = json["startupScriptPath"].toString();
    }
    if (json.contains("startupScriptLinked") && json["startupScriptLinked"].isBool()) {
        m_startupScriptLinked = json["startupScriptLinked"].toBool();
    }
    // Unknown trigger strings fall back to the default AfterConnect.
    if (json.contains("startupScriptTrigger") && json["startupScriptTrigger"].isString()) {
        m_startupScriptTrigger = json["startupScriptTrigger"].toString() == QStringLiteral("firstScreen")
            ? StartupScriptTrigger::FirstScreen
            : StartupScriptTrigger::AfterConnect;
    }
    if (json.contains("startupScriptOnReconnect") && json["startupScriptOnReconnect"].isBool()) {
        m_startupScriptOnReconnect = json["startupScriptOnReconnect"].toBool();
    }
    if (json.contains("sessionVariables") && json["sessionVariables"].isObject()) {
        m_sessionVariables.clear();
        QJsonObject vars = json["sessionVariables"].toObject();
        for (auto it = vars.constBegin(); it != vars.constEnd(); ++it)
            m_sessionVariables[it.key()] = it.value().toString();
    }
    if (json.contains("username") && json["username"].isString()) {
        m_username = json["username"].toString();
    }
    if (json.contains("password") && json["password"].isString()) {
        m_password = json["password"].toString();
    }
    using tn5250::client::PasswordSubstitute;
    m_signOnOptions.kerberos = json.value("kerberosSignOn").toBool();
    if (m_signOnOptions.kerberos) {
        m_username.clear();
        m_password.clear();
    }
    const int level = json.value("passwordSubstitute").toInt();
    m_signOnOptions.passwordSubstitute = level == 4 ? PasswordSubstitute::Sha512
        : level == 2 ? PasswordSubstitute::Sha1 : PasswordSubstitute::Des;
    m_signOnOptions.currentLibrary = json.value("currentLibrary").toString();
    m_signOnOptions.initialMenu = json.value("initialMenu").toString();
    m_signOnOptions.initialProgram = json.value("initialProgram").toString();
    m_signOnOptions.keyboardType = json.value("keyboardType").toString();
    m_mcpAllowed = json.value("mcpAllowed").toBool(false);
    m_linkOpenConfirm = json.value("linkOpenConfirm").toBool(true);

    // STRPCCMD policy. Prefer the new "pcCommandPolicy" string field; fall
    // back to the older boolean pair for configs written by an earlier build:
    //   pcCommandEnabled=false (or absent)                   -> DenyAndAlert (default)
    //   pcCommandEnabled=true,  confirmEachTime=true|absent  -> AllowWithPrompt
    //   pcCommandEnabled=true,  confirmEachTime=false        -> AllowAlways
    // Absence of every key also lands on DenyAndAlert — never run on
    // ambiguous configs, but always make refused attempts visible.
    if (json.contains("pcCommandPolicy") && json["pcCommandPolicy"].isString()) {
        m_pcCommandPolicy = pcCommandPolicyFromString(json["pcCommandPolicy"].toString());
    } else if (json.contains("pcCommandEnabled") && json["pcCommandEnabled"].isBool()
               && json["pcCommandEnabled"].toBool()) {
        const bool confirmEachTime =
            !json.contains("pcCommandConfirmEachTime")
            || !json["pcCommandConfirmEachTime"].isBool()
            || json["pcCommandConfirmEachTime"].toBool();
        m_pcCommandPolicy = confirmEachTime
            ? PcCommandPolicy::AllowWithPrompt
            : PcCommandPolicy::AllowAlways;
    } else {
        m_pcCommandPolicy = PcCommandPolicy::DenyAndAlert;
    }

    // Connection settings: values outside their range fall back to the
    // default instead of failing the load.
    auto readInt = [&json](const char *key, int min, int max, int fallback) {
        if (!json.contains(key) || !json[key].isDouble())
            return fallback;
        const double v = json[key].toDouble();
        return (v >= min && v <= max) ? static_cast<int>(v) : fallback;
    };
    m_connectTimeoutSeconds = readInt("connectTimeout", kMinConnectTimeoutSeconds,
                                      kMaxConnectTimeoutSeconds, kDefaultConnectTimeoutSeconds);
    m_keepaliveIntervalSeconds = readInt("keepaliveInterval", 0, kMaxKeepaliveIntervalSeconds,
                                         kDefaultKeepaliveIntervalSeconds);
    m_autoReconnect = json.contains("autoReconnect") && json["autoReconnect"].isBool()
                      && json["autoReconnect"].toBool();
    m_autoReconnectDelaySeconds = readInt("autoReconnectDelay", kMinAutoReconnectDelaySeconds,
                                          kMaxAutoReconnectDelaySeconds,
                                          kDefaultAutoReconnectDelaySeconds);
    m_autoReconnectMaxAttempts = readInt("autoReconnectMaxAttempts", 0,
                                         kMaxAutoReconnectMaxAttempts,
                                         kDefaultAutoReconnectMaxAttempts);
    m_tlsCaCertificateFile = json["tlsCaCertificateFile"].toString();
    m_tlsClientCertificateFile = json["tlsClientCertificateFile"].toString();
    m_tlsClientKeyFile = json["tlsClientKeyFile"].toString();
    // Assigned on every load, so a file without the key clears rules read
    // into this object before. Entries that are not objects are skipped
    const QJsonObject matchReplace = json["matchReplace"].toObject();
    m_matchReplaceEnabled = matchReplace["enabled"].toBool(false);
    m_matchReplaceRules.clear();
    for (const QJsonValue &value : matchReplace["rules"].toArray()) {
        if (!value.isObject()) continue;
        const QJsonObject r = value.toObject();
        core::MatchReplaceRule rule;
        rule.pattern = r["pattern"].toString();
        rule.replacement = r["replacement"].toString();
        rule.isRegex = r["regex"].toBool(false);
        rule.caseSensitive = r["caseSensitive"].toBool(false);
        rule.enabled = r["enabled"].toBool(true);
        m_matchReplaceRules.append(rule);
    }
    emit changed();
    return isValid();
}

bool SessionConfig::isValid() const {
    if (m_name.isEmpty() || m_hostname.isEmpty() || m_port == 0) {
        return false;
    }
    return m_screenRows > 0 && m_screenRows <= 132 &&
           m_screenCols > 0 && m_screenCols <= 200;
}

} // namespace session
