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

#include "McpToolHandler.h"
#include "McpSessionRegistry.h"
#include "mcp_validation.h"
#include "script_escape.h"
#include "script_timeout.h"
#include "session/manager.h"
#include "agent/agent_script_runner.h"
#include "agent/tool_call.h"
#include "agent/tool_definitions.h"
#include "agent/send_key_items.h"
#include "core/ebcdic.h"
#include "core/read_text_file.h"
#include "logger/logger.h"
#include "ui/themes/terminal_theme_manager.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/Q5250ScreenWidget/screen_buffer.h"
#include <QDir>
#include <climits>
#include <cmath>
#include <filesystem>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QSaveFile>
#include <QScopeGuard>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QUuid>

namespace mcp {

#define MCP_LOG(msg) logger::Logger::instance()->debug_with_prefix("[MCP]", msg)
#define MCP_ERROR(msg) logger::Logger::instance()->error_with_prefix("[MCP]", msg)

McpToolHandler::McpToolHandler(McpSessionRegistry *registry, QObject *parent)
    : QObject(parent), m_registry(registry) {
    connect(m_registry, &McpSessionRegistry::sessionRemoved, this,
            [this](const QString &sessionId) { m_savedCredentials.remove(sessionId); });
}

QList<session::SessionConfig> McpToolHandler::mcpAllowedSavedSessions() const {
    QList<session::SessionConfig> all;
    if (m_savedSessionsProvider) {
        all = m_savedSessionsProvider();
    } else {
        session::SessionManager manager;
        for (const QString &name : manager.listSessions()) {
            session::SessionConfig config;
            if (manager.loadSession(name, config))
                all.append(config);
        }
    }
    QList<session::SessionConfig> allowed;
    for (const auto &config : all) {
        if (config.mcpAllowed())
            allowed.append(config);
    }
    return allowed;
}

void McpToolHandler::openSession(const QString &sessionId, const session::SessionConfig &config,
                                 bool reuseCredentials) {
    McpSessionInfo info;
    info.sessionId = sessionId;
    info.hostname = config.isReplay() ? config.name() : config.hostname();
    info.port = config.port();
    info.useTLS = config.useTLS();
    m_registry->addSession(info);
    if (reuseCredentials && !config.password().isEmpty())
        m_savedCredentials.insert(sessionId, {config.username(), config.password()});
    emit createSessionRequested(sessionId, config);
}

void McpToolHandler::onSessionCreated(const QString &sessionId,
                                      ui::widgets::Q5250ScreenWidget *widget) {
    m_registry->setDisplayWidget(sessionId, widget);
}

QJsonObject McpToolHandler::makeResult(const QString &text, bool isError) const {
    QJsonObject content;
    content["type"] = "text";
    content["text"] = text;

    QJsonObject result;
    result["content"] = QJsonArray{content};
    result["isError"] = isError;
    return result;
}

// ---------------------------------------------------------------------------
// Tool list
// ---------------------------------------------------------------------------

/// Names of tools that require a session_id parameter.
static bool isSessionAwareTool(const QString &name) {
    return name == agent::kToolReadScreen
        || name == agent::kToolReadLine
        || name == agent::kToolReadRegion
        || name == agent::kToolGetCursorPosition
        || name == agent::kToolGetScreenSize
        || name == agent::kToolGetFieldAt
        || name == agent::kToolFindText
        || name == agent::kToolSendKeys
        || name == agent::kToolPressKey
        || name == agent::kToolPressKeys
        || name == agent::kToolTypeText
        || name == agent::kToolSetCursorPosition
        || name == agent::kToolMoveCursor
        || name == agent::kToolWaitForText
        || name == agent::kToolRunScript
        || name == agent::kToolLogin
        || name == agent::kToolClearInputs
        || agent::isRecordingTool(name);
}

QJsonArray McpToolHandler::listTools() const {
    struct ToolDef {
        QString name;
        QString description;
        QJsonObject (*schemaFn)();
    };

    // Session-aware tools from agent definitions
    const ToolDef agentTools[] = {
        {agent::kToolClearInputs, agent::kToolClearInputsDescription, agent::toolClearInputsSchema},
        {agent::kToolFindText, agent::kToolFindTextDescription, agent::toolFindTextSchema},
        {agent::kToolGetCursorPosition, agent::kToolGetCursorPositionDescription, agent::toolGetCursorPositionSchema},
        {agent::kToolGetFieldAt, agent::kToolGetFieldAtDescription, agent::toolGetFieldAtSchema},
        {agent::kToolGetScreenSize, agent::kToolGetScreenSizeDescription, agent::toolGetScreenSizeSchema},
        {agent::kToolListFiles, agent::kToolListFilesDescription, agent::toolListFilesSchema},
        {agent::kToolLogin, agent::kToolLoginDescription, agent::toolLoginSchema},
        {agent::kToolMoveCursor, agent::kToolMoveCursorDescription, agent::toolMoveCursorSchema},
        {agent::kToolPcapStatus, agent::kToolPcapStatusDescription, agent::recordingControlSchema},
        {agent::kToolPressKey, agent::kToolPressKeyDescription, agent::toolPressKeySchema},
        {agent::kToolPressKeys, agent::kToolPressKeysDescription, agent::toolPressKeysSchema},
        {agent::kToolReadFile, agent::kToolReadFileDescription, agent::toolReadFileSchema},
        {agent::kToolReadLine, agent::kToolReadLineDescription, agent::toolReadLineSchema},
        {agent::kToolReadRegion, agent::kToolReadRegionDescription, agent::toolReadRegionSchema},
        {agent::kToolReadScreen, agent::kToolReadScreenDescription, agent::toolReadScreenSchema},
        {agent::kToolRunScript, agent::kToolRunScriptDescription, agent::toolRunScriptSchema},
        {agent::kToolSendKeys, agent::kToolSendKeysDescription, agent::toolSendKeysSchema},
        {agent::kToolSetCursorPosition, agent::kToolSetCursorPositionDescription, agent::toolSetCursorPositionSchema},
        {agent::kToolStartPcap, agent::kToolStartPcapDescription, agent::toolStartPcapSchema},
        {agent::kToolStopPcap, agent::kToolStopPcapDescription, agent::recordingControlSchema},
        {agent::kToolStopVideo, agent::kToolStopVideoDescription, agent::recordingControlSchema},
        {agent::kToolTypeText, agent::kToolTypeTextDescription, agent::toolTypeTextSchema},
        {agent::kToolVideoStatus, agent::kToolVideoStatusDescription, agent::recordingControlSchema},
        {agent::kToolWaitForText, agent::kToolWaitForTextDescription, agent::toolWaitForTextSchema},
        {agent::kToolWriteFile, agent::kToolWriteFileDescription, agent::toolWriteFileSchema},
    };

    // MCP-only tools
    const ToolDef mcpTools[] = {
        {agent::kToolCreateSession, agent::kToolCreateSessionDescription, agent::toolCreateSessionSchema},
        {agent::kToolCloseSession, agent::kToolCloseSessionDescription, agent::toolCloseSessionSchema},
        {agent::kToolListSavedSessions, agent::kToolListSavedSessionsDescription, agent::toolListSavedSessionsSchema},
        {agent::kToolListSessions, agent::kToolListSessionsDescription, agent::toolListSessionsSchema},
        {agent::kToolScreenshot, agent::kToolScreenshotDescription, agent::toolScreenshotSchema},
        {agent::kToolWaitForDisplay, agent::kToolWaitForDisplayDescription, agent::toolWaitForDisplaySchema},
        {agent::kToolStartVideo, agent::kToolStartVideoDescription, agent::toolMcpStartVideoSchema},
        {agent::kToolListThemes, agent::kToolListThemesDescription, agent::toolListThemesSchema},
        {agent::kToolThemeSetImage, agent::kToolThemeSetImageDescription, agent::toolThemeSetImageSchema},
        {agent::kToolThemeSetColor, agent::kToolThemeSetColorDescription, agent::toolThemeSetColorSchema},
        {agent::kToolThemeRemoveImage, agent::kToolThemeRemoveImageDescription, agent::toolThemeRemoveImageSchema},
        {agent::kToolThemeSetCrt, agent::kToolThemeSetCrtDescription, agent::toolThemeSetCrtSchema},
        {agent::kToolThemeRemoveCrt, agent::kToolThemeRemoveCrtDescription, agent::toolThemeRemoveCrtSchema},
        {agent::kToolThemeReset, agent::kToolThemeResetDescription, agent::toolThemeResetSchema},
        {agent::kToolThemeSetFromFile, agent::kToolThemeSetFromFileDescription, agent::toolThemeSetFromFileSchema},
        {agent::kToolThemeImport, agent::kToolThemeImportDescription, agent::toolThemeImportSchema},
        {agent::kToolThemeExport, agent::kToolThemeExportDescription, agent::toolThemeExportSchema},
        {agent::kToolRenderPcapVideo, agent::kToolRenderPcapVideoDescription, agent::toolRenderPcapVideoSchema},
        {agent::kToolGetTheme, agent::kToolGetThemeDescription, agent::toolGetThemeSchema},
        {agent::kToolSetDebugLogging, agent::kToolSetDebugLoggingDescription, agent::toolSetDebugLoggingSchema},
        {agent::kToolGetLogs, agent::kToolGetLogsDescription, agent::toolGetLogsSchema},
    };

    // Build session_id property once
    QJsonObject sidProp;
    sidProp["type"] = "string";
    sidProp["description"] = "Session ID returned by create_session";

    QJsonArray arr;

    // Add MCP-only tools first
    for (const auto &t : mcpTools) {
        QJsonObject tool;
        tool["name"] = t.name;
        tool["description"] = t.description;
        tool["inputSchema"] = t.schemaFn();
        arr.append(tool);
    }

    if (m_headless) {
        arr.append(QJsonObject{{"name", agent::kToolQuit}, {"description", agent::kToolQuitDescription},
                               {"inputSchema", agent::toolQuitSchema()}});
    }

    // Add agent tools, injecting session_id for session-aware ones
    for (const auto &t : agentTools) {
        QJsonObject schema = t.schemaFn();
        if (isSessionAwareTool(t.name)) {
            QJsonObject props = schema["properties"].toObject();
            props["session_id"] = sidProp;
            schema["properties"] = props;
            QJsonArray req = schema["required"].toArray();
            req.append("session_id");
            schema["required"] = req;
        }
        QJsonObject tool;
        tool["name"] = t.name;
        tool["description"] = t.description;
        tool["inputSchema"] = schema;
        arr.append(tool);
    }

    return arr;
}

// ---------------------------------------------------------------------------
// Tool dispatch
// ---------------------------------------------------------------------------

QJsonObject McpToolHandler::callTool(const QString &name, const QJsonObject &arguments) {
    QEventLoop loop;
    QJsonObject deferred;
    McpRequestCancellation cancellation;
    const auto result = callTool(name, arguments, {&loop, &cancellation, [&](const QJsonObject &response) {
        deferred = response;
        loop.quit();
    }});
    if (!result.isEmpty())
        return result;
    if (deferred.isEmpty())
        loop.exec();
    return deferred;
}

QJsonObject McpToolHandler::callTool(const QString &name, const QJsonObject &arguments,
                                    const Request &request) {
    MCP_LOG(QString("Tool call: %1").arg(name));

    const QString sessionId = arguments.value("session_id").toString();
    const auto busy = m_busySessions.constFind(sessionId);
    // Closing a tab stops its script before disposing of the display.
    if (busy != m_busySessions.constEnd() &&
        (name != agent::kToolCloseSession || *busy != BusyOperation::Script)) {
        MCP_LOG(QString("Rejected call to '%1' — session %2 is busy").arg(name, sessionId));
        return makeResult("Session is busy processing another tool call. Try again.", true);
    }

    if (name == agent::kToolQuit && m_headless) {
        auto result = makeResult("Headless 5250ng is shutting down.");
        result["_meta"] = QJsonObject{{"5250ng/shutdown", true}};
        return result;
    }

    // Session lifecycle
    if (name == agent::kToolCreateSession)
        return handleCreateSession(arguments, request);
    if (name == agent::kToolCloseSession)     return handleCloseSession(arguments);
    if (name == agent::kToolListSavedSessions) return handleListSavedSessions();
    if (name == agent::kToolListSessions)     return handleListSessions();
    if (name == agent::kToolScreenshot)       return handleScreenshot(arguments);
    if (name == agent::kToolWaitForDisplay)   return handleWaitForDisplay(arguments, request);

    if (agent::isRecordingTool(name)) {
        QJsonObject error;
        auto *widget = resolveSession(arguments, error);
        if (!widget)
            return error;
        const QJsonObject status = widget->recordingTool(name, arguments);
        if (status.contains("error"))
            return makeResult(status.value("error").toString(), true);
        return makeResult(QString::fromUtf8(QJsonDocument(status).toJson(QJsonDocument::Compact)));
    }

    // Session-aware tools (read-only)
    if (name == agent::kToolReadScreen)       return handleReadScreen(arguments);
    if (name == agent::kToolReadLine)         return handleReadLine(arguments);
    if (name == agent::kToolReadRegion)       return handleReadRegion(arguments);
    if (name == agent::kToolGetCursorPosition) return handleGetCursorPosition(arguments);
    if (name == agent::kToolGetScreenSize)    return handleGetScreenSize(arguments);
    if (name == agent::kToolGetFieldAt)       return handleGetFieldAt(arguments);
    if (name == agent::kToolFindText)         return handleFindText(arguments);

    // Session-aware tools (actions)
    if (name == agent::kToolSendKeys)         return handleSendKeys(arguments, request);
    if (name == agent::kToolPressKey)         return handlePressKey(arguments, request);
    if (name == agent::kToolPressKeys)        return handlePressKeys(arguments, request);
    if (name == agent::kToolTypeText)         return handleTypeText(arguments, request);
    if (name == agent::kToolSetCursorPosition) return handleSetCursorPosition(arguments, request);
    if (name == agent::kToolMoveCursor)       return handleMoveCursor(arguments, request);
    if (name == agent::kToolWaitForText)      return handleWaitForText(arguments, request);
    if (name == agent::kToolRunScript)        return handleRunScript(arguments, request);
    if (name == agent::kToolLogin)            return handleLogin(arguments, request);
    if (name == agent::kToolClearInputs)     return handleClearInputs(arguments, request);

    // Session-independent
    if (name == agent::kToolListFiles)        return handleListFiles(arguments);
    if (name == agent::kToolReadFile)         return handleReadFile(arguments);
    if (name == agent::kToolWriteFile)        return handleWriteFile(arguments);
    if (name == agent::kToolSetDebugLogging)  return handleSetDebugLogging(arguments);
    if (name == agent::kToolGetLogs)          return handleGetLogs(arguments);
    if (name == agent::kToolListThemes)       return handleListThemes(arguments);
    if (name == agent::kToolThemeSetImage)
        return handleThemeMutation(name, arguments);
    if (name == agent::kToolThemeSetColor)
        return handleThemeMutation(name, arguments);
    if (name == agent::kToolThemeRemoveImage)
        return handleThemeMutation(name, arguments);
    if (name == agent::kToolThemeSetCrt)
        return handleThemeMutation(name, arguments);
    if (name == agent::kToolThemeRemoveCrt)
        return handleThemeMutation(name, arguments);
    if (name == agent::kToolThemeReset)
        return handleThemeMutation(name, arguments);
    if (name == agent::kToolThemeSetFromFile)
        return handleThemeMutation(name, arguments);
    if (name == agent::kToolThemeImport)      return handleThemeImport(arguments);
    if (name == agent::kToolThemeExport)      return handleThemeExport(arguments);
    if (name == agent::kToolRenderPcapVideo) return handleRenderPcapVideo(arguments, request);
    if (name == agent::kToolGetTheme)         return handleGetTheme(arguments);

    // McpServer answers names outside listTools() with a -32602 error
    // before calling here; this covers a direct caller
    return makeResult(unknownToolMessage(name), true);
}

bool McpToolHandler::hasTool(const QString &name) const {
    for (const QJsonValue &tool : listTools()) {
        if (tool.toObject().value("name").toString() == name)
            return true;
    }
    return false;
}

QString McpToolHandler::unknownToolMessage(const QString &name) {
    if (name.isEmpty())
        return QStringLiteral("No tool name provided.");
    if (name == agent::kToolConnect)
        return QStringLiteral("The 'connect' tool has been replaced by 'create_session'.");
    if (name == agent::kToolGenerateScript)
        return QStringLiteral("generate_5250script is not available over MCP.");
    return QStringLiteral("Unknown tool: ") + name;
}

// ---------------------------------------------------------------------------
// Session resolution helper
// ---------------------------------------------------------------------------

ui::widgets::Q5250ScreenWidget *McpToolHandler::resolveSession(
    const QJsonObject &args, QJsonObject &errorResult)
{
    QString sessionId = args.value("session_id").toString();
    if (sessionId.isEmpty()) {
        errorResult = makeResult("Missing required parameter: session_id", true);
        return nullptr;
    }
    // Returns a snapshot by value: the QPointer inside tracks widget
    // destruction, and holding a copy means a later registry mutation
    // cannot invalidate what we read here.
    McpSessionInfo info = m_registry->session(sessionId);
    if (info.sessionId.isEmpty() || !info.displayWidget) {
        MCP_ERROR(QString("Session not found: %1").arg(sessionId));
        errorResult = makeResult("Session not found or has been closed: " + sessionId, true);
        return nullptr;
    }
    return info.displayWidget;
}

// ---------------------------------------------------------------------------
// Session lifecycle tools
// ---------------------------------------------------------------------------

QJsonObject McpToolHandler::handleCreateSession(const QJsonObject &args, const Request &request) {
    QString hostname = args.value("hostname").toString();
    QString profile = args.value("profile").toString();
    if (!hostname.isEmpty() && !profile.isEmpty())
        return makeResult("Pass either hostname or profile, not both.", true);
    if (hostname.isEmpty() && profile.isEmpty())
        return makeResult("No hostname provided.", true);

    const QJsonValue wait = args.value("await_ready_seconds");
    const int waitSeconds = wait.isUndefined() ? 0 : wait.toInt(-1);
    if (waitSeconds < 0 || waitSeconds > agent::kMaxCreateSessionWaitSeconds) {
        return makeResult(QString("await_ready_seconds must be an integer between 0 and %1.")
                              .arg(agent::kMaxCreateSessionWaitSeconds), true);
    }
    const QJsonValue firstDisplay = args.value("await_first_screen");
    if (!firstDisplay.isUndefined() && !firstDisplay.isBool())
        return makeResult("await_first_screen must be a boolean.", true);
    const bool waitForDisplay = firstDisplay.toBool();
    if (waitForDisplay && waitSeconds == 0)
        return makeResult("await_first_screen requires a positive await_ready_seconds.", true);

    session::SessionConfig config;
    if (!profile.isEmpty()) {
        bool found = false;
        for (const auto &saved : mcpAllowedSavedSessions()) {
            if (saved.name() == profile) {
                config = saved;
                found = true;
                break;
            }
        }
        if (!found)
            return makeResult(QString("No saved session named '%1' is available to MCP "
                                      "clients. Use list_saved_sessions.").arg(profile), true);
        hostname = config.hostname();
    } else {
        quint16 port = 0;
        if (!parseTcpPort(args.value("port"), &port)) {
            return makeResult("Port must be an integer between 1 and 65535.", true);
        }
        const QJsonValue tlsOption = args.value("useTLS");
        if (!tlsOption.isUndefined() && !tlsOption.isBool())
            return makeResult("useTLS must be a boolean.", true);

        QString deviceType = args.value("deviceType").toString("IBM-3179-2").trimmed();
        if (deviceType.isEmpty())
            return makeResult("Device type must not be empty.", true);
        config.setHostname(hostname);
        config.setPort(port);
        config.setUseTLS(tlsOption.toBool());
        config.setDeviceType(deviceType);
    }
    quint16 port = config.port();
    bool useTLS = config.useTLS();
    QString deviceType = config.deviceType();

    MCP_LOG(QString("Creating session to %1:%2 (TLS=%3, device=%4)")
                .arg(hostname).arg(port).arg(useTLS).arg(deviceType));

    const QString sessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);

