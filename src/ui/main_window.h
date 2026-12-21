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

#include <optional>

#include "core/match_replace_engine.h"
#include "core/macro_recorder.h"
#include <5250script/script_executor.h>
#include "core/session_logger.h"
#include "core/video_recorder.h"
#include "core/screen_history.h"
#include "logger/logger.h"
#include "network/tn5250_qt/client/client.h"
#include "network/tn5250_qt/client/decoder_adapter.h"
#include "session/config.h"
#include "session/worker.h"
#include "ui/dialogs/connect_dialog.h"
#include "ui/rendering/tn5250_command_handler.h"
#include "ui/widgets/QVirtualKeyboardWidget/QVirtualKeyboardWidget.h"
#include <QtUiStyle/BaseFramelessWindow.h>
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250TerminalView.h"
#include "ui/widgets/QCRTOverlayWidget/QCRTOverlayWidget.h"
#include "mcp/McpServer.h"
#include "ui/widgets/QAgentPanelWidget/QAgentPanelWidget.h"
#include "ui/widgets/QConnectionStatusWidget/QConnectionStatusWidget.h"
#include "ui/widgets/QReplayControls.h"
#include <QAction>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMainWindow>
#include <QSplitter>
#include <QStatusBar>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QToolBar>
#include <QVBoxLayout>
#include <QWidgetAction>

namespace qt_ui_style {
class BaseFramelessDialog;
}

#ifdef Q_OS_MACOS
// macOS supplies window movement, resizing, full-screen behavior and the
// traffic-light controls.  Use the native frame there while retaining the
// project's custom frameless chrome on the other desktop platforms.
class MainWindowBase : public QMainWindow {
  public:
    explicit MainWindowBase(QWidget *parent = nullptr)
        : QMainWindow(parent), m_content(new QWidget(this)),
          m_contentLayout(new QVBoxLayout(m_content)) {
        m_contentLayout->setContentsMargins(0, 0, 0, 0);
        m_contentLayout->setSpacing(0);
        setCentralWidget(m_content);
    }

    QVBoxLayout *contentLayout() const { return m_contentLayout; }

  private:
    QWidget *m_content;
    QVBoxLayout *m_contentLayout;
};
#else
using MainWindowBase = qt_ui_style::BaseFramelessWindow;
#endif

class MainWindow : public MainWindowBase {
    Q_OBJECT

  public:
    MainWindow(QWidget *parent = nullptr, bool headless = false);
    ~MainWindow();

    QString startHeadlessMcp(quint16 port);
    QByteArray mcpBearerToken() const;

    // Auto-connect on startup
    void autoConnect(const session::SessionConfig &config);

    // Opens a replay tab for a pcap/pcapng capture file (also used by the
    // --replay-pcap command line option).
    void startPcapReplay(const QString &path);

