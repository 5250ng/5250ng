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

#include "../main_window.h"
#include "logger/logger.h"
#include <QActionGroup>
#include <QComboBox>
#include <QCoreApplication>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QSizePolicy>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QWidget>
#include <Qt>

void MainWindow::setupMenuBar() {
#ifdef Q_OS_MACOS
    QMenuBar *bar = menuBar();
    bar->setNativeMenuBar(true);
#else
    QMenuBar *bar = titleBar()->menuBar();
#endif

    // File menu
    QMenu *fileMenu = bar->addMenu("&File");
    m_printScreenAction = fileMenu->addAction(tr("&Print Screen…"), this, &MainWindow::onPrintScreen);
    m_printScreenAction->setShortcut(QKeySequence::Print);
    fileMenu->addAction(tr("New Printer Session"), this, &MainWindow::onNewPrinterSession);
    fileMenu->addAction(tr("IBM i &Console…"), this, &MainWindow::onOpenConsole);
    fileMenu->addAction(tr("Browse IBM i S&pooled Files…"), this, &MainWindow::onBrowseSpool);
    fileMenu->addAction(tr("Transfer Db2 &Spreadsheet…"), this, &MainWindow::onTransferSpreadsheet);
    fileMenu->addSeparator();
    QAction *settingsAction =
        fileMenu->addAction("&Settings...", this, &MainWindow::onOpenSettings);
    settingsAction->setMenuRole(QAction::PreferencesRole);
    settingsAction->setShortcut(QKeySequence::Preferences);
    fileMenu->addSeparator();
    QMenu *mcpMenu = fileMenu->addMenu("&MCP Server");
    m_mcpEnableAction = mcpMenu->addAction("&Enabled", this, &MainWindow::onMcpToggleEnabled);
    m_mcpEnableAction->setCheckable(true);
    m_mcpEnableAction->setChecked(false); // Updated in MainWindow constructor after config load
    mcpMenu->addAction("Show &Logs...", this, &MainWindow::onMcpShowLogs);
    fileMenu->addSeparator();
    m_exitAction = fileMenu->addAction("E&xit", this, [this] {
        // Prompt for connected sessions and unsaved scripts before Qt closes
        // remaining windows. A declined close keeps the whole app open.
        if (close()) {
            QCoreApplication::quit();
        }
    });
    m_exitAction->setMenuRole(QAction::QuitRole);
    m_exitAction->setShortcut(QKeySequence::Quit);

    // Edit menu
    QMenu *editMenu = bar->addMenu("&Edit");
    QAction *copyAction =
        editMenu->addAction("&Copy", this, &MainWindow::onEditCopy);
    copyAction->setShortcut(QKeySequence::Copy);
    auto *copyScreen = editMenu->addAction(tr("Copy &Screen"), this, [this]() {
        if (m_displayWidget)
            m_displayWidget->copyScreen();
    });
    auto *copyTable = editMenu->addAction(tr("Copy as &Table"), this, [this]() {
        if (m_displayWidget)
            m_displayWidget->copyFieldsAsTable();
    });
    connect(editMenu, &QMenu::aboutToShow, this, [this, copyScreen, copyTable]() {
        copyScreen->setEnabled(m_displayWidget != nullptr);
        copyTable->setEnabled(m_displayWidget && !m_displayWidget->isViewingHistory()
                              && !m_displayWidget->screenBuffer()->fields().isEmpty());
    });
    QAction *pasteAction =
        editMenu->addAction("&Paste", this, &MainWindow::onEditPaste);
    pasteAction->setShortcut(QKeySequence::Paste);
    editMenu->addSeparator();
    QAction *selectAllAction =
        editMenu->addAction("Select &All", this, &MainWindow::onEditSelectAll);
    selectAllAction->setShortcut(QKeySequence::SelectAll);

    // Session menu
    QMenu *sessionMenu = bar->addMenu("&Session");
    QAction *connectAction = sessionMenu->addAction("&Connect...", this, &MainWindow::onConnect);
    auto connectShortcuts = QKeySequence::keyBindings(QKeySequence::New);
    connectShortcuts.append(QKeySequence::keyBindings(QKeySequence::AddTab));
    connectAction->setShortcuts(connectShortcuts);
    sessionMenu->addAction("Edit Saved &Sessions...", this, &MainWindow::onEditSavedSessions);
    sessionMenu->addAction("Replay Session from &PCAP...", this, &MainWindow::onReplayPcap);
    sessionMenu->addAction("Render PCAP to &Video...", this, &MainWindow::onRenderPcapVideo);
    m_pcapRecordingAction = sessionMenu->addAction(
        "Record Session to PCAP...", this, &MainWindow::onTogglePcapRecording);
    m_pcapRecordingAction->setCheckable(true);
    m_pcapRecordingAction->setEnabled(false);
    m_videoRecordingAction = sessionMenu->addAction(
        "Record Session to Video...", this, &MainWindow::onToggleVideoRecording);
    m_videoRecordingAction->setCheckable(true);
    m_videoRecordingAction->setEnabled(false);
    sessionMenu->addSeparator();
    m_disconnectAction =
        sessionMenu->addAction("&Disconnect", this, &MainWindow::onDisconnect);
    m_disconnectAction->setEnabled(false);
    m_reconnectAction =
        sessionMenu->addAction("&Reconnect", this, &MainWindow::onReconnect);
    m_reconnectAction->setEnabled(false);
    m_duplicateAction =
        sessionMenu->addAction("&Duplicate Session", this, &MainWindow::onDuplicateSession);
    m_duplicateAction->setEnabled(false);
    m_mcpReadOnlyAction = sessionMenu->addAction("&Read-Only Screen", this, [this]() {
        if (m_displayWidget) {
            bool readOnly = !m_displayWidget->isReadOnly();
            m_displayWidget->setReadOnly(readOnly);
            m_mcpReadOnlyAction->setChecked(readOnly);
            persistViewOption(&session::SessionViewOptions::readOnly, readOnly);
        }
    });
    m_mcpReadOnlyAction->setCheckable(true);
    m_mcpReadOnlyAction->setEnabled(false);
    sessionMenu->addSeparator();
    m_saveSessionAction =
        sessionMenu->addAction("&Save Session", this, &MainWindow::onSaveSession);
    m_saveSessionAction->setEnabled(false);
    m_saveSessionAsAction =
        sessionMenu->addAction("Save Session &As...", this, &MainWindow::onSaveSessionAs);
    m_saveSessionAsAction->setEnabled(false);
    sessionMenu->addSeparator();
    // Quick open saved sessions submenu inside Session menu
    m_quickOpenMenu = sessionMenu->addMenu("Open saved session");
    connect(m_quickOpenMenu, &QMenu::aboutToShow, this, &MainWindow::rebuildQuickOpenMenu);
    connect(m_quickOpenMenu, &QMenu::triggered, this, &MainWindow::onSavedSessionChosen);
    // Quick theme switching submenu
    m_quickThemeMenu = sessionMenu->addMenu("Theme");
    connect(m_quickThemeMenu, &QMenu::aboutToShow, this, &MainWindow::rebuildQuickThemeMenu);
    connect(m_quickThemeMenu, &QMenu::triggered, this, &MainWindow::onQuickThemeChosen);
    sessionMenu->addSeparator();
    m_copyGuidAction = sessionMenu->addAction("Copy Session &GUID", this, &MainWindow::onCopySessionGuid);
    m_copyGuidAction->setEnabled(false);
    m_sessionLogsAction = sessionMenu->addAction("View Session &Logs", this, &MainWindow::onViewSessionLogs);
    m_sessionLogsAction->setEnabled(false);

    // View menu
    QMenu *viewMenu = bar->addMenu("&View");
    m_fullscreenAction = viewMenu->addAction("&Fullscreen", this, &MainWindow::onToggleFullscreen);
    m_fullscreenAction->setCheckable(true);
    m_fullscreenAction->setShortcut(QKeySequence::FullScreen);
    m_hotspotsAction = viewMenu->addAction("&Hotspots", this, &MainWindow::onToggleHotspots);
    m_hotspotsAction->setCheckable(true);
    viewMenu->addSeparator();
    auto addZoomAction = [this, viewMenu](const QString &label, const char *name,
                                          int steps) {
        QAction *action = viewMenu->addAction(label, this, [this, steps]() {
            if (m_activeIndex < 0 || m_activeIndex >= m_sessions.size())
                return;
            adjustTerminalZoom(m_sessions[m_activeIndex], steps);
        });
        action->setObjectName(QString::fromLatin1(name));
        action->setEnabled(false);
        return action;
    };
    m_terminalZoomInAction = addZoomAction(tr("Zoom &In"), "terminalZoomIn", 1);
    m_terminalZoomOutAction = addZoomAction(tr("Zoom &Out"), "terminalZoomOut", -1);
    m_terminalZoomResetAction = addZoomAction(tr("&Reset Zoom"), "terminalZoomReset", 0);
    viewMenu->addSeparator();
    setupKeypadBar(viewMenu);
    m_agentPanelAction = viewMenu->addAction("&Agent Panel", this, &MainWindow::onToggleAgentPanel);
    m_agentPanelAction->setCheckable(true);
    m_agentPanelAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_A));
    viewMenu->addSeparator();
    m_historyBackAction = viewMenu->addAction("History &Back", this, &MainWindow::onHistoryBack);
    m_historyBackAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_PageUp));
    m_historyBackAction->setEnabled(false);
    m_historyForwardAction = viewMenu->addAction("History &Forward", this, &MainWindow::onHistoryForward);
    m_historyForwardAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_PageDown));
    m_historyForwardAction->setEnabled(false);
    m_historyExitAction = viewMenu->addAction("&Exit History", this, &MainWindow::onHistoryExit);
    m_historyExitAction->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_H));
    m_historyExitAction->setEnabled(false);
    m_historyExportAction = viewMenu->addAction("Export History...", this, &MainWindow::onExportHistory);
    m_historyExportAction->setEnabled(false);
    m_historyImportAction = viewMenu->addAction("Import History...", this, &MainWindow::onImportHistory);
    m_historyImportAction->setEnabled(false);

    // Scripts menu
    QMenu *scriptsMenu = bar->addMenu("&Scripts");
    m_scriptRecordAction = scriptsMenu->addAction("&Record", this, &MainWindow::onRecordScript);
    m_scriptRecordAction->setCheckable(true);
    m_scriptStopAction = scriptsMenu->addAction("&Stop", this, &MainWindow::onStopExecution);
    m_scriptStopAction->setEnabled(false);
    scriptsMenu->addSeparator();
    m_scriptsSubmenu = scriptsMenu->addMenu("S&cripts");
    connect(m_scriptsSubmenu, &QMenu::aboutToShow, this, &MainWindow::rebuildScriptsSubmenu);
    scriptsMenu->addSeparator();
    scriptsMenu->addAction("Script &Editor", this, &MainWindow::onOpenScriptEditor);
    scriptsMenu->addAction("&New Script...", this, &MainWindow::onNewScript);
    scriptsMenu->addAction("&Import Script...", this, &MainWindow::onImportScript);
    scriptsMenu->addAction("&Open Scripts Folder", this, &MainWindow::onOpenScriptsFolder);

    // Tools menu
    QMenu *toolsMenu = bar->addMenu("&Tools");
    toolsMenu->addAction("&Take a Screenshot", this, &MainWindow::onTakeScreenshot);
    m_cursorRulesAction = toolsMenu->addAction("Show &cursor rules", this, &MainWindow::onToggleCursorRules);
    m_cursorRulesAction->setCheckable(true);
    m_linksAction = toolsMenu->addAction(tr("Highlight &links"), this, &MainWindow::onToggleLinks);
    m_linksAction->setCheckable(true);
    m_scanBarcodeAction = toolsMenu->addAction(tr("Scan &Barcode…"), this, &MainWindow::onScanBarcode);
    m_sessionLoggingAction = toolsMenu->addAction("Session &Logging", this, &MainWindow::onToggleSessionLogging);
    m_sessionLoggingAction->setCheckable(true);
    auto *logDetail = toolsMenu->addMenu(tr("Session Log Detail"));
    auto *logModes = new QActionGroup(logDetail);
    using Log = core::SessionLogger;
    const int stored = QSettings().value(Log::kVerbositySetting, Log::ScreensAndKeys).toInt();
    const int selected = stored >= Log::ScreensOnly && stored <= Log::FullProtocol
        ? stored : Log::ScreensAndKeys;
    auto addLogMode = [&](const QString &label, Log::Verbosity level) {
        QAction *mode = logDetail->addAction(label);
        mode->setCheckable(true);
        logModes->addAction(mode);
        mode->setChecked(level == selected);
        connect(mode, &QAction::triggered, this, [level]() {
            QSettings().setValue(Log::kVerbositySetting, int(level));
        });
    };
    addLogMode(tr("Screens"), Log::ScreensOnly);
    addLogMode(tr("Screens and keys"), Log::ScreensAndKeys);
    addLogMode(tr("Screens, keys and protocol sizes"), Log::FullProtocol);
    toolsMenu->addSeparator();
    m_virtualKeyboardAction = toolsMenu->addAction("Virtual &Keyboard",
        this, &MainWindow::onToggleVirtualKeyboard);
    m_virtualKeyboardAction->setCheckable(true);
    toolsMenu->addAction("Remap Keyboard...", this, &MainWindow::onEditKeyboardMapping);
    toolsMenu->addSeparator();
    // Match and Replace submenu
    QMenu *matchReplaceMenu = toolsMenu->addMenu("Match and &Replace");
    m_matchReplaceEnableAction = matchReplaceMenu->addAction("&Enable", this, &MainWindow::onToggleMatchReplace);
    m_matchReplaceEnableAction->setCheckable(true);
    matchReplaceMenu->addAction("Edit &Patterns...", this, &MainWindow::onEditMatchReplacePatterns);
    // Advanced submenu
    QMenu *advancedMenu = toolsMenu->addMenu("&Advanced");
    m_showFieldProtectionAction = advancedMenu->addAction("Show &field protection", this, &MainWindow::onToggleFieldProtection);
    m_showFieldProtectionAction->setCheckable(true);
    m_showInputFieldsAction = advancedMenu->addAction("Show &input fields", this, &MainWindow::onToggleInputFields);
    m_showInputFieldsAction->setCheckable(true);
    m_showCellGridAction = advancedMenu->addAction("Show cell &grid", this, &MainWindow::onToggleCellGrid);
    m_showCellGridAction->setCheckable(true);

    advancedMenu->addSeparator();
    QMenu *gddmOpacityMenu = advancedMenu->addMenu("GDDM canvas &opacity");
    QWidget *gddmOpacityWidget = new QWidget(gddmOpacityMenu);
    QHBoxLayout *gddmOpacityLayout = new QHBoxLayout(gddmOpacityWidget);
    gddmOpacityLayout->setContentsMargins(10, 4, 10, 4);
    auto *gddmOpacitySlider = new QSlider(Qt::Horizontal, gddmOpacityWidget);
    gddmOpacitySlider->setAccessibleName("GDDM canvas opacity");
    gddmOpacitySlider->setToolTip(
        "Adjust GDDM graphics without changing the 5250 text screen");
    gddmOpacitySlider->setRange(0, 100);
    gddmOpacitySlider->setSingleStep(5);
    gddmOpacitySlider->setPageStep(10);
    gddmOpacitySlider->setMinimumWidth(160);
    auto *gddmOpacityLabel = new QLabel(gddmOpacityWidget);
    gddmOpacityLabel->setMinimumWidth(42);
    gddmOpacityLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    gddmOpacityLayout->addWidget(gddmOpacitySlider, 1);
    gddmOpacityLayout->addWidget(gddmOpacityLabel);

    QSettings settings;
    const int savedGddmOpacity =
        qBound(0, settings.value("Display/gddmCanvasOpacity", 100).toInt(), 100);
    m_gddmCanvasOpacity = savedGddmOpacity / 100.0;
    gddmOpacitySlider->setValue(savedGddmOpacity);
    gddmOpacityLabel->setText(QString("%1%").arg(savedGddmOpacity));
    connect(gddmOpacitySlider, &QSlider::valueChanged, this,
            [this, gddmOpacityLabel](int percent) {
                gddmOpacityLabel->setText(QString("%1%").arg(percent));
                onGddmCanvasOpacityChanged(percent);
            });

    auto *gddmOpacityAction = new QWidgetAction(gddmOpacityMenu);
    gddmOpacityAction->setDefaultWidget(gddmOpacityWidget);
    gddmOpacityMenu->addAction(gddmOpacityAction);

    // Help menu
    QMenu *helpMenu = bar->addMenu("&Help");
    m_debugLoggingAction =
        helpMenu->addAction("Enable &Debug Logging", this, &MainWindow::onToggleDebugLogging);
    m_debugLoggingAction->setCheckable(true);
    m_debugLoggingAction->setChecked(logger::Logger::instance()->isDebugLogging());
    helpMenu->addAction("View &Logs...", this, &MainWindow::onViewApplicationLog);
    helpMenu->addAction("&Save Diagnostic Log...", this, &MainWindow::onSaveDiagnosticLog);
    helpMenu->addAction("Show Log &Folder", this, &MainWindow::onShowLogFolder);
    helpMenu->addSeparator();
    QAction *aboutAction =
        helpMenu->addAction("&About", this, &MainWindow::onAbout);
    aboutAction->setMenuRole(QAction::AboutRole);

    // No session yet: the per-session items start disabled
    syncSessionActions(nullptr);
}