    const auto startSession = [this, sessionId, config, savedProfile = !profile.isEmpty()] {
        openSession(sessionId, config, savedProfile);
    };

    if (waitSeconds > 0) {
        auto *timer = new QTimer(request.lifetime);
        timer->setSingleShot(true);
        timer->setTimerType(Qt::PreciseTimer);
        const auto finish = [this, timer, request, sessionId, waitForDisplay](bool expired, bool cancelled) {
            if (timer->property("finished").toBool())
                return;
            const auto info = m_registry->session(sessionId);
            const bool ended = info.state == McpConnectionState::Failed || info.state == McpConnectionState::Disconnected;
            const bool ready = info.state == McpConnectionState::Ready &&
                (!waitForDisplay || info.firstDisplayReceived);
            if (!expired && !cancelled && !ended && !info.sessionId.isEmpty() &&
                (!info.displayWidget || (!ready && info.connectionError.isEmpty())))
                return;

            timer->setProperty("finished", true);
            timer->stop();
            timer->deleteLater();
            const auto result = cancelled ? makeResult("Connection readiness wait cancelled.", true)
                                          : createSessionResult(sessionId, info, true, expired, waitForDisplay);
            if ((expired || cancelled || ended) && !info.displayWidget)
                m_registry->removeSession(sessionId);
            // The caller records the pending response after returning from
            // this method. Queue completion even when the host is ready now.
            const QPointer<QObject> lifetime(request.lifetime);
            QMetaObject::invokeMethod(this, [lifetime, callback = request.finish, result] {
                if (lifetime)
                    callback(result);
            }, Qt::QueuedConnection);
        };
        const auto sessionChanged = [sessionId, finish](const QString &changedSessionId) {
            if (changedSessionId == sessionId)
                finish(false, false);
        };
        // The socket can publish its terminal state just before its error text.
        connect(m_registry, &McpSessionRegistry::sessionChanged, timer, sessionChanged, Qt::QueuedConnection);
        connect(m_registry, &McpSessionRegistry::sessionRemoved, timer, sessionChanged);
        connect(timer, &QTimer::timeout, timer, [finish] { finish(true, false); });
        connect(request.cancellation, &McpRequestCancellation::cancelled, timer,
                [finish] { finish(false, true); });
        timer->start(waitSeconds * 1000);
        QMetaObject::invokeMethod(timer, [timer, startSession] {
            if (!timer->property("finished").toBool())
                startSession();
        }, Qt::QueuedConnection);
        return {};
    }

