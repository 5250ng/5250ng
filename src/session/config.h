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

#include "core/codepage.h"
#include "network/tn5250_qt/client/sign_on_options.h"
#include "core/match_replace_engine.h"
#include "core/pcap_replay.h"
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <cstdint>
#include <optional>
#include <utility>

namespace session {

// Policy controlling how the client reacts to a host-issued STRPCCMD
// (Start PC Command). The default is DenyAndAlert: STRPCCMD is the mechanism
// behind CVE-2005-0868 so we never run anything by default, but we surface
// the attempt to the user instead of staying silent — silent denial would
// hide the fact that a host is trying to run code on the user's machine.
enum class PcCommandPolicy {
    Deny,             // Refuse silently. Host still receives ENTER so its CL program continues.
    DenyAndAlert,     // Refuse, but show the user a notification with the attempted command.
    AllowWithPrompt,  // Show an Allow/Deny dialog with the command before running.
    AllowAlways,      // Run every command silently. Insecure; only for trusted hosts.
};

// When an attached startup script starts running after the connection is up.
enum class StartupScriptTrigger {
    AfterConnect,  // Shortly after the session reports Connected (default).
    FirstScreen,   // Once the host has sent an input screen and unlocked the keyboard.
};

// An unset preference uses the existing default for this kind of tab.
struct SessionViewOptions {
    std::optional<bool> hotspots;
    std::optional<bool> cursorRules;
    std::optional<bool> links;
    std::optional<bool> fieldProtection;
    std::optional<bool> inputFields;
    std::optional<bool> cellGrid;
    std::optional<bool> agentPanelVisible;
    std::optional<bool> readOnly;
};

using SessionViewOption = std::optional<bool> SessionViewOptions::*;

// Session configuration for TN5250 connections
class SessionConfig : public QObject {
    Q_OBJECT

  public:
    explicit SessionConfig(QObject *parent = nullptr);
    SessionConfig(const SessionConfig &other);
    SessionConfig &operator=(const SessionConfig &other);

    // Session identification
    QString name() const { return m_name; }
    void setName(const QString &name) { m_name = name; }

    // Connection settings
    QString hostname() const { return m_hostname; }
    void setHostname(const QString &hostname) { m_hostname = hostname; }

    quint16 port() const { return m_port; }
    void setPort(quint16 port) { m_port = port; }

    bool useTLS() const { return m_useTLS; }
    void setUseTLS(bool useTLS) { m_useTLS = useTLS; }

    // When true, SSL/TLS certificate validation errors (self-signed, expired,
    // hostname mismatch, untrusted chain) are ignored. Default is false.
    // Only set for hosts the user has knowingly accepted as insecure.
    bool allowInvalidCertificates() const { return m_allowInvalidCertificates; }
    void setAllowInvalidCertificates(bool allow) { m_allowInvalidCertificates = allow; }

    // Device type is the terminal model (e.g. IBM-3179-2) sent via TERMINAL_TYPE
    QString deviceType() const { return m_deviceType; }
    void setDeviceType(const QString &type);

    // Device name is the workstation identifier (e.g. MYTERM01) sent via DEVNAME.
    // Empty = server auto-assigns (recommended).
    QString deviceName() const { return m_deviceName; }
    void setDeviceName(const QString &name) { m_deviceName = name; }
    QString associatedPrinter() const { return m_associatedPrinter; }
    void setAssociatedPrinter(const QString &name);

    // Display settings
    int screenRows() const { return m_screenRows; }
    void setScreenRows(int rows) { m_screenRows = rows; }

    int screenCols() const { return m_screenCols; }
    void setScreenCols(int cols) { m_screenCols = cols; }

    const SessionViewOptions &viewOptions() const { return m_viewOptions; }
    void setViewOptions(const SessionViewOptions &options) { m_viewOptions = options; }
    void setViewOption(SessionViewOption option, bool enabled) { m_viewOptions.*option = enabled; }

    // Code page
    core::CodePage::ID codePage() const { return m_codePage; }
    void setCodePage(core::CodePage::ID cp) { m_codePage = cp; }

    // Terminal theme
    QString terminalThemeId() const { return m_terminalThemeId; }
    void setTerminalThemeId(const QString &id) { m_terminalThemeId = id; }
    static constexpr int kDefaultTerminalZoom = 100;
    static constexpr int kMinimumTerminalZoom = 50;
    static constexpr int kMaximumTerminalZoom = 200;
    int terminalZoomPercent() const { return m_terminalZoomPercent; }
    void setTerminalZoomPercent(int percent);

