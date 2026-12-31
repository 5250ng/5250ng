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

#include "session/config.h"
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <functional>

namespace ui::widgets { class Q5250ScreenWidget; }

namespace mcp {

class McpSessionRegistry;
struct McpSessionInfo;

class McpRequestCancellation : public QObject {
    Q_OBJECT
  public:
    bool isCancelled() const { return m_cancelled; }
    void cancel() {
        if (m_cancelled)
            return;
        m_cancelled = true;
        emit cancelled();
    }

  signals:
    void cancelled();

  private:
    bool m_cancelled = false;
};

/// Executes MCP tool calls, accessing terminal sessions and the filesystem.
class McpToolHandler : public QObject {
    Q_OBJECT
  public:
    explicit McpToolHandler(McpSessionRegistry *registry, QObject *parent = nullptr);

    /// Returns MCP-formatted tool list for tools/list response.
    QJsonArray listTools() const;

    /// True when `name` is one of the tools listTools() advertises.
    bool hasTool(const QString &name) const;

    /// Why tools/call cannot run `name`: unknown, or a tool that was
    /// removed or is not offered over MCP.
    static QString unknownToolMessage(const QString &name);

    using DeferredResult = std::function<void(const QJsonObject &)>;
    struct Request {
        QObject *lifetime;
        McpRequestCancellation *cancellation;
        DeferredResult finish;
    };
    /// Execute a tool. An empty object means the result will arrive via request.finish.
    QJsonObject callTool(const QString &name, const QJsonObject &arguments,
                         const Request &request);
    /// Execute a tool from an in-process caller that needs its result directly.
    QJsonObject callTool(const QString &name, const QJsonObject &arguments);

    QJsonObject makeResult(const QString &text, bool isError = false) const;

    /// Called by McpServer when MainWindow has created the session tab.
    void openSession(const QString &sessionId, const session::SessionConfig &config, bool reuseCredentials);
    void setHeadless(bool enabled) { m_headless = enabled; }

    void onSessionCreated(const QString &sessionId,
                          ui::widgets::Q5250ScreenWidget *widget);

    /// Asks the user for the password used by login when the MCP client
    /// omits it. Returns false if the user cancelled or did not answer in
    /// time; the password itself never leaves the GUI process.
    using PasswordPrompt = std::function<bool(const QString &sessionId,
                                              const QString &hostname,
                                              const QString &username,
                                              QString *password,
                                              McpRequestCancellation *cancellation)>;
    void setPasswordPrompt(PasswordPrompt prompt) { m_passwordPrompt = std::move(prompt); }

    using PcapVideoHandler = std::function<QJsonObject(const QJsonObject &, const Request &)>;
    void setPcapVideoHandler(PcapVideoHandler handler) { m_pcapVideoHandler = std::move(handler); }

    using SessionThemeHandler = std::function<QJsonObject(
        ui::widgets::Q5250ScreenWidget *, const QString &, const QJsonObject &)>;
    void setSessionThemeHandler(SessionThemeHandler handler) { m_sessionThemeHandler = std::move(handler); }

    /// Returns the user's saved sessions. Defaults to session::SessionManager;
    /// tests replace it. Only sessions with mcpAllowed() are ever exposed.
    using SavedSessionsProvider = std::function<QList<session::SessionConfig>()>;
    void setSavedSessionsProvider(SavedSessionsProvider provider) {
        m_savedSessionsProvider = std::move(provider);
    }

  signals:
    void createSessionRequested(const QString &sessionId, const session::SessionConfig &config);
    void closeSessionRequested(const QString &sessionId);

  private:
    /// Look up session widget. Returns nullptr and sets error result if invalid.
    ui::widgets::Q5250ScreenWidget *resolveSession(const QJsonObject &args,
                                                    QJsonObject &errorResult);

    // Session lifecycle tools
    QJsonObject handleCreateSession(const QJsonObject &args, const Request &request);
    QJsonObject createSessionResult(const QString &sessionId, const McpSessionInfo &info,
                                    bool waitRequested, bool expired, bool waitForDisplay = false) const;
    QJsonObject handleCloseSession(const QJsonObject &args);
    QJsonObject handleListSessions();
    QJsonObject handleListSavedSessions();

    /// Saved sessions the user allowed MCP clients to open.
    QList<session::SessionConfig> mcpAllowedSavedSessions() const;

    QJsonObject makeJsonResult(const QJsonObject &object) const;
    QJsonObject handleThemeImport(const QJsonObject &args);
    QJsonObject handleThemeExport(const QJsonObject &args);
    QJsonObject handleRenderPcapVideo(const QJsonObject &args, const Request &request);
    QJsonObject handleGetTheme(const QJsonObject &args);
    QJsonObject handleThemeMutation(const QString &tool, const QJsonObject &args);
    QJsonObject handleListThemes(const QJsonObject &args);
    QJsonObject sessionThemeResult(const QString &tool, const QJsonObject &args);

    // Screen tools (session-aware)
    QJsonObject handleReadScreen(const QJsonObject &args);
    QJsonObject handleReadLine(const QJsonObject &args);
    QJsonObject handleReadRegion(const QJsonObject &args);
    QJsonObject handleGetCursorPosition(const QJsonObject &args);
    QJsonObject handleGetScreenSize(const QJsonObject &args);
    QJsonObject handleGetFieldAt(const QJsonObject &args);
    QJsonObject handleFindText(const QJsonObject &args);
    QJsonObject handleScreenshot(const QJsonObject &args);
    QJsonObject handleWaitForDisplay(const QJsonObject &args, const Request &request);

    // Script tools (session-aware)
    QJsonObject handleSendKeys(const QJsonObject &args, const Request &request);
    QJsonObject handlePressKey(const QJsonObject &args, const Request &request);
    QJsonObject handlePressKeys(const QJsonObject &args, const Request &request);
    QJsonObject handleTypeText(const QJsonObject &args, const Request &request);
    QJsonObject handleSetCursorPosition(const QJsonObject &args, const Request &request);
    QJsonObject handleMoveCursor(const QJsonObject &args, const Request &request);
    QJsonObject handleWaitForText(const QJsonObject &args, const Request &request);
    QJsonObject handleRunScript(const QJsonObject &args, const Request &request);
    QJsonObject handleLogin(const QJsonObject &args, const Request &request);
    QJsonObject handleClearInputs(const QJsonObject &args, const Request &request);

    // Filesystem tools (session-independent)
    QJsonObject handleListFiles(const QJsonObject &args);
    QJsonObject handleReadFile(const QJsonObject &args);
    QJsonObject handleWriteFile(const QJsonObject &args);

    // Diagnostics tools (session-independent)
    QJsonObject handleSetDebugLogging(const QJsonObject &args);
    QJsonObject handleGetLogs(const QJsonObject &args);

    /// Read screen text from a specific widget (thread-safe).
    QString readScreenText(ui::widgets::Q5250ScreenWidget *widget);

    bool m_headless = false;
    McpSessionRegistry *m_registry;
    PasswordPrompt m_passwordPrompt;
    SavedSessionsProvider m_savedSessionsProvider;
    SessionThemeHandler m_sessionThemeHandler;
    PcapVideoHandler m_pcapVideoHandler;

    // Saved credentials of sessions opened with create_session profile,
    // keyed by session ID. Used by login; never returned to the client.
    struct SavedCredentials {
        QString username;
        QString password;
    };
    QHash<QString, SavedCredentials> m_savedCredentials;

    enum class BusyOperation { Create, PasswordPrompt, Script };
    QHash<QString, BusyOperation> m_busySessions;
};

} // namespace mcp