    // MainWindow opens the tab synchronously. Retain the creation deadline
    // for queued consumers, while leaving connection progress to the worker.
    QEventLoop loop;
    const auto tabChanged = [this, &loop, &sessionId](const QString &changedSessionId) {
        if (changedSessionId != sessionId)
            return;
        const auto pending = m_registry->session(sessionId);
        if (pending.sessionId.isEmpty() || pending.displayWidget)
            loop.quit();
    };
    connect(m_registry, &McpSessionRegistry::sessionChanged, &loop, tabChanged);
    connect(m_registry, &McpSessionRegistry::sessionRemoved, &loop, tabChanged);
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    connect(request.cancellation, &McpRequestCancellation::cancelled, &loop, &QEventLoop::quit);
    m_busySessions.insert(sessionId, BusyOperation::Create);
    startSession();
    const auto sessionPending = m_registry->session(sessionId);
    if (!request.cancellation->isCancelled() && !sessionPending.sessionId.isEmpty() &&
        !sessionPending.displayWidget)
        loop.exec();
    m_busySessions.remove(sessionId);

    const auto created = m_registry->session(sessionId);
    if (!created.displayWidget) {
        MCP_ERROR(QString("Session creation timed out for %1:%2").arg(hostname).arg(port));
        m_registry->removeSession(sessionId);
    }
    return createSessionResult(sessionId, created, false, !created.displayWidget);
}

static QJsonObject connectionDetails(const McpSessionInfo &info) {
    QJsonObject details{{"session_id", info.sessionId},
                        {"hostname", info.hostname},
                        {"port", info.port},
                        {"tls", info.useTLS},
                        {"state", connectionStateName(info.state)},
                        {"ready", info.state == McpConnectionState::Ready},
                        {"display_ready", info.firstDisplayReceived},
                        {"display_sequence", info.displaySequence}};
    if (!info.connectionError.isEmpty())
        details["error"] = info.connectionError;
    return details;
}

QJsonObject McpToolHandler::createSessionResult(const QString &sessionId, const McpSessionInfo &info,
                                               bool waitRequested, bool expired, bool waitForDisplay) const {
    QJsonObject details = connectionDetails(info);
    QString text = QString("session_id: %1\n").arg(sessionId);
    QString status;
    bool isError = false;
    if (info.sessionId.isEmpty()) {
        status = "closed";
        details = {{"session_id", sessionId}, {"ready", false}, {"error", "Session tab was closed."}};
        text += details.value("error").toString();
        isError = true;
    } else if (info.state == McpConnectionState::Failed || info.state == McpConnectionState::Disconnected) {
        status = connectionStateName(info.state);
        const QString error = info.connectionError.isEmpty()
            ? QStringLiteral("The connection ended before becoming ready.") : info.connectionError;
        details["error"] = error;
        text += error;
        isError = waitRequested || !info.displayWidget;
    } else if (!info.displayWidget) {
        status = "failed";
        details["ready"] = false;
        details["error"] = "Session creation timed out.";
        text += details.value("error").toString();
        isError = true;
    } else if (expired && waitForDisplay && !info.firstDisplayReceived) {
        status = "timeout";
        const QString error = "Timed out waiting for the host's first display.";
        details["error"] = error;
        text += error;
        isError = true;
    } else if (info.state == McpConnectionState::Ready) {
        status = "ready";
        text += QString("Connected to %1:%2. TN5250 negotiation finished.")
                    .arg(info.hostname).arg(info.port);
    } else if (expired) {
        status = "timeout";
        text += "The connection is still opening. Check list_sessions for its current state.";
    } else {
        status = "connecting";
        text += QString("Connecting to %1:%2 in the background. Check list_sessions for its "
                        "current state and read_screen for the host's screen.")
                    .arg(info.hostname).arg(info.port);
    }
    details["status"] = status;
    auto result = makeResult(text, isError);
    result["_meta"] = QJsonObject{{"5250ng/connection", details}};
    return result;
}