    // Startup script (embedded source)
    QString startupScriptSource() const { return m_startupScriptSource; }
    void setStartupScriptSource(const QString &source) { m_startupScriptSource = source; }

    QString startupScriptName() const { return m_startupScriptName; }
    void setStartupScriptName(const QString &name) { m_startupScriptName = name; }

    // File the startup script was attached from. When linked, the file is
    // re-read on every connect and the embedded source is only a fallback
    // for when the file is missing.
    QString startupScriptPath() const { return m_startupScriptPath; }
    void setStartupScriptPath(const QString &path) { m_startupScriptPath = path; }

    bool startupScriptLinked() const { return m_startupScriptLinked; }
    void setStartupScriptLinked(bool linked) { m_startupScriptLinked = linked; }

    StartupScriptTrigger startupScriptTrigger() const { return m_startupScriptTrigger; }
    void setStartupScriptTrigger(StartupScriptTrigger trigger) { m_startupScriptTrigger = trigger; }

    // Whether Session > Reconnect runs the startup script again.
    bool startupScriptOnReconnect() const { return m_startupScriptOnReconnect; }
    void setStartupScriptOnReconnect(bool run) { m_startupScriptOnReconnect = run; }

    // Session variables (for $SESSION_* script variables)
    QHash<QString, QString> sessionVariables() const { return m_sessionVariables; }
    void setSessionVariables(const QHash<QString, QString> &vars) { m_sessionVariables = vars; }

    // Credentials
    QString username() const { return m_username; }
    void setUsername(const QString &username) { m_username = username; }

    QString password() const { return m_password; }
    void setPassword(const QString &password) { m_password = password; }
    const tn5250::client::SignOnOptions &signOnOptions() const { return m_signOnOptions; }
    void setSignOnOptions(const tn5250::client::SignOnOptions &options) { m_signOnOptions = options; }

    // Whether MCP clients may list and open this saved session and sign on
    // with its saved credentials (never returned to the client). Off unless
    // the user opts in.
    bool mcpAllowed() const { return m_mcpAllowed; }
    void setMcpAllowed(bool allowed) { m_mcpAllowed = allowed; }

    // STRPCCMD policy. Default is Deny because this is the mechanism behind
    // CVE-2005-0868. See the PcCommandPolicy enum for the four states.
    PcCommandPolicy pcCommandPolicy() const { return m_pcCommandPolicy; }
    void setPcCommandPolicy(PcCommandPolicy policy) { m_pcCommandPolicy = policy; }
    bool linkOpenConfirm() const { return m_linkOpenConfirm; }
    void setLinkOpenConfirm(bool confirm) { m_linkOpenConfirm = confirm; }

    // Seconds to wait for the TCP connection (and TLS handshake) before
    // giving up. Default 30.
    // Used separately for TCP/TLS setup and Telnet negotiation.
    int connectTimeoutSeconds() const { return m_connectTimeoutSeconds; }
    void setConnectTimeoutSeconds(int seconds) { m_connectTimeoutSeconds = seconds; }

    // Seconds between telnet NOP keep-alives once connected; 0 disables
    // them. Default 30.
    int keepaliveIntervalSeconds() const { return m_keepaliveIntervalSeconds; }
    void setKeepaliveIntervalSeconds(int seconds) { m_keepaliveIntervalSeconds = seconds; }

    // Reconnect automatically when an established session drops. Attempts
    // are spaced by the delay; max attempts 0 means keep trying.
    bool autoReconnect() const { return m_autoReconnect; }
    void setAutoReconnect(bool enabled) { m_autoReconnect = enabled; }

    int autoReconnectDelaySeconds() const { return m_autoReconnectDelaySeconds; }
    void setAutoReconnectDelaySeconds(int seconds) { m_autoReconnectDelaySeconds = seconds; }

    int autoReconnectMaxAttempts() const { return m_autoReconnectMaxAttempts; }
    void setAutoReconnectMaxAttempts(int attempts) { m_autoReconnectMaxAttempts = attempts; }

    // Extra CA certificate(s) trusted for this session's TLS connection, on
    // top of the system store (PEM or DER file).
    QString tlsCaCertificateFile() const { return m_tlsCaCertificateFile; }
    void setTlsCaCertificateFile(const QString &path) { m_tlsCaCertificateFile = path; }

    // Client certificate presented during the TLS handshake. An empty key
    // file means the key is read from the certificate file.
    QString tlsClientCertificateFile() const { return m_tlsClientCertificateFile; }
    void setTlsClientCertificateFile(const QString &path) { m_tlsClientCertificateFile = path; }