  protected:
    bool eventFilter(QObject *obj, QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

  private slots:
    void onConnect();
    void onDisconnect();
    void onReplayPcap();
    void onRenderPcapVideo();
    void onConnectRequested(const session::SessionConfig &config);
    void onLogMessage(logger::LogLevel level, const QString &message);
    void onCurrentTabChanged(int index);
    void onTabMoved(int from, int to);
    void onCloseTabRequested(int index);
    void onRenameTabRequested(int index);
    void onEditSavedSessions();
    void onAbout();
    void onTakeScreenshot();
    void onPrintScreen();
    void onNewPrinterSession();
    void onOpenConsole();
    void onBrowseSpool();
    void onTransferSpreadsheet();
    void onToggleCursorRules();
    void onToggleLinks();
    void onScanBarcode();
    void onToggleFieldProtection();
    void onToggleInputFields();
    void onToggleCellGrid();
    void onGddmCanvasOpacityChanged(int percent);
    void onReconnect();
    void onDuplicateSession();
    void onSaveSession();
    void onSaveSessionAs();
    void onToggleFullscreen();
    void onEditCopy();
    void onEditPaste();
    void onEditSelectAll();
    void onToggleHotspots();
    void onRecordScript();
    void onStopExecution();
    void rebuildScriptsSubmenu();
    void onRunScript(const QString &path);
    void onEditScript(const QString &path);
    void onDeleteScript(const QString &path);
    void onNewScript();
    void onImportScript();
    void onOpenScriptsFolder();
    void onOpenScriptEditor();
    void setupScriptEditor();
    void onToggleSessionLogging();
    void onTogglePcapRecording();
    void onToggleVideoRecording();
    void onHistoryBack();
    void onHistoryForward();
    void onHistoryExit();
    void onExportHistory();
    void onImportHistory();
    void updateEmptyState();
    void onQuickOpenChanged(const QString &sessionName);
    void rebuildQuickOpenMenu();
    void fillSessionsCombo(QComboBox *combo, const QString &placeholder);
    void onSavedSessionChosen(QAction *action);
    void onOpenSettings();
    void onToggleAgentPanel();
    void onMcpToggleEnabled();
    void onMcpShowLogs();
    void onViewSessionLogs();
    void onViewApplicationLog();
    void onToggleDebugLogging();
    void onSaveDiagnosticLog();
    void onShowLogFolder();
    void onCopySessionGuid();
    void onToggleMatchReplace();
    void onEditMatchReplacePatterns();
    void rebuildQuickThemeMenu();
    void onQuickThemeChosen(QAction *action);
    void onToggleVirtualKeyboard();
    void onEditKeyboardMapping();
    void onVirtualKeyboardAction(core::MappedAction action);
    void onVirtualKeyboardCharacter(QChar ch);
    void onVirtualKeyboardRemap(core::MappedAction action);
    void rebindVirtualKeyboardPulse();

  private:
    void setupUI();
    void setupMenuBar();
    void setupKeypadBar(QMenu *viewMenu);
    void saveKeypadBarState() const;
    void updateKeypadActions();
    bool keypadAcceptsInput(core::MappedAction action) const;
    void setupStatusBar();
    void connectToServer(const session::SessionConfig &config,
                         const QString &mcpSessionId = QString());
    void choosePcap(const QString &title, bool renderVideo);
    void loadPcapReplay(const QString &path, bool chooseStream, bool renderVideo = false);
    void configurePcapVideo(const QString &path, QVector<core::pcap::ReplaySession> streams);
    void cancelPcapReplayLoad();
    void refreshAgentProviders();
    void setActiveSession(int index);
    void addTabCloseButton(int index, QWidget *page);
    void openContextMenuForTab(const QPoint &pos);

    struct SessionThemeOverrides {
        std::optional<ui::themes::TerminalTheme> fileTheme;
        QString filePath;
        QString userThemeId;
        QColor backgroundColor;
        // An empty value removes the base theme image. No value inherits it.
        std::optional<QByteArray> backgroundImage;
        QString imagePath;
        ui::themes::TerminalTheme::BackgroundImageLayout imageLayout = ui::themes::TerminalTheme::Stretch;
        std::optional<double> imageOpacity;
        std::optional<double> screenOpacity;
        std::optional<bool> crtEnabled;
        std::optional<double> scanlines;
        std::optional<double> glow;
        std::optional<double> curvature;
        std::optional<double> bloom;

        ui::themes::TerminalTheme apply(ui::themes::TerminalTheme base) const;
    };

    struct Session {
        QString guid;              // Unique identifier for this session
        QWidget *container;
        QWidget *terminalContainer = nullptr;
        QSplitter *splitter = nullptr;
        ui::widgets::QAgentPanelWidget *agentPanel = nullptr;
        QPointer<qt_ui_style::BaseFramelessWindow> detachedAgentWindow;
        ui::widgets::QReplayControls *replayControls = nullptr;
        ui::widgets::Q5250TerminalView *terminalView;
        ui::widgets::Q5250ScreenWidget *displayWidget;
        tn5250::client::DecoderAdapter *parser;
        QThread *thread;
        tn5250::session::Worker *worker;
        ui::widgets::QConnectionStatusWidget *connectionStatus;
        QLabel *coordinatesLabel;
        QLabel *kbdStateLabel;     // Keyboard lock/insert indicator
        QLabel *systemNameLabel;   // Detected system name
        QLabel *deviceNameLabel;
        QLabel *codePageLabel;
        QToolButton *tlsDetailsButton;
        bool pcapRecording = false;
        core::VideoRecorder *videoRecorder = nullptr;
        bool hostAvailable = false;
        bool reconnectPending = false;
        bool closing = false;
        bool confirmedSystemName = false;
        quint64 connectionGeneration = 0;
        quint64 presentationGeneration = 0;
        QLabel *historyLabel;      // Screen history position
        QLabel *macroLabel;        // Macro recording/playback indicator
        QWidget *statusBar;
        session::SessionConfig config{};
        // Device name as configured, before the per-host de-duplication
        // that gave this tab a unique one (config holds the one in use)
        QString requestedDeviceName;
        // The saved profile as it was when this tab last read or wrote it;
        // empty when the tab is not backed by a saved session
        QByteArray profileSnapshot;
        ui::rendering::TN5250CommandHandler *commandHandler;
        core::CommandRunner *commandRunner = nullptr;
        ui::widgets::QCRTOverlayWidget *crtOverlay;
        // Background image (painted in container's Paint event via event filter)
        SessionThemeOverrides themeOverrides;
        QImage bgImage;
        QColor terminalBackground;
        ui::themes::TerminalTheme::BackgroundImageLayout bgImageLayout =
            ui::themes::TerminalTheme::Stretch;
        double bgImageOpacity = 1.0;
        core::MacroRecorder *macroRecorder = nullptr;
        core::scripting::ScriptExecutor *scriptExecutor = nullptr;
        // Set while a startup script waits for the running script to finish
        QMetaObject::Connection startupScriptQueued;
        core::SessionLogger *sessionLogger = nullptr;
        core::MatchReplaceEngine *matchReplace = nullptr;
        bool mcpControlled = false;
        QString mcpSessionId;
        bool hasActivity = false;
        QByteArray lastScreenHash;
    };
    static void setAgentPanelVisible(Session *session, bool visible);
    Session *sessionForAgentPanel(ui::widgets::QAgentPanelWidget *panel) const;
    void detachAgentPanel(ui::widgets::QAgentPanelWidget *panel, bool detached);
    void showAgentPanelSession(ui::widgets::QAgentPanelWidget *panel);
    void updateDetachedAgentTitle(Session *session);
    quint64 m_agentTabBlink = 0;
    void adjustTerminalZoom(Session *session, int steps);
    // Checks or disables the per-session View/Scripts/Tools items
    void syncSessionActions(Session *s);
    static void updateOperatorStatus(Session *session);
    QJsonObject runPcapTool(Session *session, const QString &name, const QJsonObject &args);
    QJsonObject runVideoTool(Session *session, const QString &name, const QJsonObject &args);
    QImage renderVideoFrame(const Session *session, QSize size,
                            const ui::widgets::TerminalCaptureStyle &style);
    void updateRecordingIndicator(Session *session);
    void showRecordingError(const QString &title, const QString &path, const QString &error);
    void syncHistoryActions(const ui::widgets::Q5250ScreenWidget *display);
    void persistViewOption(session::SessionViewOption option, bool enabled);
    // The tab configuration as Session > Save writes it
    static session::SessionConfig savedConfig(const Session *s);
    // The saved profile of the tab's session as serialized JSON, or empty
    static QByteArray savedProfileJson(const Session *s);

    static void stopSessionThread(Session *session);
    void setMcpServerEnabled(bool enabled);
    void runStartupScript(Session *session);
    void scheduleStartupScript(Session *session);
    void applyThemeToSession(Session *session, const QString &themeId);
    void refreshSessionTheme(Session *session);
    void applyTerminalTheme(Session *session, const ui::themes::TerminalTheme &theme);
    ui::themes::TerminalTheme effectiveTerminalTheme(const Session *session) const;
    Session *sessionForDisplay(const ui::widgets::Q5250ScreenWidget *display) const;
    QJsonObject runSessionThemeTool(Session *session, const QString &name, const QJsonObject &args);
    // Match & Replace: set up the tab's engine from its config, and write
    // the tab's rules and toggle back to its saved profile
    void applySavedMatchReplace(Session *session);
    void persistMatchReplace(Session *session);

    // Write the tab's theme to its saved profile, keeping the snapshot
    // current when it was (no Save warning for this tab's own write)
    void persistThemeChoice(Session *session);
    // The same, with the snapshot state read by the caller before any write
    void persistThemeChoice(Session *session, bool snapshotCurrent);

    QTabWidget *m_tabWidget = nullptr;
    QVector<Session *> m_sessions;
    int m_activeIndex;
    QWidget *m_emptyPlaceholder;
    QMenu *m_quickOpenMenu;
    QMenu *m_quickThemeMenu;
    QComboBox *m_emptyOpenCombo;

    // Convenience pointers to the active session
    ui::widgets::Q5250ScreenWidget *m_displayWidget;
    tn5250::client::DecoderAdapter *m_parser;
    session::SessionConfig m_currentSession;
    QPointer<QThread> m_replayReader;
    QPointer<QDialog> m_replayDialog;
    // Set by onReconnect() when the session's startup script must not run
    // for the tab it is about to open; consumed by connectToServer().
    bool m_skipStartupScriptOnce = false;
    // A tab reopened from another tab (Reconnect, Duplicate) inherits its
    // profile snapshot instead of reading the profile afresh
    std::optional<QByteArray> m_inheritProfileSnapshotOnce;
    // Set by onReconnect(): the tab it closes is reopened in its place, with
    // its label and its running session log (#470); consumed by
    // connectToServer()
    struct ReopenedTab {
        int index = -1;
        QString label;
        QString logPath; // empty when the log was not running
        core::SessionLogger::Verbosity logVerbosity = core::SessionLogger::ScreensAndKeys;
        QPointer<ui::widgets::QAgentPanelWidget> agentPanel;
        bool agentPanelVisible = false;
        QPointer<qt_ui_style::BaseFramelessWindow> detachedAgentWindow;
        bool readOnly = false;
        bool hotspots = false;
        bool cursorRules = false;
        bool fieldProtection = false;
        bool inputFields = false;
        bool cellGrid = false;
        std::optional<core::ScreenHistory> history;
    };
    std::optional<ReopenedTab> m_reopenTabOnce;
    // The MCP tab onReconnect() is closing to reopen under the same id: the
    // MCP client keeps its session. Only that tab, so no other close skips
    // its notice
    const Session *m_closingForReconnect = nullptr;

    // UI elements
    QAction *m_disconnectAction;
    QAction *m_exitAction;
    QAction *m_reconnectAction;
    QAction *m_duplicateAction;
    QAction *m_saveSessionAction;
    QAction *m_saveSessionAsAction;
    QAction *m_copyGuidAction;
    QAction *m_sessionLogsAction;
    QAction *m_debugLoggingAction;
    QAction *m_fullscreenAction;
    QAction *m_hotspotsAction;
    QAction *m_terminalZoomInAction = nullptr;
    QAction *m_terminalZoomOutAction = nullptr;
    QAction *m_terminalZoomResetAction = nullptr;
    QAction *m_scriptRecordAction;
    QAction *m_scriptStopAction;
    QMenu *m_scriptsSubmenu;
    QAction *m_sessionLoggingAction;
    QAction *m_pcapRecordingAction = nullptr;
    QAction *m_videoRecordingAction = nullptr;
    QAction *m_cursorRulesAction;
    QAction *m_linksAction = nullptr;
    QAction *m_scanBarcodeAction = nullptr;
    QAction *m_showFieldProtectionAction;
    QAction *m_showInputFieldsAction;
    QAction *m_showCellGridAction;
    QAction *m_agentPanelAction;
    QAction *m_historyBackAction = nullptr;
    QAction *m_historyForwardAction = nullptr;
    QAction *m_historyExitAction = nullptr;
    QAction *m_printScreenAction = nullptr;
    QAction *m_historyExportAction = nullptr;
    QAction *m_historyImportAction = nullptr;
    QToolBar *m_keypadBar = nullptr;
    QList<QPair<core::MappedAction, QAction *>> m_keypadActions;
    QAction *m_mcpEnableAction;
    QAction *m_mcpReadOnlyAction;
    QAction *m_matchReplaceEnableAction;
    QAction *m_virtualKeyboardAction = nullptr;
    qt_ui_style::BaseFramelessDialog *m_virtualKeyboardWindow = nullptr;
    ui::widgets::QVirtualKeyboardWidget *m_virtualKeyboard = nullptr;
    QMetaObject::Connection m_virtualKeyboardPulseConnection;
    QLabel *m_cursorCoordinates; // Cursor position display (row/col)
    ui::widgets::QConnectionStatusWidget *m_globalConnectionStatus; // Global bottom-bar status

    bool m_connected;
    qreal m_gddmCanvasOpacity = 1.0;
    mcp::McpServer *m_mcpServer = nullptr;
    const bool m_headless;
    QTimer m_resizeLogTimer;            // Debounce resize logging

    void updateCursorCoordinates();     // Update cursor position display
    void updateCursorCoordinatesFont(); // Update cursor coordinates font to match
                                        // screen
};