QJsonObject McpToolHandler::handleCloseSession(const QJsonObject &args) {
    QString sessionId = args.value("session_id").toString();
    if (sessionId.isEmpty())
        return makeResult("Missing required parameter: session_id", true);

    if (!m_registry->hasSession(sessionId))
        return makeResult("Session not found: " + sessionId, true);

    MCP_LOG(QString("Closing session: %1").arg(sessionId));
    // Remove from registry first to prevent dangling widget pointers.
    // onCloseTabRequested also calls onSessionClosed→removeSession, but
    // the second remove is a harmless no-op.
    m_registry->removeSession(sessionId);
    emit closeSessionRequested(sessionId);

    return makeResult("Session closed: " + sessionId);
}

QJsonObject McpToolHandler::handleListSavedSessions() {
    const auto sessions = mcpAllowedSavedSessions();
    if (sessions.isEmpty())
        return makeResult("No saved sessions are available to MCP clients. Enable "
                          "\"Allow MCP clients to open this session\" in a saved "
                          "session's settings.");

    QStringList lines;
    for (const auto &s : sessions) {
        lines << QString("profile: %1  host: %2:%3  tls: %4  saved credentials: %5")
                     .arg(s.name(), s.hostname())
                     .arg(s.port())
                     .arg(s.useTLS() ? "yes" : "no")
                     .arg(s.password().isEmpty() ? "no" : "yes");
    }
    return makeResult(lines.join('\n'));
}

QJsonObject McpToolHandler::handleListSessions() {
    auto sessions = m_registry->allSessions();
    QStringList lines;
    QJsonArray connections;
    for (const auto &s : sessions) {
        lines << QString("session_id: %1  host: %2:%3  tls: %4  connected: %5  state: %6%7")
                     .arg(s.sessionId, s.hostname)
                     .arg(s.port)
                     .arg(s.useTLS ? "yes" : "no")
                     .arg(s.connected() ? "yes" : "no", connectionStateName(s.state),
                          s.connectionError.isEmpty() ? QString() : "  error: " + s.connectionError);
        connections.append(connectionDetails(s));
    }
    auto result = makeResult(lines.isEmpty() ? QStringLiteral("No active MCP sessions.") : lines.join('\n'));
    result["_meta"] = QJsonObject{{"5250ng/connections", connections}};
    return result;
}

QJsonObject McpToolHandler::makeJsonResult(const QJsonObject &object) const {
    return makeResult(QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
}

QJsonObject McpToolHandler::sessionThemeResult(const QString &tool, const QJsonObject &args) {
    QJsonObject error;
    auto *widget = resolveSession(args, error);
    if (!widget)
        return {{"error", error.value("content").toArray().at(0).toObject().value("text")}};
    if (!m_sessionThemeHandler)
        return {{"error", "Session theme settings are unavailable."}};
    return m_sessionThemeHandler(widget, tool, args);
}

QJsonObject McpToolHandler::handleThemeMutation(const QString &tool, const QJsonObject &args) {
    const auto result = sessionThemeResult(tool, args);
    if (result.contains("error"))
        return makeResult(result.value("error").toString(), true);
    return makeJsonResult(result);
}

QJsonObject McpToolHandler::handleListThemes(const QJsonObject &args) {
    auto &manager = ui::themes::TerminalThemeManager::instance();
    QJsonArray installed;
    for (const auto &id : manager.availableThemes()) {
        const auto theme = manager.theme(id);
        installed.append(QJsonObject{{"id", id}, {"displayName", theme.displayName},
                                     {"description", theme.description}, {"builtin", theme.builtin},
                                     {"parentThemeId", theme.parentThemeId}});
    }
    QJsonObject result{{"default_theme_id", manager.defaultThemeId()}, {"themes", installed}};
    if (args.contains("session_id")) {
        const auto current = sessionThemeResult(agent::kToolListThemes, args);
        if (current.contains("error"))
            return makeResult(current.value("error").toString(), true);
        result["session"] = current;
    }
    return makeJsonResult(result);
}

QJsonObject McpToolHandler::handleThemeImport(const QJsonObject &args) {
    const QString path = args.value("path").toString();
    if (path.trimmed().isEmpty())
        return makeResult("Parameter path must be a non-empty theme file path.", true);
    const auto imported = ui::themes::TerminalThemeManager::instance().importThemeFile(path);
    if (!imported)
        return makeResult(imported.error, true);
    return makeJsonResult({{"id", imported.id}, {"original_id", imported.originalId},
                           {"renamed", imported.id != imported.originalId}});
}

QJsonObject McpToolHandler::handleThemeExport(const QJsonObject &args) {
    const QString path = args.value("path").toString();
    if (path.trimmed().isEmpty())
        return makeResult("Parameter path must be a non-empty theme file path.", true);
    if (args.contains("session_id") == args.contains("id"))
        return makeResult("Provide exactly one of id or session_id.", true);
    if (args.contains("session_id"))
        return handleThemeMutation(agent::kToolThemeExport, args);
    const QString id = args.value("id").toString();
    if (id.trimmed().isEmpty())
        return makeResult("Parameter id must be a non-empty theme ID.", true);
    const auto exported = ui::themes::TerminalThemeManager::instance().exportThemeFile(id, path);
    if (!exported)
        return makeResult(exported.error, true);
    return makeJsonResult({{"id", exported.id}, {"path", exported.path},
                           {"image_embedded", exported.imageEmbedded}});
}

QJsonObject McpToolHandler::handleRenderPcapVideo(const QJsonObject &args, const Request &request) {
    if (!m_pcapVideoHandler)
        return makeResult("Offline PCAP rendering is unavailable.", true);
    const auto asToolResult = [this](const QJsonObject &data) {
        return data.contains("error") ? makeResult(data.value("error").toString(), true)
                                      : makeJsonResult(data);
    };
    const Request forwarded{request.lifetime, request.cancellation,
                            [asToolResult, complete = request.finish](const QJsonObject &data) {
        complete(asToolResult(data));
    }};
    const auto result = m_pcapVideoHandler(args, forwarded);
    return result.isEmpty() ? result : asToolResult(result);
}

QJsonObject McpToolHandler::handleGetTheme(const QJsonObject &args) {
    const QString id = args.value("id").toString();
    if (id.trimmed().isEmpty())
        return makeResult("Parameter id must be a non-empty theme ID.", true);
    auto theme = ui::themes::TerminalThemeManager::instance().resolvedTheme(id);
    if (theme.id.isEmpty())
        return makeResult(QString("Unknown theme ID '%1'. Call list_themes for available IDs.").arg(id), true);

    const bool hasImage = theme.backgroundMode == ui::themes::TerminalTheme::Image
        && (!theme.backgroundImageData.isEmpty() || !theme.backgroundImagePath.isEmpty());
    theme.backgroundImageData.clear();
    theme.backgroundImagePath.clear();
    auto result = theme.toJson();
    auto background = result.value("background").toObject();
    background["hasImage"] = hasImage;
    result["background"] = background;
    return makeJsonResult(result);
}

// ---------------------------------------------------------------------------
// Screen tools (require GUI thread access)
// ---------------------------------------------------------------------------

QString McpToolHandler::readScreenText(ui::widgets::Q5250ScreenWidget *widget) {
    if (!widget) return {};

    // MCP server runs on the main GUI thread, so we can access widgets directly.
    QString screenText;
    auto *buf = widget->screenBuffer();
    if (!buf) return {};
    for (int r = 0; r < buf->rows(); ++r) {
        QString line;
        for (int c = 0; c < buf->cols(); ++c) {
            uint8_t ch = buf->displayedCharacter(r, c);
            line += core::printableScreenCharacter(widget->codePage().toUnicode(ch));
        }
        while (line.endsWith(' '))
            line.chop(1);
        screenText += line + '\n';
    }
    return screenText;
}

static QJsonObject displayMeta(int sequence) {
    return {{"5250ng/display", QJsonObject{{"sequence", sequence}}}};
}

QJsonObject McpToolHandler::handleReadScreen(const QJsonObject &args) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    QString text = readScreenText(widget);
    auto result = makeResult(text.isEmpty() ? "(no screen content)" : text);
    // Lets a client see that the host has sent a display since its last read,
    // even when the text is the same.
    const int sequence = m_registry->session(args.value("session_id").toString()).displaySequence;
    result["_meta"] = displayMeta(sequence);
    return result;
}