    QString tlsClientKeyFile() const { return m_tlsClientKeyFile; }
    void setTlsClientKeyFile(const QString &path) { m_tlsClientKeyFile = path; }

    // Match & Replace rules and the Tools menu toggle, kept with the session
    bool matchReplaceEnabled() const { return m_matchReplaceEnabled; }
    void setMatchReplaceEnabled(bool enabled) { m_matchReplaceEnabled = enabled; }
    QVector<core::MatchReplaceRule> matchReplaceRules() const { return m_matchReplaceRules; }
    void setMatchReplaceRules(const QVector<core::MatchReplaceRule> &rules) { m_matchReplaceRules = rules; }

    // Allowed ranges for the numeric connection settings above
    static constexpr int kDefaultConnectTimeoutSeconds = 30;
    static constexpr int kMinConnectTimeoutSeconds = 5;
    static constexpr int kMaxConnectTimeoutSeconds = 300;
    static constexpr int kDefaultKeepaliveIntervalSeconds = 30;
    static constexpr int kMaxKeepaliveIntervalSeconds = 3600;
    static constexpr int kDefaultAutoReconnectDelaySeconds = 5;
    static constexpr int kMinAutoReconnectDelaySeconds = 1;
    static constexpr int kMaxAutoReconnectDelaySeconds = 300;
    static constexpr int kDefaultAutoReconnectMaxAttempts = 5;
    static constexpr int kMaxAutoReconnectMaxAttempts = 100;

    // Path to a pcap/pcapng capture to replay instead of opening a live
    // connection. Transient: never serialized to JSON — a replay session is
    // bound to a file picked at open time, not a saved profile.
    QString replayPcapFile() const { return m_replayPcapFile; }
    void setReplayPcapFile(const QString &path) {
        if (m_replayPcapFile == path) return;
        m_replayPcapFile = path;
        m_selectedReplay.reset();
        m_replayGeometryOverride = false;
    }
    bool isReplay() const { return !m_replayPcapFile.isEmpty(); }
    const std::optional<core::pcap::ReplaySession> &selectedReplay() const { return m_selectedReplay; }
    void setSelectedReplay(core::pcap::ReplaySession replay) { m_selectedReplay = std::move(replay); }
    bool replayGeometryOverride() const { return m_replayGeometryOverride; }
    void setReplayGeometryOverride(bool enabled) { m_replayGeometryOverride = enabled; }

    // Serialization
    QJsonObject toJson() const;
    bool fromJson(const QJsonObject &json);

    // Validation
    bool isValid() const;

  signals:
    void changed();

  private:
    QString m_name;
    QString m_hostname;
    quint16 m_port;
    bool m_useTLS;
    bool m_allowInvalidCertificates = false;
    QString m_deviceType;
    QString m_deviceName;
    QString m_associatedPrinter;
    int m_screenRows;
    int m_screenCols;
    core::CodePage::ID m_codePage;
    QString m_terminalThemeId;
    SessionViewOptions m_viewOptions;
    int m_terminalZoomPercent = kDefaultTerminalZoom;
    QString m_startupScriptSource;
    QString m_startupScriptName;
    QString m_startupScriptPath;
    bool m_startupScriptLinked = false;
    StartupScriptTrigger m_startupScriptTrigger = StartupScriptTrigger::AfterConnect;
    bool m_startupScriptOnReconnect = true;
    QHash<QString, QString> m_sessionVariables;
    QString m_username;
    QString m_password;
    tn5250::client::SignOnOptions m_signOnOptions;
    bool m_mcpAllowed = false;
    PcCommandPolicy m_pcCommandPolicy = PcCommandPolicy::DenyAndAlert;
    bool m_linkOpenConfirm = true;
    int m_connectTimeoutSeconds = kDefaultConnectTimeoutSeconds;
    int m_keepaliveIntervalSeconds = kDefaultKeepaliveIntervalSeconds;
    bool m_autoReconnect = false;
    int m_autoReconnectDelaySeconds = kDefaultAutoReconnectDelaySeconds;
    int m_autoReconnectMaxAttempts = kDefaultAutoReconnectMaxAttempts;
    QString m_tlsCaCertificateFile;
    QString m_tlsClientCertificateFile;
    QString m_tlsClientKeyFile;
    QString m_replayPcapFile;
    std::optional<core::pcap::ReplaySession> m_selectedReplay;
    bool m_replayGeometryOverride = false;
    bool m_matchReplaceEnabled = false;
    QVector<core::MatchReplaceRule> m_matchReplaceRules;

};

} // namespace session
