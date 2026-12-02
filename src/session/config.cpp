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

namespace session {

SessionConfig::SessionConfig(QObject *parent) : QObject(parent), m_name("New Session"), m_hostname(""), m_port(23), m_useTLS(false), m_deviceType("IBM-3179-2"), m_deviceName(""), m_screenRows(24), m_screenCols(80), m_codePage(core::CodePage::ID::CP037), m_terminalThemeId(ui::themes::defaultTerminalThemeId()) {}

SessionConfig::SessionConfig(const SessionConfig &other) : QObject(other.parent()), m_name(other.m_name), m_hostname(other.m_hostname), m_port(other.m_port), m_useTLS(other.m_useTLS), m_allowInvalidCertificates(other.m_allowInvalidCertificates), m_deviceType(other.m_deviceType), m_deviceName(other.m_deviceName), m_screenRows(other.m_screenRows), m_screenCols(other.m_screenCols), m_codePage(other.m_codePage), m_terminalThemeId(other.m_terminalThemeId), m_viewOptions(other.m_viewOptions), m_terminalZoomPercent(other.m_terminalZoomPercent), m_startupScriptSource(other.m_startupScriptSource), m_startupScriptName(other.m_startupScriptName), m_startupScriptPath(other.m_startupScriptPath), m_startupScriptLinked(other.m_startupScriptLinked), m_startupScriptTrigger(other.m_startupScriptTrigger), m_startupScriptOnReconnect(other.m_startupScriptOnReconnect), m_sessionVariables(other.m_sessionVariables), m_username(other.m_username), m_password(other.m_password), m_mcpAllowed(other.m_mcpAllowed), m_pcCommandPolicy(other.m_pcCommandPolicy), m_connectTimeoutSeconds(other.m_connectTimeoutSeconds), m_keepaliveIntervalSeconds(other.m_keepaliveIntervalSeconds), m_autoReconnect(other.m_autoReconnect), m_autoReconnectDelaySeconds(other.m_autoReconnectDelaySeconds), m_autoReconnectMaxAttempts(other.m_autoReconnectMaxAttempts), m_tlsCaCertificateFile(other.m_tlsCaCertificateFile), m_tlsClientCertificateFile(other.m_tlsClientCertificateFile), m_tlsClientKeyFile(other.m_tlsClientKeyFile), m_replayPcapFile(other.m_replayPcapFile), m_selectedReplay(other.m_selectedReplay), m_replayGeometryOverride(other.m_replayGeometryOverride), m_matchReplaceEnabled(other.m_matchReplaceEnabled), m_matchReplaceRules(other.m_matchReplaceRules) {}