QJsonObject McpToolHandler::handleWaitForDisplay(const QJsonObject &args, const Request &request) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    const QString sessionId = args.value("session_id").toString();
    const QJsonValue afterOption = args.value("after_sequence");
    const int after = afterOption.isUndefined() ? m_registry->session(sessionId).displaySequence
                                                : afterOption.toInt(-1);
    if (after < 0)
        return makeResult("after_sequence must be a non-negative integer.", true);
    const QJsonValue unlockedOption = args.value("require_unlocked");
    if (!unlockedOption.isUndefined() && !unlockedOption.isBool())
        return makeResult("require_unlocked must be a boolean.", true);
    const bool requireUnlocked = unlockedOption.toBool(true);
    const int timeout = agent::waitForTextTimeout(args.value("timeout"));
    if (timeout < 0)
        return makeResult(agent::waitForTextTimeoutError(), true);

    // The result, or an empty object while the wait has to go on.
    const auto outcome = [this, sessionId, after, requireUnlocked]() -> QJsonObject {
        using ui::widgets::KeyboardState;
        const auto info = m_registry->session(sessionId);
        if (info.sessionId.isEmpty() || !info.displayWidget)
            return makeResult("Terminal session was closed while waiting for a host display.", true);
        QString failure;
        const auto keyboard = info.displayWidget->keyboardState();
        if (info.state == McpConnectionState::Failed || info.state == McpConnectionState::Disconnected)
            failure = QStringLiteral("The host connection ended while waiting for a host display.");
        else if (requireUnlocked && keyboard == KeyboardState::ErrorLocked)
            failure = QStringLiteral("Keyboard is error-locked while waiting for a host display. "
                                     "Read the screen, then press ESC (Error Reset).");
        if (!failure.isEmpty()) {
            auto result = makeResult(failure, true);
            result["_meta"] = displayMeta(info.displaySequence);
            return result;
        }
        if (info.displaySequence <= after || (requireUnlocked && keyboard != KeyboardState::Unlocked))
            return {};
        return handleReadScreen({{"session_id", sessionId}});
    };
    const auto ready = outcome();
    if (!ready.isEmpty())
        return ready;

    // The session is not marked busy: waiting sends nothing, and other tools
    // may be needed to make the host answer.
    auto *timer = new QTimer(request.lifetime);
    timer->setSingleShot(true);
    const auto finish = [this, timer, request](const QJsonObject &result) {
        if (result.isEmpty() || timer->property("finished").toBool())
            return;
        timer->setProperty("finished", true);
        timer->stop();
        timer->deleteLater();
        const QPointer<QObject> lifetime(request.lifetime);
        QMetaObject::invokeMethod(this, [lifetime, callback = request.finish, result] {
            if (lifetime)
                callback(result);
        }, Qt::QueuedConnection);
    };
    const auto check = [finish, outcome] { finish(outcome()); };
    const auto checkSession = [sessionId, check](const QString &changedSessionId) {
        if (changedSessionId == sessionId)
            check();
    };
    // Queued: a display is counted while its record is still being applied.
    connect(m_registry, &McpSessionRegistry::hostDisplayCounted, timer, checkSession, Qt::QueuedConnection);
    connect(m_registry, &McpSessionRegistry::sessionChanged, timer, checkSession, Qt::QueuedConnection);
    connect(m_registry, &McpSessionRegistry::sessionRemoved, timer, checkSession, Qt::QueuedConnection);
    connect(widget, &ui::widgets::Q5250ScreenWidget::terminalStateChanged, timer, check, Qt::QueuedConnection);
    connect(widget, &QObject::destroyed, timer, check, Qt::QueuedConnection);
    connect(timer, &QTimer::timeout, timer, [this, sessionId, after, outcome, finish] {
        auto result = outcome();
        if (result.isEmpty()) {
            const int sequence = m_registry->session(sessionId).displaySequence;
            result = makeResult(sequence > after
                ? QStringLiteral("Timed out waiting for the keyboard to unlock after host display %1.").arg(sequence)
                : QStringLiteral("Timed out waiting for a host display after number %1.").arg(after), true);
            result["_meta"] = displayMeta(sequence);
        }
        finish(result);
    });
    connect(request.cancellation, &McpRequestCancellation::cancelled, timer, [this, finish] {
        finish(makeResult("Wait for a host display cancelled.", true));
    });
    timer->start(timeout);
    return {};
}

QJsonObject McpToolHandler::handleGetCursorPosition(const QJsonObject &args) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    int row = -1, col = -1;
    auto *buf = widget->screenBuffer();
    if (buf) {
        QPoint pos = buf->cursorPosition();
        row = pos.y();
        col = pos.x();
    }

    if (row < 0)
        return makeResult("Failed to read cursor position.", true);
    return makeResult(QString("row: %1, col: %2").arg(row).arg(col));
}

QJsonObject McpToolHandler::handleGetFieldAt(const QJsonObject &args) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    int row = args.value("row").toInt(-1);
    int col = args.value("col").toInt(-1);

    auto *buf = widget->screenBuffer();
    if (!buf)
        return makeResult("Failed to access screen buffer.", true);
    if (row < 0 || row >= buf->rows() || col < 0 || col >= buf->cols())
        return makeResult(QString("Position (%1, %2) out of bounds (screen is %3x%4).")
            .arg(row).arg(col).arg(buf->rows()).arg(buf->cols()), true);
    if (!buf->isInField(row, col))
        return makeResult(QString("No field at position (%1, %2).").arg(row).arg(col), true);

    auto field = buf->getField(row, col);
    QByteArray data = buf->getDisplayedFieldData(field);
    QString fieldText;
    for (uint8_t byte : data)
        fieldText += core::printableScreenCharacter(widget->codePage().toUnicode(byte));
    QString resultText = QString("startRow: %1, startCol: %2, length: %3, protected: %4, modified: %5, text: \"%6\"")
        .arg(field.startRow).arg(field.startCol).arg(field.length)
        .arg(field.protected_field ? "true" : "false")
        .arg(field.modified ? "true" : "false")
        .arg(fieldText.trimmed());
    return makeResult(resultText);
}

QJsonObject McpToolHandler::handleGetScreenSize(const QJsonObject &args) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    auto *buf = widget->screenBuffer();
    if (!buf)
        return makeResult("Failed to access screen buffer.", true);

    return makeResult(QString("rows: %1, cols: %2").arg(buf->rows()).arg(buf->cols()));
}

QJsonObject McpToolHandler::handleFindText(const QJsonObject &args) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    QString text = args.value("text").toString();
    if (text.isEmpty())
        return makeResult("Missing required parameter: text", true);

    auto *buf = widget->screenBuffer();
    if (!buf)
        return makeResult("Failed to access screen buffer.", true);

    // Read each row and search for the text
    QStringList matches;
    for (int r = 0; r < buf->rows(); ++r) {
        QString line;
        for (int c = 0; c < buf->cols(); ++c) {
            uint8_t ch = buf->displayedCharacter(r, c);
            line += core::printableScreenCharacter(widget->codePage().toUnicode(ch));
        }
        int col = 0;
        while ((col = line.indexOf(text, col, Qt::CaseInsensitive)) != -1) {
            matches << QString("row: %1, col: %2").arg(r).arg(col);
            ++col;
        }
    }

    if (matches.isEmpty())
        return makeResult("Text not found: " + text, true);

    return makeResult(matches.join('\n'));
}

QJsonObject McpToolHandler::handleReadLine(const QJsonObject &args) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    int row = args.value("row").toInt(-1);
    auto *buf = widget->screenBuffer();
    if (!buf)
        return makeResult("Failed to access screen buffer.", true);
    if (row < 0 || row >= buf->rows())
        return makeResult(QString("Row %1 out of bounds (screen has %2 rows).")
            .arg(row).arg(buf->rows()), true);

    QString line;
    for (int c = 0; c < buf->cols(); ++c) {
        uint8_t ch = buf->displayedCharacter(row, c);
        line += core::printableScreenCharacter(widget->codePage().toUnicode(ch));
    }
    while (line.endsWith(' '))
        line.chop(1);
    return makeResult(line);
}

QJsonObject McpToolHandler::handleReadRegion(const QJsonObject &args) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    int row = args.value("row").toInt(-1);
    int col = args.value("col").toInt(-1);
    int numRows = args.value("numRows").toInt(-1);
    int numCols = args.value("numCols").toInt(-1);

    auto *buf = widget->screenBuffer();
    if (!buf)
        return makeResult("Failed to access screen buffer.", true);
    if (row < 0 || col < 0 || numRows <= 0 || numCols <= 0)
        return makeResult("Invalid region parameters.", true);
    // Compared without adding, which could overflow for huge arguments
    if (numRows > buf->rows() - row || numCols > buf->cols() - col)
        return makeResult(QString("Region (%1,%2)+(%3,%4) exceeds screen bounds (%5x%6).")
            .arg(row).arg(col).arg(numRows).arg(numCols)
            .arg(buf->rows()).arg(buf->cols()), true);

    QString result;
    for (int r = row; r < row + numRows; ++r) {
        QString line;
        for (int c = col; c < col + numCols; ++c) {
            uint8_t ch = buf->displayedCharacter(r, c);
            line += core::printableScreenCharacter(widget->codePage().toUnicode(ch));
        }
        while (line.endsWith(' '))
            line.chop(1);
        result += line + '\n';
    }
    return makeResult(result);
}

