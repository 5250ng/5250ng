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

#include "tool_definitions.h"
#include "config.h"

namespace agent {

// Kept in name order for the AI Tools settings page.
static const QList<ToolDefinition> kProviderTools = {
    {kToolFindText, kToolFindTextDescription, toolFindTextSchema},
    {kToolGenerateScript, kToolGenerateScriptDescription, toolGenerateScriptSchema},
    {kToolGetCursorPosition, kToolGetCursorPositionDescription, toolGetCursorPositionSchema},
    {kToolGetFieldAt, kToolGetFieldAtDescription, toolGetFieldAtSchema},
    {kToolGetScreenSize, kToolGetScreenSizeDescription, toolGetScreenSizeSchema},
    {kToolListFiles, kToolListFilesDescription, toolListFilesSchema},
    {kToolListScreenHistory, kToolListScreenHistoryDescription, toolListScreenHistorySchema},
    {kToolMoveCursor, kToolMoveCursorDescription, toolMoveCursorSchema},
    {kToolPcapStatus, kToolPcapStatusDescription, recordingControlSchema},
    {kToolReadFile, kToolReadFileDescription, toolReadFileSchema},
    {kToolReadLine, kToolReadLineDescription, toolReadLineSchema},
    {kToolReadRegion, kToolReadRegionDescription, toolReadRegionSchema},
    {kToolReadScreen, kToolReadScreenDescription +
        QStringLiteral(" Use list_screen_history and read_screen_history for earlier recorded screens."),
        toolReadScreenSchema},
    {kToolReadScreenHistory, kToolReadScreenHistoryDescription, toolReadScreenHistorySchema},
    {kToolRequestApproval, kToolRequestApprovalDescription, toolRequestApprovalSchema},
    {kToolRunScript, kToolRunScriptDescription, toolRunScriptSchema},
    {kToolSendKeys, kToolSendKeysDescription, toolSendKeysSchema},
    {kToolSetCursorPosition, kToolSetCursorPositionDescription, toolSetCursorPositionSchema},
    {kToolStartPcap, kToolStartPcapDescription, toolStartPcapSchema},
    {kToolStartVideo, kToolStartVideoDescription, toolStartVideoSchema},
    {kToolStopPcap, kToolStopPcapDescription, recordingControlSchema},
    {kToolStopVideo, kToolStopVideoDescription, recordingControlSchema},
    {kToolTypeText, kToolTypeTextDescription, toolTypeTextSchema},
    {kToolVideoStatus, kToolVideoStatusDescription, recordingControlSchema},
    {kToolWaitForText, kToolWaitForTextDescription, toolWaitForTextSchema},
    {kToolWriteFile, kToolWriteFileDescription, toolWriteFileSchema},
};

const QList<ToolDefinition> &providerToolDefinitions() {
    return kProviderTools;
}

static QString effectiveDescription(const ToolDefinition &def, const AgentConfig &cfg) {
    ToolConfig tc = cfg.toolConfig(def.name);
    if (!tc.customDescription.isEmpty())
        return tc.customDescription;
    return def.defaultDescription;
}

QJsonArray anthropicToolsArray() {
    const auto &cfg = AgentConfig::instance();
    QJsonArray arr;
    for (const auto &def : kProviderTools) {
        ToolConfig tc = cfg.toolConfig(def.name);
        if (!tc.enabled) continue;

        QJsonObject tool;
        tool["name"] = def.name;
        tool["description"] = effectiveDescription(def, cfg);
        tool["input_schema"] = def.schema();
        arr.append(tool);
    }
    return arr;
}

QJsonArray openaiToolsArray() {
    const auto &cfg = AgentConfig::instance();
    QJsonArray arr;
    for (const auto &def : kProviderTools) {
        ToolConfig tc = cfg.toolConfig(def.name);
        if (!tc.enabled) continue;

        QJsonObject func;
        func["name"] = def.name;
        func["description"] = effectiveDescription(def, cfg);
        func["parameters"] = def.schema();

        QJsonObject tool;
        tool["type"] = "function";
        tool["function"] = func;
        arr.append(tool);
    }
    return arr;
}

} // namespace agent