QJsonObject McpToolHandler::handleScreenshot(const QJsonObject &args) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    QString path = args.value("path").toString();
    if (path.isEmpty())
        return makeResult("Missing required parameter: path", true);

    MCP_LOG(QString("Taking screenshot to: %1").arg(path));

    const QSize size = agent::terminalCaptureSize(args);
    if (!size.isValid())
        return makeResult("Width must be an integer from 320 to 7680 and height from 200 to 4320.", true);
    QImage image;
    const auto requestedTheme = args.value("theme");
    if (requestedTheme.isUndefined()) {
        image = widget->compositeScreenImage(size);
    } else {
        const QString id = requestedTheme.toString();
        if (id.trimmed().isEmpty())
            return makeResult("Parameter theme must be a non-empty ID. Call list_themes for available IDs.", true);
        auto theme = ui::themes::TerminalThemeManager::instance().resolvedTheme(id);
        if (theme.id.isEmpty())
            return makeResult(QString("Unknown theme ID '%1'. Call list_themes for available IDs.").arg(id), true);
        const ui::widgets::TerminalCaptureStyle style(widget->addCaptureOverrides(std::move(theme)));
        image = widget->compositeScreenImage(size, style);
    }
    if (image.isNull()) {
        MCP_ERROR("Screenshot capture returned a null image");
        return makeResult("Failed to capture screenshot.", true);
    }

    QFileInfo fi(path);
    QStringList missing;
    for (QFileInfo parent(fi.absolutePath()); !parent.exists(); parent.setFile(parent.absolutePath())) {
        if (parent.absoluteFilePath() == parent.absolutePath())
            return makeResult(QString("Could not locate a directory for screenshot '%1'.").arg(path), true);
        missing.prepend(parent.absoluteFilePath());
    }
    QStringList created;
    auto removeEmptyDirectories = qScopeGuard([&created] {
        for (auto it = created.crbegin(); it != created.crend(); ++it)
            QDir().rmdir(*it);
    });
    for (const auto &directory : std::as_const(missing)) {
        if (QDir().mkdir(directory))
            created.append(directory);
        else if (!QFileInfo(directory).isDir())
            return makeResult(QString("Could not create screenshot directory '%1'.").arg(directory), true);
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return makeResult(QString("Could not save screenshot '%1': %2").arg(path, file.errorString()), true);
    if (!image.save(&file, "PNG"))
        return makeResult(QString("Could not encode screenshot '%1': %2").arg(path, file.errorString()), true);
    if (!file.flush() || !file.commit())
        return makeResult(QString("Could not save screenshot '%1': %2").arg(path, file.errorString()), true);

    removeEmptyDirectories.dismiss();
    MCP_LOG(QString("Screenshot saved: %1 (%2x%3)")
                .arg(fi.absoluteFilePath()).arg(image.width()).arg(image.height()));
    return makeResult("Screenshot saved: " + fi.absoluteFilePath());
}

// ---------------------------------------------------------------------------
// Filesystem tools (no GUI thread needed)
// ---------------------------------------------------------------------------

QJsonObject McpToolHandler::handleListFiles(const QJsonObject &args) {
    QString path = args.value("path").toString();
    if (path.isEmpty()) path = ".";

    QDir dir(path);
    if (!dir.exists())
        return makeResult("Directory does not exist: " + path, true);

    const QFileInfoList entries = dir.entryInfoList(
        QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot,
        QDir::Name | QDir::DirsFirst);

    // QDir returns the same empty list for access errors and for no matches.
    if (entries.isEmpty()) {
        if (QFileInfo(dir.absolutePath()).isNativePath()) {
            std::error_code error;
            (void)std::filesystem::directory_iterator(dir.filesystemAbsolutePath(), error);
            if (error)
                return makeResult(QString("Could not read directory '%1': %2")
                                      .arg(path, QString::fromLocal8Bit(error.message().c_str())), true);
        } else if (!dir.isReadable()) {
            return makeResult(QString("Could not read directory '%1'.").arg(path), true);
        }
    }

    QStringList lines;
    for (const QFileInfo &fi : entries) {
        QString type = fi.isDir() ? "[DIR] " : "      ";
        QString size = fi.isFile() ? QString::number(fi.size()) : "-";
        lines << QString("%1 %2  %3").arg(type, -6).arg(size, 10).arg(fi.fileName());
    }
    return makeResult(lines.isEmpty() ? "(empty directory)" : lines.join('\n'));
}

QJsonObject McpToolHandler::handleReadFile(const QJsonObject &args) {
    const QString path = args.value("path").toString();
    if (path.isEmpty())
        return makeResult("No file path provided.", true);
    const QJsonValue encoding = args.value("encoding");
    if (!encoding.isUndefined() && !encoding.isString())
        return makeResult("File encoding must be a string.", true);
    QString error;
    const auto text = core::readToolTextFile(path, encoding.toString(), error);
    return text ? makeResult(*text) : makeResult(error, true);
}

// ---------------------------------------------------------------------------
// Diagnostics tools
// ---------------------------------------------------------------------------

QJsonObject McpToolHandler::handleSetDebugLogging(const QJsonObject &args) {
    const QJsonValue enabled = args.value("enabled");
    if (!enabled.isBool())
        return makeResult("Missing or invalid parameter: enabled (expected true or false)", true);

    auto *log = logger::Logger::instance();
    log->setDebugLogging(enabled.toBool());
    if (!log->isDebugLogging())
        return makeResult("Debug logging disabled.");
    const QString path = log->logFilePath();
    return makeResult(QString("Debug logging enabled. Log file: %1")
                          .arg(path.isEmpty() ? QStringLiteral("none (could not be opened)") : path));
}

QJsonObject McpToolHandler::handleGetLogs(const QJsonObject &args) {
    const QJsonValue maxLinesValue = args.value("max_lines");
    int maxLines = 1000;
    if (!maxLinesValue.isUndefined()) {
        const double number = maxLinesValue.toDouble(-1);
        if (!maxLinesValue.isDouble() || std::trunc(number) != number || number < 0)
            return makeResult("Invalid parameter: max_lines (expected a non-negative integer)", true);
        maxLines = number > INT_MAX ? INT_MAX : static_cast<int>(number);
    }
    const QString filter = args.value("filter").toString();

    auto *log = logger::Logger::instance();
    QStringList lines = log->recentLogs();
    if (!filter.isEmpty())
        lines = lines.filter(filter, Qt::CaseInsensitive);
    if (maxLines > 0 && lines.size() > maxLines)
        lines = lines.mid(lines.size() - maxLines);

    QString text = log->diagnosticHeader();
    if (lines.isEmpty())
        text += filter.isEmpty() ? "(no log lines)" : "(no log lines match the filter)";
    else
        text += lines.join('\n');
    return makeResult(text);
}

QJsonObject McpToolHandler::handleWriteFile(const QJsonObject &args) {
    QString path = args.value("path").toString();
    if (path.isEmpty())
        return makeResult("No file path provided.", true);
    if (!args.value("content").isString())
        return makeResult("Missing required parameter: content", true);
    const QString content = args.value("content").toString();

    QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());

    // Stage a verbatim replacement in the same directory before publishing it.
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return makeResult("Failed to write file: " + file.errorString(), true);

    const QByteArray payload = content.toUtf8();
    const qint64 written = file.write(payload);
    if (written != payload.size()) {
        return makeResult(QString("Failed to write file (wrote %1 of %2 bytes): %3")
                              .arg(written).arg(payload.size()).arg(file.errorString()),
                          true);
    }
    if (!file.flush() || file.error() != QFileDevice::NoError)
        return makeResult("Failed to flush file: " + file.errorString(), true);
    if (!file.commit())
        return makeResult("Failed to commit file: " + file.errorString(), true);
    return makeResult("File written successfully: " + path);
}

// ---------------------------------------------------------------------------
// Script tools (require GUI thread for script execution)
// ---------------------------------------------------------------------------

QJsonObject McpToolHandler::handleRunScript(const QJsonObject &args, const Request &request) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    QString script = args.value("script").toString();
    if (script.isEmpty())
        return makeResult("No script provided.", true);

    MCP_LOG(QString("Running script (%1 chars) on session %2")
                .arg(script.length()).arg(args.value("session_id").toString()));

    const QString sessionId = args.value("session_id").toString();
    m_busySessions.insert(sessionId, BusyOperation::Script);
    auto *runner = new agent::AgentScriptRunner(widget, this);
    auto *timer = new QTimer(runner);
    timer->setSingleShot(true);
    timer->setTimerType(Qt::PreciseTimer);
    QElapsedTimer clock;
    clock.start();
    const auto expire = [runner, clock] {
        runner->stop(QStringLiteral("Script execution timed out after %1 seconds, including scheduled waits.")
                         .arg(clock.elapsed() / 1000));
    };
    connect(runner, &agent::AgentScriptRunner::delayScheduled, timer,
            [timer, clock, expire, budget = ScriptTimeoutBudget{}](int milliseconds) mutable {
        const int remaining = budget.schedule(milliseconds, clock.elapsed());
        if (remaining > 0)
            timer->start(remaining);
        else
            expire();
    });
    const QPointer<QObject> lifetime(request.lifetime);
    connect(runner, &agent::AgentScriptRunner::finished, this,
            [this, runner, timer, sessionId, lifetime, finish = request.finish](
                bool success, const QString &output) {
        timer->stop();
        m_busySessions.remove(sessionId);
        runner->deleteLater();
        MCP_LOG(QString("Script finished: %1").arg(success ? "OK" : "FAILED"));
        const auto result = makeResult(output.isEmpty() ? "(script completed)" : output, !success);
        QMetaObject::invokeMethod(this, [lifetime, finish, result] {
            if (lifetime)
                finish(result);
        }, Qt::QueuedConnection);
    }, Qt::SingleShotConnection);
    connect(timer, &QTimer::timeout, runner, expire);
    connect(request.cancellation, &McpRequestCancellation::cancelled, runner, [runner] {
        runner->stop(QStringLiteral("Script execution cancelled."));
    });
    const auto stopForClosedTab = [runner] {
        runner->stop(QStringLiteral("Terminal session was closed during script execution."));
    };
    connect(m_registry, &McpSessionRegistry::sessionRemoved, runner,
            [sessionId, stopForClosedTab](const QString &removed) {
        if (removed == sessionId)
            stopForClosedTab();
    });
    connect(widget, &QObject::destroyed, runner, stopForClosedTab);
    timer->start(ScriptTimeoutBudget::graceMs);
    runner->runScript(script);
    return {};
}

static QString keyToScriptLine(const QString &key);

QJsonObject McpToolHandler::handleSendKeys(const QJsonObject &args, const Request &request) {
    // Validate session_id first
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    const auto escapeQuotes = args.value("escape_quotes");
    if (!escapeQuotes.isUndefined() && !escapeQuotes.isBool())
        return makeResult("escape_quotes must be a boolean.", true);
    const auto items = agent::sendKeyItems(args.value("keys").toString(), escapeQuotes.toBool());
    if (!items)
        return makeResult("Unterminated quoted text in keys.", true);
    if (items->isEmpty())
        return makeResult("No keys provided.", true);

    QStringList scriptLines;
    const QString firstKey = items->first().literalText ? QString() : items->first().value.toUpper();
    for (const auto &item : *items) {
        if (item.literalText) {
            scriptLines << QString("TYPE \"%1\"").arg(escapeInterpolatedScriptString(item.value));
        } else {
            const QString key = item.value.toUpper();
            if (!agent::validKeyNames().contains(key))
                return makeResult("Unknown key: " + key, true);
            scriptLines << keyToScriptLine(key);
        }
    }

    QString lockErr = lockedKeyboardError(widget->keyboardState(), firstKey);
    if (!lockErr.isEmpty())
        return makeResult(lockErr, true);

    // Build args with session_id preserved
    QJsonObject scriptArgs;
    scriptArgs["script"] = scriptLines.join('\n');
    scriptArgs["session_id"] = args.value("session_id");
    return handleRunScript(scriptArgs, request);
}

/// Arrow keys that map to MOVE CURSOR instead of PRESS.
static const QSet<QString> &arrowKeyNames() {
    static const QSet<QString> keys = {"UP", "DOWN", "LEFT", "RIGHT"};
    return keys;
}

/// Convert a validated key name to a 5250script line.
static QString keyToScriptLine(const QString &key) {
    if (arrowKeyNames().contains(key))
        return QStringLiteral("MOVE CURSOR ") + key;
    return QStringLiteral("PRESS ") + key;
}

QJsonObject McpToolHandler::handlePressKey(const QJsonObject &args, const Request &request) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    QString key = args.value("key").toString().trimmed().toUpper();
    if (key.isEmpty())
        return makeResult("Missing required parameter: key", true);
    if (!agent::validKeyNames().contains(key))
        return makeResult("Unknown key: " + key + ". Valid keys: " +
                          QStringList(agent::validKeyNames().values()).join(", "), true);

    QString lockErr = lockedKeyboardError(widget->keyboardState(), key);
    if (!lockErr.isEmpty())
        return makeResult(lockErr, true);

    QJsonObject scriptArgs;
    scriptArgs["script"] = keyToScriptLine(key);
    scriptArgs["session_id"] = args.value("session_id");
    return handleRunScript(scriptArgs, request);
}

QJsonObject McpToolHandler::handlePressKeys(const QJsonObject &args, const Request &request) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    QJsonArray keysArray = args.value("keys").toArray();
    if (keysArray.isEmpty())
        return makeResult("Missing or empty required parameter: keys", true);

    QStringList scriptLines;
    for (const QJsonValue &v : keysArray) {
        QString key = v.toString().trimmed().toUpper();
        if (key.isEmpty())
            return makeResult("Empty key name in array.", true);
        if (!agent::validKeyNames().contains(key))
            return makeResult("Unknown key: " + key + ". Valid keys: " +
                              QStringList(agent::validKeyNames().values()).join(", "), true);
        scriptLines << keyToScriptLine(key);
    }

    QString lockErr = lockedKeyboardError(widget->keyboardState(),
                                          keysArray.first().toString().trimmed().toUpper());
    if (!lockErr.isEmpty())
        return makeResult(lockErr, true);

    QJsonObject scriptArgs;
    scriptArgs["script"] = scriptLines.join('\n');
    scriptArgs["session_id"] = args.value("session_id");
    return handleRunScript(scriptArgs, request);
}

QJsonObject McpToolHandler::handleTypeText(const QJsonObject &args, const Request &request) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    QString text = args.value("text").toString();
    if (text.isEmpty())
        return makeResult("Missing required parameter: text", true);

    QString lockErr = lockedKeyboardError(widget->keyboardState(), QString());
    if (!lockErr.isEmpty())
        return makeResult(lockErr, true);

    const auto &codePage = widget->codePage();
    for (const QChar character : text) {
        if (character.category() != QChar::Other_Control && !codePage.canEncodeGraphic(character))
            return makeResult(QString("Text contains a character that cannot be represented in code page %1.")
                                  .arg(static_cast<int>(codePage.id())), true);
    }

    // Escape for the 5250script TYPE command (quotes, backslashes, newlines)
    QString safeText = escapeInterpolatedScriptString(text);

    QJsonObject scriptArgs;
    scriptArgs["script"] = QString("TYPE \"%1\"").arg(safeText);
    scriptArgs["session_id"] = args.value("session_id");
    return handleRunScript(scriptArgs, request);
}

QJsonObject McpToolHandler::handleSetCursorPosition(const QJsonObject &args, const Request &request) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    int row = args.value("row").toInt(-1);
    int col = args.value("col").toInt(-1);

    auto *buf = widget->screenBuffer();
    if (!buf)
        return makeResult("Failed to access screen buffer.", true);
    if (row < 0 || row >= buf->rows() || col < 0 || col >= buf->cols())
        return makeResult(QString("Position (%1, %2) out of bounds (screen is %3x%4).")
            .arg(row).arg(col).arg(buf->rows()).arg(buf->cols()), true);

    // MOVE CURSOR AT uses 1-based coordinates in 5250script
    QJsonObject scriptArgs;
    scriptArgs["script"] = QString("MOVE CURSOR AT (%1,%2)").arg(row + 1).arg(col + 1);
    scriptArgs["session_id"] = args.value("session_id");
    return handleRunScript(scriptArgs, request);
}

QJsonObject McpToolHandler::handleMoveCursor(const QJsonObject &args, const Request &request) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    const auto rowsArg = agent::integerToolArgument(args.value("rows"), 0);
    const auto colsArg = agent::integerToolArgument(args.value("cols"), 0);
    if (!rowsArg || !colsArg)
        return makeResult(QStringLiteral("%1 must be an integer.").arg(rowsArg ? "cols" : "rows"), true);

    const int rows = *rowsArg;
    const int cols = *colsArg;
    if (rows == 0 && cols == 0)
        return makeResult("No movement specified.", true);
    // One script line is built per row and column moved: bound the counts by
    // the screen (compared without negating, so INT_MIN cannot overflow)
    const auto *buf = widget->screenBuffer();
    const int maxRows = buf ? buf->rows() - 1 : 26;
    // Left and right wrap from row to row, so a column count can usefully
    // reach every cell; up and down stop at the edge
    const int maxCols = buf ? buf->rows() * buf->cols() - 1 : 27 * 132 - 1;
    if (rows < -maxRows || rows > maxRows || cols < -maxCols || cols > maxCols)
        return makeResult(QString("Movement out of range: rows must be within +/-%1 and cols "
                                  "within +/-%2 on this screen.").arg(maxRows).arg(maxCols), true);

    QStringList scriptLines;
    if (rows > 0) {
        for (int i = 0; i < rows; ++i)
            scriptLines << "MOVE CURSOR DOWN";
    } else if (rows < 0) {
        for (int i = 0; i < -rows; ++i)
            scriptLines << "MOVE CURSOR UP";
    }
    if (cols > 0) {
        for (int i = 0; i < cols; ++i)
            scriptLines << "MOVE CURSOR RIGHT";
    } else if (cols < 0) {
        for (int i = 0; i < -cols; ++i)
            scriptLines << "MOVE CURSOR LEFT";
    }

    QJsonObject scriptArgs;
    scriptArgs["script"] = scriptLines.join('\n');
    scriptArgs["session_id"] = args.value("session_id");
    return handleRunScript(scriptArgs, request);
}

QJsonObject McpToolHandler::handleWaitForText(const QJsonObject &args, const Request &request) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    QString text = args.value("text").toString();
    if (text.isEmpty())
        return makeResult("Missing required parameter: text", true);

    const int timeout = agent::waitForTextTimeout(args.value("timeout"));
    if (timeout < 0)
        return makeResult(agent::waitForTextTimeoutError(), true);

    // Escape for 5250script (quotes, backslashes, newlines). EXPECT TEXT
    // matches its literal verbatim, but the ABORT message is interpolated.
    QString safeText = escapeScriptString(text);
    QString safeMessage = escapeInterpolatedScriptString(text);

    QString script = QString(
        "GLOBAL EXPECT_TIMEOUT %1\n"
        "EXPECT TEXT \"%2\"\n"
        "IF $EXPECT_RESULT == \"TIMEOUT\" THEN\n"
        "    ABORT \"Timed out waiting for text: %3\"\n"
        "ENDIF\n"
    ).arg(timeout).arg(safeText, safeMessage);

    QJsonObject scriptArgs;
    scriptArgs["script"] = script;
    scriptArgs["session_id"] = args.value("session_id");
    return handleRunScript(scriptArgs, request);
}

QJsonObject McpToolHandler::handleClearInputs(const QJsonObject &args, const Request &request) {
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    QString lockErr = lockedKeyboardError(widget->keyboardState(), "ERASEINPUT");
    if (!lockErr.isEmpty())
        return makeResult(lockErr, true);

    QJsonObject scriptArgs;
    scriptArgs["script"] = QStringLiteral("PRESS ERASEINPUT");
    scriptArgs["session_id"] = args.value("session_id");
    return handleRunScript(scriptArgs, request);
}

QJsonObject McpToolHandler::handleLogin(const QJsonObject &args, const Request &request) {
    // Validate session_id first
    QJsonObject err;
    auto *widget = resolveSession(args, err);
    if (!widget) return err;

    // A session opened from a saved session signs on with its saved
    // credentials when the client names no other user and no password.
    QString username = args.value("username").toString();
    auto saved = m_savedCredentials.constFind(args.value("session_id").toString());
    bool useSaved = saved != m_savedCredentials.constEnd() && !args.contains("password")
        && (username.isEmpty() || username.compare(saved->username, Qt::CaseInsensitive) == 0);
    if (useSaved)
        username = saved->username;
    if (username.isEmpty())
        return makeResult("No username provided.", true);

    // Without a password argument, ask the user in the GUI so the password
    // never passes through the MCP client.
    QString password;
    if (useSaved) {
        password = saved->password;
    } else if (args.contains("password")) {
        password = args.value("password").toString();
    } else {
        if (!m_passwordPrompt)
            return makeResult(m_headless ? "Headless login needs a password or saved credentials."
                                         : "No password provided and no password prompt is available.", true);
        QString sessionId = args.value("session_id").toString();
        QPointer<ui::widgets::Q5250ScreenWidget> widgetGuard = widget;
        // The prompt runs a nested event loop: reject other calls to this
        // session until the user answers.
        McpRequestCancellation promptCancellation;
        connect(request.cancellation, &McpRequestCancellation::cancelled,
                &promptCancellation, &McpRequestCancellation::cancel);
        connect(m_registry, &McpSessionRegistry::sessionRemoved, &promptCancellation,
                [sessionId, &promptCancellation](const QString &removed) {
            if (removed == sessionId)
                promptCancellation.cancel();
        });
        m_busySessions.insert(sessionId, BusyOperation::PasswordPrompt);
        bool answered = m_passwordPrompt(sessionId, m_registry->session(sessionId).hostname,
                                         username, &password, &promptCancellation);
        m_busySessions.remove(sessionId);
        if (widgetGuard.isNull() || !m_registry->hasSession(sessionId))
            return makeResult("Terminal session was closed while waiting for the password.", true);
        if (!answered || promptCancellation.isCancelled())
            return makeResult("Sign-on cancelled: the user did not enter a password.", true);
    }

    // Escape credentials for 5250script to prevent script injection
    // (quotes, backslashes, and newlines — a newline would otherwise inject
    // new script statements, a trailing backslash would unterminate the
    // string literal).
    QString safeUser = escapeInterpolatedScriptString(username);
    QString safePass = escapeInterpolatedScriptString(password);

    // Login script with auto-signoff and display program messages handling.
    // Sets $SESSION_USERNAME and $SESSION_PASSWORD then calls the login flow.
    QString script = QString(
        "GLOBAL EXPECT_TIMEOUT 30000\n"
        "\n"
        "DEF login($username, $password)\n"
        "    EXPECT TEXT \"Sign On\" AT ROW 1\n"
        "    IF $EXPECT_RESULT == \"TIMEOUT\" THEN\n"
        "        LOG \"Timed out waiting for Sign On screen\"\n"
        "        ABORT \"Sign On screen not found\"\n"
        "    ENDIF\n"
        "    EXPECT KEYBOARD UNLOCKED\n"
        "    IF $EXPECT_RESULT == \"TIMEOUT\" THEN\n"
        "        ABORT \"Keyboard not ready on Sign On screen\"\n"
        "    ENDIF\n"
        "    EXTRACT $title LINE 1\n"
        "    IF $title CONTAINS \"Attempt to Recover Interactive Job\" THEN\n"
        "        autosignoff($username, $password)\n"
        "    ENDIF\n"
        "    EXTRACT $sign_on_title LINE 1\n"
        "    MOVE CURSOR AT (1,1)\n"
        "    MOVE CURSOR AT NEXT INPUTFIELD\n"
        "    TYPE \"$username\"\n"
        "    MOVE CURSOR AT NEXT INPUTFIELD\n"
        "    TYPE \"$password\"\n"
        "    PRESS ENTER\n"
        "    display_program_messages()\n"
        "    EXTRACT $title LINE 1\n"
        "    IF $title CONTAINS \"Attempt to Recover Interactive Job\" THEN\n"
        "        ABORT \"Sign-on requires an interactive job recovery decision. Review the recovery screen.\"\n"
        "    ENDIF\n"
        "    IF $title == \"$sign_on_title\" THEN\n"
        "        ABORT \"Sign-on failed: the host stayed on the Sign On screen.\"\n"
        "    ENDIF\n"
        "ENDDEF\n"
        "\n"
        "DEF autosignoff($username, $password)\n"
        "    EXPECT KEYBOARD UNLOCKED\n"
        "    IF $EXPECT_RESULT == \"TIMEOUT\" THEN\n"
        "        ABORT \"Keyboard not ready on recovery screen\"\n"
        "    ENDIF\n"
        "    EXTRACT $title LINE 1\n"
        "    IF $title CONTAINS \"Attempt to Recover Interactive Job\" THEN\n"
        "        MOVE CURSOR AT (1,1)\n"
        "        MOVE CURSOR AT NEXT INPUTFIELD\n"
        "        TYPE \"90\"\n"
        "        PRESS ENTER\n"
        "        PRESS ENTER\n"
        "        login($username, $password)\n"
        "    ENDIF\n"
        "ENDDEF\n"
        "\n"
        "DEF display_program_messages()\n"
        "    EXPECT KEYBOARD UNLOCKED\n"
        "    IF $EXPECT_RESULT == \"TIMEOUT\" THEN\n"
        "        ABORT \"Keyboard not ready on program messages screen\"\n"
        "    ENDIF\n"
        "    EXTRACT $title LINE 1\n"
        "    IF $title CONTAINS \"Display Program Messages\" THEN\n"
        "        MOVE CURSOR AT (1,1)\n"
        "        MOVE CURSOR AT NEXT INPUTFIELD\n"
        "        PRESS ENTER\n"
        "    ENDIF\n"
        "ENDDEF\n"
        "\n"
        "login(\"%1\", \"%2\")\n"
    ).arg(safeUser, safePass);

    QJsonObject scriptArgs;
    scriptArgs["script"] = script;
    scriptArgs["session_id"] = args.value("session_id");
    return handleRunScript(scriptArgs, request);
}

} // namespace mcp
