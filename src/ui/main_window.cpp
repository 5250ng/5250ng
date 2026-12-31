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

#include "main_window.h"

#include <utility>
#include "agent/config.h"
#include "agent/provider.h"
#include "agent/tool_definitions.h"
#include "ui/dialogs/mcp_log_viewer.h"
#include "ui/dialogs/mcp_password_prompt_dialog.h"
#include "core/ebcdic.h"
#include "core/system_name.h"
#include "logger/logger.h"
#include "session/config.h"
#include "session/manager.h"
#include "ui/dialogs/log_viewer.h"
#include "ui/session_log_view.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250ScreenWidget.h"
#include "ui/widgets/Q5250ScreenWidget/Q5250TerminalView.h"
#include <QApplication>
#include <QContextMenuEvent>
#include <QCryptographicHash>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QStandardPaths>
#include <QShortcut>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QIcon>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QtUiStyle/StyledMessageBox.h>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRegularExpression>
#include <QClipboard>
#include <QSettings>
#include <QSet>
#include <QUuid>
#include <QTabBar>
#include <QPointer>
#include <QTimer>
#include <memory>
#include <QWidgetAction>
#include "ui/themes/terminal_theme_manager.h"
#include "ui/themes/terminal_presentation.h"
#include "ui/rendering/pcap_video_job.h"
#include <limits>
#include "ui/themes/manager.h"
#include "ui/window_geometry.h"
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QProxyStyle>
#include <QScreen>
#include <QStyleOptionTab>
#include <climits>

static QIcon tlsLockIcon(const QColor &color) {
    QIcon icon;
    for (int scale : {1, 2}) {
        QPixmap pixmap(16 * scale, 16 * scale);
        pixmap.setDevicePixelRatio(scale);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(color, 1.5));
        painter.drawArc(QRectF(4.5, 2.5, 7, 9), 0, 180 * 16);
        painter.drawRoundedRect(QRectF(3, 7, 10, 7), 1.5, 1.5);
        painter.end();
        icon.addPixmap(pixmap);
    }
    return icon;
}

// ---------------------------------------------------------------------------
// Custom tab bar style: custom-paints ALL tabs with rounded top corners,
// black border, orange background for MCP tabs, and activity indicators.
//
// Per-tab data is a QVariantMap stored via tabBar->setTabData(index, map):
//   "mcp"      (bool)  — MCP-controlled session
//   "activity"  (bool)  — screen changed while tab was not focused
// ---------------------------------------------------------------------------
static QColor lerpColor(const QColor &a, const QColor &b, double t) {
    return QColor(
        int(a.red()   * (1 - t) + b.red()   * t),
        int(a.green() * (1 - t) + b.green() * t),
        int(a.blue()  * (1 - t) + b.blue()  * t),
        int(a.alpha() * (1 - t) + b.alpha() * t));
}

class McpTabStyle : public QProxyStyle {
  public:
    using QProxyStyle::QProxyStyle;

    QSize sizeFromContents(ContentsType type, const QStyleOption *option,
                           const QSize &size, const QWidget *widget) const override {
        QSize s = QProxyStyle::sizeFromContents(type, option, size, widget);
        if (type == CT_TabBarTab) {
            if (auto *tabOpt = qstyleoption_cast<const QStyleOptionTab *>(option)) {
                // Truncate text to 20 chars for width calculation
                QString text = tabOpt->text;
                if (text.length() > 20)
                    text = text.left(19) + QStringLiteral("\xe2\x80\xa6"); // ellipsis
                QFontMetrics fm(tabOpt->fontMetrics);
                int textWidth = fm.horizontalAdvance(text);
                // Add padding: 12px left + 12px right + 20px for close button area
                int maxWidth = textWidth + 44;
                // Account for activity dot space
                auto *tabBar = qobject_cast<const QTabBar *>(widget);
                if (tabBar) {
                    QVariantMap data = tabBar->tabData(tabOpt->tabIndex).toMap();
                    if (data.value("activity", false).toBool())
                        maxWidth += 14;
                    if (data.value("recording").toBool())
                        maxWidth += 14;
                }
                s.setWidth(qMin(s.width(), maxWidth));
                s.setHeight(qMax(s.height(), 28));
            }
        }
        return s;
    }

    void drawControl(ControlElement element, const QStyleOption *option,
                     QPainter *painter, const QWidget *widget) const override {
        if (element != CE_TabBarTab && element != CE_TabBarTabShape
            && element != CE_TabBarTabLabel) {
            QProxyStyle::drawControl(element, option, painter, widget);
            return;
        }

        // Only handle CE_TabBarTab (which wraps Shape + Label)
        if (element == CE_TabBarTabShape || element == CE_TabBarTabLabel) {
            // We draw everything in CE_TabBarTab; skip sub-elements to
            // avoid double-drawing when called by the base style.
            return;
        }

        auto *tabOpt = qstyleoption_cast<const QStyleOptionTab *>(option);
        if (!tabOpt) {
            QProxyStyle::drawControl(element, option, painter, widget);
            return;
        }

        auto *tabBar = qobject_cast<const QTabBar *>(widget);
        QVariantMap data;
        if (tabBar)
            data = tabBar->tabData(tabOpt->tabIndex).toMap();
        bool isMcp = data.value("mcp", false).toBool();
        bool hasActivity = data.value("activity", false).toBool();
        const bool recording = data.value("recording").toBool();
        bool isSelected = tabOpt->state & QStyle::State_Selected;
        bool isHovered = tabOpt->state & QStyle::State_MouseOver;

        QRect r = tabOpt->rect;

        // --- Determine background color ---
        auto &themeMgr = ui::themes::ThemeManager::instance();
        QColor mcpTabBg(themeMgr.color("mcp.tab.background", "#4a90d9"));
        QColor mcpTabActivity(themeMgr.color("mcp.tab.activity", "#90caf9"));

        QColor bgColor;
        if (isMcp) {
            bgColor = mcpTabBg;
            if (!isSelected) bgColor = bgColor.darker(120);
        } else {
            bgColor = tabOpt->palette.color(QPalette::Button);
            if (!isSelected) bgColor = bgColor.darker(115);
        }
        if (isHovered && !isSelected)
            bgColor = bgColor.lighter(110);

        // Apply activity tint
        QColor activityDotColor;
        if (hasActivity) {
            if (isMcp) {
                bgColor = lerpColor(bgColor, mcpTabActivity, 0.25);
                activityDotColor = mcpTabActivity;
            } else {
                bgColor = lerpColor(bgColor, QColor("#4FC3F7"), 0.20);
                activityDotColor = QColor("#4FC3F7");
            }
        }

        if (data.value("agentBlink").toBool())
            bgColor = lerpColor(bgColor, tabOpt->palette.color(QPalette::Highlight), 0.65);

        // --- Build rounded path (top corners only) ---
        const qreal radius = 2.0;
        QPainterPath path;
        if (isSelected) {
            // Selected: rounded top, open bottom (no bottom line)
            path.moveTo(r.left(), r.bottom() + 1);
            path.lineTo(r.left(), r.top() + radius);
            path.quadTo(r.left(), r.top(), r.left() + radius, r.top());
            path.lineTo(r.right() - radius, r.top());
            path.quadTo(r.right(), r.top(), r.right(), r.top() + radius);
            path.lineTo(r.right(), r.bottom() + 1);
        } else {
            // Unselected: rounded top, closed bottom
            path.moveTo(r.left(), r.bottom());
            path.lineTo(r.left(), r.top() + radius);
            path.quadTo(r.left(), r.top(), r.left() + radius, r.top());
            path.lineTo(r.right() - radius, r.top());
            path.quadTo(r.right(), r.top(), r.right(), r.top() + radius);
            path.lineTo(r.right(), r.bottom());
            path.closeSubpath();
        }

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        // --- Fill background ---
        painter->fillPath(path, bgColor);

        // --- Draw border ---
        painter->setPen(QPen(QColor("#000000"), 1.0));
        painter->drawPath(path);

        // --- Draw activity dot ---
        if (hasActivity) {
            int dotSize = 6;
            int dotX = r.left() + 8;
            int dotY = r.center().y() - dotSize / 2;
            painter->setPen(Qt::NoPen);
            painter->setBrush(activityDotColor);
            painter->drawEllipse(dotX, dotY, dotSize, dotSize);
        }

        if (recording) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor("#f44336"));
            painter->drawEllipse(r.left() + (hasActivity ? 22 : 8), r.center().y() - 3, 6, 6);
        }
        painter->restore();

        // --- Draw label (text + icon) ---
        QStyleOptionTab labelOpt(*tabOpt);
        // Truncate text to 20 characters with ellipsis
        if (labelOpt.text.length() > 20)
            labelOpt.text = labelOpt.text.left(19) + QStringLiteral("\xe2\x80\xa6");
        // Shift text right if activity dot is shown to avoid overlap
        if (hasActivity)
            labelOpt.rect.setLeft(labelOpt.rect.left() + 14);
        if (recording)
            labelOpt.rect.setLeft(labelOpt.rect.left() + 14);
        if (isMcp) {
            QColor mcpTextColor(themeMgr.color("mcp.tab.text", "#ffffff"));
            labelOpt.palette.setColor(QPalette::WindowText, mcpTextColor);
            labelOpt.palette.setColor(QPalette::ButtonText, mcpTextColor);
        }
        QProxyStyle::drawControl(CE_TabBarTabLabel, &labelOpt, painter, widget);
    }
};

/**
 * Construct the main application window.
 *
 * Sets up the base window geometry, initializes the UI (central tab widget and
 * empty-state placeholder), menus, and status bar, and wires the logger
 * sink so log messages can surface in the UI.
 *
 * @param parent Optional parent QWidget.
 */
MainWindow::MainWindow(QWidget *parent, bool headless)
    : MainWindowBase(parent), m_displayWidget(nullptr),
      m_parser(nullptr), m_cursorCoordinates(nullptr), m_connected(false), m_headless(headless) {
    setWindowTitle("5250ng");
    resize(900, 645);
    setMinimumSize(640, 480);
    if (!m_headless)
        ui::restoreWindowGeometry(this, ui::kMainWindowGeometryKey);
    setAcceptDrops(true);

    setupUI();
    setupMenuBar();
    setupStatusBar();
    setupScriptEditor();

    // Custom tab bar style for MCP-controlled tabs (orange background)
    auto *tabBar = m_tabWidget->tabBar();
    auto *tabStyle = new McpTabStyle(tabBar->style()->name());
    tabStyle->setParent(tabBar);
    tabBar->setStyle(tabStyle);

    // Debounced resize logger — fires once 300ms after the last resize event
    m_resizeLogTimer.setSingleShot(true);
    m_resizeLogTimer.setInterval(300);
    connect(&m_resizeLogTimer, &QTimer::timeout, this, [this]() {
        logger::Logger::instance()->debug(
            QString("Window resized to %1x%2").arg(width()).arg(height()));
    });

    // Initialize logger
    logger::Logger::instance()->debug("5250ng started");
    connect(logger::Logger::instance(), &logger::Logger::logMessage, this, &MainWindow::onLogMessage);
    // Debug logging can be toggled from the Help menu or over MCP: keep the
    // menu check mark in sync and remember the choice for the next launch.
    connect(logger::Logger::instance(), &logger::Logger::debugLoggingChanged, this,
            [this](bool enabled) {
                m_debugLoggingAction->setChecked(enabled);
                if (!m_headless)
                    QSettings().setValue(logger::kDebugLoggingSettingKey, enabled);
            });

    // MCP server
    m_mcpServer = new mcp::McpServer(this);
    m_mcpServer->setHeadless(m_headless);
    m_mcpServer->setPcapVideoHandler([](const QJsonObject &args, const mcp::McpToolHandler::Request &request) {
        if (request.cancellation->isCancelled())
            return QJsonObject{{"error", "PCAP rendering was cancelled."}};
        ui::rendering::PcapVideoOptions options;
        options.pcapPath = args.value("pcap_path").toString();
        options.path = args.value("path").toString();
        if (options.pcapPath.trimmed().isEmpty())
            return QJsonObject{{"error", "Parameter pcap_path must be a non-empty capture file path."}};
        if (options.path.trimmed().isEmpty())
            return QJsonObject{{"error", "Parameter path must be a non-empty output file path."}};
        const QString format = args.value("format").toString();
        if (format != "mp4" && format != "webm")
            return QJsonObject{{"error", "Parameter format must be mp4 or webm."}};
        options.format = format == "mp4" ? core::VideoFormat::Mp4 : core::VideoFormat::WebM;
        options.size = agent::terminalCaptureSize(args);
        if (!options.size.isValid())
            return QJsonObject{{"error", "Width must be an integer from 320 to 7680 and height from 200 to 4320."}};
        if (args.contains("stream")) {
            options.stream = args.value("stream").toInt(-1);
            if (options.stream < 1)
                return QJsonObject{{"error", "Parameter stream must be a positive integer."}};
        }
        if (args.contains("max_idle_seconds")) {
            const long double usec = args.value("max_idle_seconds").toDouble(-1) * 1000000.0L;
            if (!(usec >= 1 && usec < std::numeric_limits<qint64>::max()))
                return QJsonObject{{"error", "Parameter max_idle_seconds must be a positive duration of at least one microsecond."}};
            options.maxIdleUsec = static_cast<qint64>(usec);
        }
        if (args.contains("theme")) {
            options.themeId = args.value("theme").toString();
            if (options.themeId.trimmed().isEmpty())
                return QJsonObject{{"error", "Parameter theme must be a non-empty ID. Call list_themes for available IDs."}};
        }

        auto *job = new ui::rendering::PcapVideoJob(request.lifetime);
        QObject::connect(request.cancellation, &mcp::McpRequestCancellation::cancelled,
                         job, &ui::rendering::PcapVideoJob::cancel);
        QObject::connect(job, &ui::rendering::PcapVideoJob::finished, job,
                         [job, complete = request.finish](const QJsonObject &result) {
            job->deleteLater();
            complete(result);
        });
        job->start(std::move(options));
        return QJsonObject{};
    });
    m_mcpServer->setSessionThemeHandler([this](auto *display, const QString &name, const QJsonObject &args) {
        auto *session = sessionForDisplay(display);
        return session ? runSessionThemeTool(session, name, args)
                       : QJsonObject{{"error", "The session has closed."}};
    });
    connect(m_mcpServer, &mcp::McpServer::createSessionRequested, this,
            [this](const QString &sessionId, const session::SessionConfig &config) {
        // A saved session keeps its name in the tab; an ad-hoc one is named
        // after its host.
        session::SessionConfig cfg(config);
        if (!m_headless || cfg.name().isEmpty() || cfg.name() == "Current Session")
            cfg.setName(QString("MCP: %1").arg(config.mcpAllowed() ? config.name()
                                                                   : config.hostname()));
        connectToServer(cfg, sessionId);
    });
    // login without a password: ask the user here so the password never
    // goes through the MCP client. Show the session's tab first so the user
    // can see which sign-on screen the request is for.
    if (!m_headless) m_mcpServer->setPasswordPrompt(
        [this](const QString &sessionId, const QString &hostname,
               const QString &username, QString *password, mcp::McpRequestCancellation *cancellation) {
            for (int i = 0; i < m_sessions.size(); ++i) {
                if (m_sessions[i]->mcpSessionId == sessionId) {
                    m_tabWidget->setCurrentIndex(i);
                    break;
                }
            }
            raise();
            activateWindow();
            constexpr int kPromptTimeoutMs = 3 * 60 * 1000;
            return ui::dialogs::McpPasswordPromptDialog::ask(
                hostname, username, password, this, kPromptTimeoutMs, cancellation);
        });
    connect(m_mcpServer, &mcp::McpServer::closeSessionRequested, this,
            [this](const QString &sessionId) {
        for (int i = 0; i < m_sessions.size(); ++i) {
            if (m_sessions[i]->mcpSessionId == sessionId) {
                onCloseTabRequested(i);
                return;
            }
        }
    });
    if (m_headless)
        return;
    connect(m_mcpServer, &mcp::McpServer::error, this, [this](const QString &error) {
        // Defer the dialog so the window and menu state are ready on startup.
        QTimer::singleShot(0, this, [this, error] {
            qt_ui_style::StyledMessageBox::warning(this, "MCP Server", error);
        });
    });
    auto &agentCfg = agent::AgentConfig::instance();
    agentCfg.load();
    setMcpServerEnabled(agentCfg.mcpServerEnabled() || agentCfg.mcpAutoStart());
}

QString MainWindow::startHeadlessMcp(quint16 port) {
    QString error;
    const auto connection = connect(m_mcpServer, &mcp::McpServer::error, this,
                                    [&error](const QString &message) { error = message; });
    const bool started = m_mcpServer->start(port);
    disconnect(connection);
    return started ? QString() : error;
}

QByteArray MainWindow::mcpBearerToken() const {
    return m_mcpServer->bearerToken();
}

void MainWindow::onMcpToggleEnabled() {
    setMcpServerEnabled(m_mcpEnableAction->isChecked());
}

void MainWindow::setMcpServerEnabled(bool enabled) {
    auto &cfg = agent::AgentConfig::instance();
    if (enabled)
        m_mcpServer->start(cfg.mcpServerPort());
    else
        m_mcpServer->stop();

    const bool running = m_mcpServer->isRunning();
    cfg.setMcpServerEnabled(running);
    m_mcpEnableAction->setChecked(running);
}

void MainWindow::onMcpShowLogs() {
    auto *dlg = new McpLogViewerDialog(m_mcpServer, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->show();
}

void MainWindow::onViewSessionLogs() {
    if (m_activeIndex < 0 || m_activeIndex >= m_sessions.size())
        return;
    const Session *s = m_sessions[m_activeIndex];
    ui::showSessionLog(this, s->sessionLogger, m_tabWidget->tabText(m_activeIndex));
}

void MainWindow::onViewApplicationLog() {
    auto *dlg = new LogViewerDialog(this);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->show();
}

/**
 * Destructor.
 *
 * Ensures an active TN5250 connection is cleanly closed when the main window
 * is destroyed.
 */
MainWindow::~MainWindow() {
    cancelPcapReplayLoad();
    if (m_headless) {
        m_mcpServer->stop();
        while (!m_sessions.isEmpty())
            onCloseTabRequested(m_sessions.size() - 1);
    }
    for (Session *s : m_sessions) {
        if (s && s->commandHandler)
            s->commandHandler->cancelPcCommand();
        if (s && s->videoRecorder)
            s->videoRecorder->stop();
        if (s && s->replayControls)
            s->replayControls->stop();
        if (s && s->worker) {
            QMetaObject::invokeMethod(s->worker, "stop", Qt::QueuedConnection);
        }
        if (s)
            stopSessionThread(s);
    }
    qDeleteAll(m_sessions);
    m_sessions.clear();
}

void MainWindow::stopSessionThread(Session *session) {
    auto *thread = session->thread;
    session->thread = nullptr;
    if (!thread)
        return;
    if (session->config.isReplay())
        thread->requestInterruption();
    thread->quit();
    if (thread->wait(2000)) {
        thread->deleteLater();
        return;
    }

    // A worker blocked outside the Qt event loop can outlive its tab or
    // window. Release parent ownership and delete it only after it stops.
    thread->setParent(nullptr);
    auto *reaper = new QTimer(thread);
    connect(reaper, &QTimer::timeout, thread, [thread, reaper] {
        // finished() is emitted before deferred QObject destruction. Only
        // a successful wait guarantees the thread can be deleted here.
        if (thread->wait(0)) {
            reaper->stop();
            thread->deleteLater();
        }
    });
    reaper->start(100);
}

/**
 * Create a new session tab and connect to a TN5250 host.
 *
 * Builds the per-tab container UI, creates the TN5250 client and protocol
 * parser, wires input/output signals, and initiates the network connection
 * according to the provided session configuration.
 *
 * @param config Session configuration (host, port, TLS, device, rows/cols).
 */
void MainWindow::connectToServer(const session::SessionConfig &config,
                                 const QString &mcpSessionId) {
    // Taken first, so an early return cannot hand it to a later tab
    const std::optional<QByteArray> inheritedSnapshot =
        std::exchange(m_inheritProfileSnapshotOnce, std::nullopt);
    const std::optional<ReopenedTab> reopened = std::exchange(m_reopenTabOnce, std::nullopt);

    m_currentSession = config;

    // Apply the configured EBCDIC code page
    core::EBCDIC::setCodePage(config.codePage());

    // Ensure a unique device name per host so the AS/400 doesn't reject the
    // session.  If the device name is empty, the server will auto-assign one,
    // so no dedup is needed.  Otherwise, collect names already in use for the
    // same host:port and append a numeric suffix on collision.
    QString deviceName = config.deviceName();
    if (!deviceName.isEmpty()) {
        QSet<QString> usedNames;
        for (const Session *s : m_sessions) {
            if (s->displayWidget && s->config.hostname() == config.hostname()
                && s->config.port() == config.port()
                && !s->config.deviceName().isEmpty()) {
                usedNames.insert(s->config.deviceName().toUpper());
            }
        }
        if (usedNames.contains(deviceName.toUpper())) {
            QString base = deviceName;
            // IBM device names are max 10 chars; trim base to leave room for suffix
            if (base.size() > 7) base.truncate(7);
            for (int i = 1; i <= 99; ++i) {
                QString candidate = QString("%1%2").arg(base).arg(i);
                if (!usedNames.contains(candidate.toUpper())) {
                    deviceName = candidate;
                    break;
                }
            }
        }
    }
    m_currentSession.setDeviceName(deviceName);

    // Create a new session tab
    Session *session = new Session();
    // MCP sessions reuse the MCP-assigned ID; others get a fresh GUID.
    session->guid = mcpSessionId.isEmpty()
        ? QUuid::createUuid().toString(QUuid::WithoutBraces)
        : mcpSessionId;
    session->container = new QWidget(this);
    QHBoxLayout *containerLayout = new QHBoxLayout(session->container);
    containerLayout->setContentsMargins(0, 0, 0, 0);
    containerLayout->setSpacing(0);

    session->splitter = new QSplitter(Qt::Horizontal, session->container);
    session->splitter->setHandleWidth(0);
    containerLayout->addWidget(session->splitter);

    session->terminalContainer = new QWidget(session->splitter);
    QVBoxLayout *tabLayout = new QVBoxLayout(session->terminalContainer);
    tabLayout->setContentsMargins(0, 0, 0, 0);
    tabLayout->setSpacing(0);
    if (config.isReplay()) {
        session->replayControls = new ui::widgets::QReplayControls(session->terminalContainer);
        tabLayout->addWidget(session->replayControls);
    }
    // Terminal view: screen + hrule + footer screen(1 row)
    ui::widgets::Q5250TerminalView *terminalView = new ui::widgets::Q5250TerminalView(session->terminalContainer);
    tabLayout->addWidget(terminalView);
    session->terminalView = terminalView;
    terminalView->setZoomPercent(config.terminalZoomPercent());
    // Keep these terminal shortcuts in the terminal focus scope, including on macOS
    // where native menu key equivalents ignore QWidget shortcut context.
    auto addZoomShortcut = [terminalView](const QList<QKeySequence> &keys, QAction *action) {
        auto *shortcut = new QShortcut(terminalView);
        shortcut->setKeys(keys);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, action, &QAction::trigger);
    };
    addZoomShortcut({QKeySequence(Qt::CTRL | Qt::Key_Equal),
                     QKeySequence(Qt::CTRL | Qt::Key_Plus)}, m_terminalZoomInAction);
    addZoomShortcut({QKeySequence(Qt::CTRL | Qt::Key_Minus)}, m_terminalZoomOutAction);
    addZoomShortcut({QKeySequence(Qt::CTRL | Qt::Key_0)}, m_terminalZoomResetAction);
    connect(terminalView, &ui::widgets::Q5250TerminalView::zoomStepsRequested,
            this, [this, session](int steps) {
                adjustTerminalZoom(session, steps);
            });
    session->displayWidget = terminalView->screen();
    session->displayWidget->setGddmGraphicsOpacity(m_gddmCanvasOpacity);
    // Per-tab footer with keyboard state, system name, history, macros, coordinates
    QHBoxLayout *footerLayout = new QHBoxLayout();
    footerLayout->setContentsMargins(5, 2, 5, 2);
    footerLayout->setSpacing(6);
    // Per-session connection status (not displayed in tab - used for state tracking;
    // the global bottom bar shows the active session's status)
    session->connectionStatus = new ui::widgets::QConnectionStatusWidget(session->terminalContainer);
    session->connectionStatus->setState(tn5250::client::TN5250Client::ConnectionState::Disconnected);
    session->connectionStatus->setVisible(false);
    // Operator information for this tab, including a keyboard-accessible TLS action.
    session->tlsDetailsButton = new QToolButton(session->terminalContainer);
    session->tlsDetailsButton->setObjectName("oiaTls");
    session->tlsDetailsButton->setText("TLS");
    session->tlsDetailsButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    session->tlsDetailsButton->setAccessibleName("TLS connection details");
    session->tlsDetailsButton->setToolTip("Show certificate and cipher");
    session->tlsDetailsButton->setFocusPolicy(Qt::StrongFocus);
    session->tlsDetailsButton->setAutoRaise(true);
    session->tlsDetailsButton->hide();
    footerLayout->addWidget(session->tlsDetailsButton);
    auto *tlsButton = session->tlsDetailsButton;
    connect(tlsButton, &QToolButton::clicked, this, [this, tlsButton] {
        const QString details = tlsButton->property("tlsDetails").toString();
        if (details.isEmpty()) return;
        QMessageBox dialog(QMessageBox::Information, "TLS Connection", details, QMessageBox::Ok, this);
        dialog.setTextFormat(Qt::PlainText);
        dialog.setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        dialog.exec();
    });

    session->systemNameLabel = new QLabel(session->terminalContainer);
    session->systemNameLabel->setObjectName("oiaSystemName");
    session->systemNameLabel->setTextFormat(Qt::PlainText);
    session->systemNameLabel->setAccessibleName("System name");
    session->systemNameLabel->hide();
    footerLayout->addWidget(session->systemNameLabel);

    session->deviceNameLabel = new QLabel(session->terminalContainer);
    session->deviceNameLabel->setObjectName("oiaDevice");
    session->deviceNameLabel->setTextFormat(Qt::PlainText);
    session->deviceNameLabel->setAccessibleName("Device name");
    session->deviceNameLabel->hide();
    footerLayout->addWidget(session->deviceNameLabel);

    session->codePageLabel = new QLabel(
        QStringLiteral("CP %1").arg(static_cast<int>(config.codePage()), 3, 10, QLatin1Char('0')),
        session->terminalContainer);
    session->codePageLabel->setObjectName("oiaCodePage");
    session->codePageLabel->setToolTip(core::CodePage::codepageName(config.codePage()));
    footerLayout->addWidget(session->codePageLabel);

    session->kbdStateLabel = new QLabel(session->terminalContainer);
    session->kbdStateLabel->setObjectName("oiaState");
    session->kbdStateLabel->setAccessibleName("Operator information");
    footerLayout->addWidget(session->kbdStateLabel);

    // Screen history position indicator
    session->historyLabel = new QLabel("", session->terminalContainer);
    session->historyLabel->setStyleSheet("padding: 0px 4px;");
    footerLayout->addWidget(session->historyLabel);

    // Macro recording/playback indicator
    session->macroLabel = new QLabel("", session->terminalContainer);
    session->macroLabel->setStyleSheet("padding: 0px 4px; font-weight: bold;");
    footerLayout->addWidget(session->macroLabel);

    footerLayout->addStretch();
    session->coordinatesLabel = new QLabel(session->displayWidget->cursorPositionText(),
                                           session->terminalContainer);
    session->coordinatesLabel->setObjectName("oiaCursor");
    session->coordinatesLabel->setAccessibleName("Cursor row and column");
    session->coordinatesLabel->setStyleSheet("padding: 0px;");
    footerLayout->addWidget(session->coordinatesLabel);
    const auto refreshCoordinates = [this, display = QPointer(session->displayWidget),
                                     coordinates = QPointer(session->coordinatesLabel)] {
        if (display && m_displayWidget == display)
            updateCursorCoordinatesFont();
        if (display && coordinates)
            coordinates->setText(display->cursorPositionText());
    };
    connect(session->displayWidget->screenBuffer(), &ui::widgets::ScreenBuffer::cursorMoved,
            this, refreshCoordinates);
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::screenSizeChanged,
            this, refreshCoordinates);
    QWidget *footerWidget = new QWidget(session->terminalContainer);
    footerWidget->setLayout(footerLayout);
    // DPI-aware footer height: based on font metrics rather than fixed pixels
    int footerMinH = qMax(22, QFontMetrics(footerWidget->font()).height() + 8);
    footerWidget->setMinimumHeight(footerMinH);
    footerWidget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    session->statusBar = footerWidget;
    tabLayout->addWidget(footerWidget);
    // Ensure the display fills remaining space and footer stays at bottom
    tabLayout->setStretchFactor(terminalView, 1);
    session->terminalContainer->setLayout(tabLayout);

    // CRT overlay covers the terminal container (screen + hrule + footer)
    session->crtOverlay = new ui::widgets::QCRTOverlayWidget(session->terminalContainer, session->displayWidget);
    session->crtOverlay->setVisible(false);
    session->crtOverlay->raise();
    if (session->replayControls)
        session->replayControls->raise();
    // Invalidate bloom cache when screen content changes
    connect(session->displayWidget->screenBuffer(), &ui::widgets::ScreenBuffer::screenChanged,
            session->crtOverlay, &ui::widgets::QCRTOverlayWidget::invalidateBloom);

    // Track screen activity for unfocused tabs (shows indicator on tab header)
    connect(session->displayWidget->screenBuffer(), &ui::widgets::ScreenBuffer::screenChanged,
            this, [this, session]() {
        int idx = m_sessions.indexOf(session);
        if (idx < 0 || idx == m_activeIndex) return;
        // Hash screen content to detect actual changes (ignore cursor-only moves)
        auto *buf = session->displayWidget->screenBuffer();
        if (!buf) return;
        QByteArray content;
        content.reserve(buf->rows() * buf->cols());
        for (int r = 0; r < buf->rows(); ++r)
            for (int c = 0; c < buf->cols(); ++c)
                content.append(static_cast<char>(buf->character(r, c)));
        QByteArray hash = QCryptographicHash::hash(content, QCryptographicHash::Md5);
        if (hash != session->lastScreenHash) {
            session->lastScreenHash = hash;
            if (!session->hasActivity) {
                session->hasActivity = true;
                // Update tabData so the custom style can read the flag
                QVariantMap td = m_tabWidget->tabBar()->tabData(idx).toMap();
                td["activity"] = true;
                m_tabWidget->tabBar()->setTabData(idx, td);
                m_tabWidget->tabBar()->update();
            }
        }
    });

    // Keep overlay sized to terminalContainer
    session->terminalContainer->installEventFilter(this);
    session->displayWidget->installEventFilter(this);

    const auto &viewOptions = config.viewOptions();
    // MCP-controlled sessions: read-only for user input, but MCP-injected
    // input bypasses the read-only gate via the mcpInjecting flag.
    if (!mcpSessionId.isEmpty()) {
        session->mcpControlled = true;
        session->mcpSessionId = mcpSessionId;
        if (!m_headless)
            session->displayWidget->setReadOnly(true);
    }

    // Replay sessions have no peer to answer input: lock the screen.
    if (config.isReplay() || viewOptions.readOnly.value_or(false)) {
        session->displayWidget->setReadOnly(true);
    }

    // MCP-controlled sessions do not expose the built-in agent panel.
    if (!session->mcpControlled) {
        if (reopened && reopened->agentPanel) {
            session->agentPanel = reopened->agentPanel;
            session->detachedAgentWindow = reopened->detachedAgentWindow;
            if (!session->detachedAgentWindow)
                session->splitter->addWidget(session->agentPanel);
            setAgentPanelVisible(session, reopened->agentPanelVisible);
        } else {
            auto &cfg = agent::AgentConfig::instance();
            cfg.load();
            auto *panel = new ui::widgets::QAgentPanelWidget(session->splitter);
            session->agentPanel = panel;
            connect(panel, &ui::widgets::QAgentPanelWidget::detachRequested, this,
                    [this, panel](bool detached) { detachAgentPanel(panel, detached); });
            connect(panel, &ui::widgets::QAgentPanelWidget::showSessionRequested, this,
                    [this, panel] { showAgentPanelSession(panel); });
            setAgentPanelVisible(session, !config.isReplay() &&
                viewOptions.agentPanelVisible.value_or(cfg.showPanelForNewSessions()));
            session->agentPanel->setProvider(
                agent::createConfiguredProvider(cfg, session->agentPanel));
        }

        session->agentPanel->setDisplayWidget(session->displayWidget);
    }

    session->parser = new tn5250::client::DecoderAdapter(session->terminalContainer);
    session->thread = new QThread(this);
    session->worker = new tn5250::session::Worker();
    session->worker->setConfig(m_currentSession);
    session->worker->moveToThread(session->thread);
    connect(session->thread, &QThread::started, session->worker, &tn5250::session::Worker::start);
    connect(session->thread, &QThread::finished, session->worker, &QObject::deleteLater);
    // A queued notification can outlive a disconnected worker connection.
    // The page distinguishes this tab from a recycled Session address.
    const auto workerTabOpen = [this, session, page = QPointer<QWidget>(session->container)] {
        return page && m_sessions.contains(session) && session->container == page && !session->closing;
    };
    // Per-session state handling - always updates this session's status widget,
    // and only touches global menu actions when this is the active tab.
    auto startupScriptRan = std::make_shared<bool>(m_skipStartupScriptOnce);
    m_skipStartupScriptOnce = false;
    connect(session->worker, &tn5250::session::Worker::stateChanged, this,
        [this, session, startupScriptRan, workerTabOpen](tn5250::client::TN5250Client::ConnectionState state) {
            if (!workerTabOpen()) return;
            session->reconnectPending = false;
            using State = tn5250::client::TN5250Client::ConnectionState;
            if (session->agentPanel) {
                session->agentPanel->setTerminalConnected(
                    !session->config.isReplay() &&
                    state == tn5250::client::TN5250Client::ConnectionState::Connected);
            }
            if (state != State::Connected && session->videoRecorder && session->videoRecorder->active())
                session->videoRecorder->stop();
            if (session->connectionStatus) {
                const auto previousState = session->connectionStatus->state();
                session->connectionStatus->setState(state);
                if (state == State::Connecting || state == State::Disconnected || state == State::Error) {
                    ++session->connectionGeneration;
                    if (session->commandHandler)
                        session->commandHandler->resetStreamState();
                    session->hostAvailable = false;
                    session->confirmedSystemName = false;
                    session->systemNameLabel->clear();
                    session->systemNameLabel->hide();
                    session->deviceNameLabel->clear();
                    session->deviceNameLabel->hide();
                    session->tlsDetailsButton->setProperty("tlsDetails", QString());
                    session->tlsDetailsButton->hide();
                }
                // Error preserves the previous screen for inspection. Replace
                // it before processing the first presentation of a retry.
                if (state == State::Disconnected || (state == State::Connecting && previousState == State::Error)) {
                    if (session->displayWidget && session->displayWidget->screenBuffer()) {
                        // Unlock first so restoring a saved operator-error line
                        // cannot put an old row back into the cleared screen.
                        session->displayWidget->setKeyboardState(ui::widgets::KeyboardState::Unlocked);
                        session->displayWidget->screenBuffer()->clear();
                        session->displayWidget->setGddmGraphicsPlane({}, false);
                        session->displayWidget->invalidateLiveHistorySnapshot();
                        session->displayWidget->updateScreen();
                    }
                }
                updateOperatorStatus(session);
                switch (state) {
                case tn5250::client::TN5250Client::ConnectionState::Connected:
                    session->connectionStatus->setStatusText(
                        session->config.isReplay()
                            ? QString("Replaying %1").arg(session->config.name())
                            : QString("Connected to %1:%2")
                                  .arg(session->config.hostname())
                                  .arg(session->config.port()));
                    // Run startup script once on first connect
                    if (!*startupScriptRan && !session->config.startupScriptSource().isEmpty()) {
                        *startupScriptRan = true;
                        scheduleStartupScript(session);
                    }
                    break;
                case tn5250::client::TN5250Client::ConnectionState::Connecting:
                    session->connectionStatus->setStatusText("Connecting");
                    break;
                case tn5250::client::TN5250Client::ConnectionState::Negotiating:
                    session->connectionStatus->setStatusText("Waiting for system");
                    break;
                case tn5250::client::TN5250Client::ConnectionState::Disconnected:
                    if (session->replayControls)
                        session->replayControls->stop();
                    session->connectionStatus->setStatusText("Not connected");
                    break;
                default:
                    break;
                }
            }
            // A closed session (removed from m_sessions) is never the active
            // one, even when no tab is left and m_activeIndex is -1 too.
            const int sessionIndex = m_sessions.indexOf(session);
            if (sessionIndex >= 0 && sessionIndex == m_activeIndex) {
                bool connected = (state == tn5250::client::TN5250Client::ConnectionState::Connected
                               || state == tn5250::client::TN5250Client::ConnectionState::Negotiating);
                m_connected = connected;
                m_disconnectAction->setEnabled(connected);
                // Sync global bottom-bar status from active session
                m_globalConnectionStatus->setState(state);
                m_globalConnectionStatus->setStatusText(session->connectionStatus->statusText());
                syncSessionActions(session);
            }
            // Readiness requires the completed TN5250 negotiation.
            if (session->mcpControlled && m_mcpServer) {
                using State = tn5250::client::TN5250Client::ConnectionState;
                using McpState = mcp::McpConnectionState;
                switch (state) {
                case State::Connecting:
                    m_mcpServer->updateSessionStatus(session->mcpSessionId, McpState::Connecting);
                    break;
                case State::Negotiating:
                    m_mcpServer->updateSessionStatus(session->mcpSessionId, McpState::Negotiating);
                    break;
                case State::Connected:
                    m_mcpServer->updateSessionStatus(session->mcpSessionId, McpState::Ready);
                    break;
                case State::Error:
                    m_mcpServer->updateSessionStatus(session->mcpSessionId, McpState::Failed);
                    break;
                case State::Disconnected:
                    m_mcpServer->updateSessionStatus(session->mcpSessionId, McpState::Disconnected);
                    break;
                }
            }
        });
    connect(session->worker, &tn5250::session::Worker::pcapStatusChanged, this,
            [this, session, workerTabOpen](const QJsonObject &status) {
                if (!workerTabOpen()) return;
                session->pcapRecording = status.value("recording").toBool();
                updateRecordingIndicator(session);
            });
    connect(session->worker, &tn5250::session::Worker::pcapWriteFailed, this,
            [this](const QString &path, const QString &error) {
                showRecordingError(tr("PCAP Recording"), path, error);
            });
    connect(session->worker, &tn5250::session::Worker::tlsDetailsReceived,
            tlsButton, [tlsButton](const QString &details) {
                tlsButton->setProperty("tlsDetails", details);
                tlsButton->show();
            });
    connect(session->worker, &tn5250::session::Worker::deviceNameRequested, this,
            [session, workerTabOpen](const QString &name) {
                if (!workerTabOpen()) return;
                if (!session->connectionStatus) return;
                session->deviceNameLabel->setText(name.isEmpty()
                    ? QString() : QObject::tr("Device %1 (requested)").arg(name));
                session->deviceNameLabel->setVisible(!name.isEmpty());
            });
    connect(session->worker, &tn5250::session::Worker::deviceConfirmed, this,
            [session, workerTabOpen](const QString &name, const QString &system) {
                if (!workerTabOpen()) return;
                using State = tn5250::client::TN5250Client::ConnectionState;
                if (!session->connectionStatus || session->connectionStatus->state() != State::Connected)
                    return;
                session->hostAvailable = true;
                if (!name.isEmpty()) {
                    session->deviceNameLabel->setText(QObject::tr("Device %1").arg(name));
                    session->deviceNameLabel->show();
                }
                if (!system.isEmpty()) {
                    session->confirmedSystemName = true;
                    session->systemNameLabel->setText(system);
                    session->systemNameLabel->show();
                }
                updateOperatorStatus(session);
            });
    connect(session->worker, &tn5250::session::Worker::stoppedByUser, this, [this, session, workerTabOpen] {
        if (!workerTabOpen()) return;
        if (session->mcpControlled && m_mcpServer) {
            m_mcpServer->updateSessionStatus(session->mcpSessionId, mcp::McpConnectionState::Disconnected,
                                              QStringLiteral("Disconnected by user."));
        }
    });
    // Automatic reconnect after a dropped connection: show progress in the
    // status bar and let the startup script run again if the session wants it.
    connect(session->worker, &tn5250::session::Worker::reconnectScheduled, this,
        [this, session, startupScriptRan, workerTabOpen](int attempt, int maxAttempts, int delaySeconds) {
            if (!workerTabOpen()) return;
            session->reconnectPending = true;
            if (session->config.startupScriptOnReconnect())
                *startupScriptRan = false;
            const QString text = maxAttempts > 0
                ? QString("Connection lost - reconnecting in %1 s (attempt %2 of %3)")
                      .arg(delaySeconds).arg(attempt).arg(maxAttempts)
                : QString("Connection lost - reconnecting in %1 s (attempt %2)")
                      .arg(delaySeconds).arg(attempt);
            if (session->connectionStatus)
                session->connectionStatus->setStatusText(text);
            const int sessionIndex = m_sessions.indexOf(session);
            if (sessionIndex >= 0 && sessionIndex == m_activeIndex) {
                m_globalConnectionStatus->setStatusText(text);
                // Session > Disconnect cancels the pending reconnect
                m_disconnectAction->setEnabled(true);
            }
            if (session->sessionLogger)
                session->sessionLogger->logEvent(QString("[CONNECTION] %1").arg(text));
        });
    connect(session->worker, &tn5250::session::Worker::errorOccurred, this,
        [this, session, workerTabOpen](const QString &error) {
            if (!workerTabOpen()) return;
            logger::Logger::instance()->error(QString("Connection error: %1").arg(error));
            if (session->mcpControlled && m_mcpServer) {
                m_mcpServer->updateSessionStatus(session->mcpSessionId,
                                                  mcp::McpConnectionState::Failed, error);
                if (session->connectionStatus)
                    session->connectionStatus->setStatusText(error);
                const int sessionIndex = m_sessions.indexOf(session);
                if (sessionIndex >= 0 && sessionIndex == m_activeIndex)
                    m_globalConnectionStatus->setStatusText(error);
                return;
            }
            int idx = m_sessions.indexOf(session);
            if (idx >= 0 && idx != m_activeIndex) {
                m_tabWidget->setCurrentIndex(idx);
            }
            qt_ui_style::StyledMessageBox::warning(this, "Connection Error", error);
        });
    connect(session->parser, &tn5250::client::DecoderAdapter::pausedInputOverflow, this,
        [session, workerTabOpen] {
            if (workerTabOpen() && session->worker)
                QMetaObject::invokeMethod(session->worker, "stopForError", Qt::QueuedConnection,
                    Q_ARG(QString, QStringLiteral("Too much display traffic accumulated while a host PC command was running.")));
        });
    // Live and replay records share the same protocol metadata path.
    auto receiveRecord = [session, workerTabOpen](const QByteArray &bytes) {
        if (!workerTabOpen()) return;
        using State = tn5250::client::TN5250Client::ConnectionState;
        if (!session->parser || (!session->config.isReplay()
                                && session->connectionStatus->state() != State::Connected))
            return;
        if (session->sessionLogger)
            session->sessionLogger->logProtocolData(bytes.size(), true);
        session->parser->parseData(bytes);
    };
    connect(session->worker, &tn5250::session::Worker::appData,
            this, receiveRecord, Qt::QueuedConnection);
    if (auto *controls = session->replayControls) {
        connect(session->worker, &tn5250::session::Worker::replayLoaded, this,
            [session, workerTabOpen](const core::pcap::ReplaySession &capture) {
                if (!workerTabOpen()) return;
                if (session->replayControls)
                    session->replayControls->loadCapture(capture);
            });
        connect(controls, &ui::widgets::QReplayControls::recordReady,
                session->parser, receiveRecord);
        connect(controls, &ui::widgets::QReplayControls::resetRequested, this, [session] {
            session->parser->reset();
            session->commandHandler->resetStreamState();
            session->systemNameLabel->clear();
            session->displayWidget->resetReplayScreen(session->config.screenRows(), session->config.screenCols());
        });
        connect(controls, &ui::widgets::QReplayControls::rebuildingChanged,
                session->displayWidget, [display = session->displayWidget](bool rebuilding) {
                    display->setUpdatesEnabled(!rebuilding);
                });
        connect(controls, &ui::widgets::QReplayControls::statusChanged, this,
            [this, session](const QString &status) {
                if (session->connectionStatus) {
                    session->connectionStatus->setStatusText(
                        QStringLiteral("%1 — %2").arg(status, session->config.name()));
                    const int tab = m_sessions.indexOf(session);
                    if (tab >= 0 && tab == m_activeIndex)
                        m_globalConnectionStatus->setStatusText(session->connectionStatus->statusText());
                }
            });
    }
    session->config = m_currentSession;
    session->requestedDeviceName = config.deviceName();
    session->profileSnapshot = inheritedSnapshot ? *inheritedSnapshot : savedProfileJson(session);

    // Use session name for saved sessions, ip:port for CLI/unsaved
    QString tabDisplayName;
    if (!config.name().isEmpty()
        && config.name() != "Current Session"
        && config.name() != "Command Line Session") {
        tabDisplayName = config.name();
    } else {
        tabDisplayName = QString("%1:%2").arg(config.hostname()).arg(config.port());
    }

    QWidget *previousTab = m_tabWidget->currentWidget();
    // A reconnected tab goes back where it was, under the label it had
    int newIndex = reopened
                       ? m_tabWidget->insertTab(qBound(0, reopened->index, m_tabWidget->count()),
                                                session->container, reopened->label)
                       : m_tabWidget->addTab(session->container, tabDisplayName);
    addTabCloseButton(newIndex, session->container);
    m_sessions.insert(newIndex, session);
    // A tab an MCP client opens stays in the background when the user already
    // has a tab open, so it does not take the screen away from them (#413)
    const int previousIndex = m_tabWidget->indexOf(previousTab);
    // Not for a reconnected tab: it was the current one, and stays so
    if (session->mcpControlled && !reopened && previousIndex >= 0 && previousIndex < m_sessions.size() &&
        previousIndex != newIndex) {
        // The window-wide session and code page were set for the new tab
        // above; give them back to the tab that stays current. The later
        // refresh of the current tab keeps it that way.
        setActiveSession(previousIndex);
    } else {
        m_tabWidget->setCurrentIndex(newIndex);
        // Ensure m_activeIndex is set even if currentChanged didn't fire
        // (happens when addTab auto-selects the first tab before m_sessions is populated)
        if (m_activeIndex != newIndex)
            setActiveSession(newIndex);
    }

    // Set per-tab data for the custom McpTabStyle
    {
        QVariantMap tabData;
        tabData["mcp"] = session->mcpControlled;
        tabData["activity"] = false;
        m_tabWidget->tabBar()->setTabData(newIndex, tabData);
    }

    // MCP tab styling: themed border on content container only
    if (session->mcpControlled) {
        m_tabWidget->setTabToolTip(newIndex, "MCP session: " + session->mcpSessionId);
        session->container->setObjectName("mcpContainer");
        QString borderColor = ui::themes::ThemeManager::instance()
            .color("mcp.border.color", "#4a90d9");
        session->container->setStyleSheet(
            QString("#mcpContainer { border: 2px solid %1; }").arg(borderColor));
        // Add margins so the border doesn't overlap the content
        session->container->layout()->setContentsMargins(2, 2, 2, 2);
    }

    // Setup display size from session config
    session->displayWidget->setScreenSize(config.screenRows(), config.screenCols());

    // Apply terminal theme from session config
    {
        QString themeId = config.terminalThemeId();
        auto &mgr = ui::themes::TerminalThemeManager::instance();
        if (!mgr.hasTheme(themeId))
            themeId = ui::themes::TerminalThemeManager::defaultThemeId();
        applyThemeToSession(session, themeId);
    }

    if (reopened && reopened->history) {
        auto *display = session->displayWidget;
        display->setReadOnly(config.isReplay() || reopened->readOnly);
        display->setHotspotsEnabled(reopened->hotspots);
        display->setShowCursorRules(reopened->cursorRules);
        display->setShowFieldProtection(reopened->fieldProtection);
        display->setShowInputFields(reopened->inputFields);
        display->setShowCellGrid(reopened->cellGrid);
        // Keep archived screens available while starting the new connection live.
        *display->screenHistory() = *reopened->history;
    } else {
        auto *display = session->displayWidget;
        if (viewOptions.hotspots.has_value())
            display->setHotspotsEnabled(*viewOptions.hotspots);
        if (viewOptions.cursorRules.has_value())
            display->setShowCursorRules(*viewOptions.cursorRules);
        if (viewOptions.fieldProtection.has_value())
            display->setShowFieldProtection(*viewOptions.fieldProtection);
        if (viewOptions.inputFields.has_value())
            display->setShowInputFields(*viewOptions.inputFields);
        if (viewOptions.cellGrid.has_value())
            display->setShowCellGrid(*viewOptions.cellGrid);
    }

    // Match & Replace rules saved with the session (#462)
    applySavedMatchReplace(session);

    auto *display = session->displayWidget;
    display->setLinksEnabled(viewOptions.links.value_or(false));
    display->setLinkOpenConfirm(config.linkOpenConfirm());
    session->videoRecorder = new core::VideoRecorder(session->container);
    connect(display, &ui::widgets::Q5250ScreenWidget::screenContentsChanged,
            session->videoRecorder, &core::VideoRecorder::screenChanged);
    connect(display->screenBuffer(), &ui::widgets::ScreenBuffer::cursorMoved,
            session->videoRecorder, &core::VideoRecorder::screenChanged);
    connect(session->videoRecorder, &core::VideoRecorder::stopped, this,
            [this, session](const QString &path, const QString &error) {
                updateRecordingIndicator(session);
                if (!error.isEmpty())
                    showRecordingError(tr("Video Recording"), path, error);
            });
    display->setCaptureThemeTransform([this, display](ui::themes::TerminalTheme theme) {
        const auto *current = sessionForDisplay(display);
        return current ? current->themeOverrides.apply(std::move(theme)) : theme;
    });
    display->setRecordingToolHandler([this, display](const QString &name, const QJsonObject &args) {
        for (auto *candidate : m_sessions) {
            if (candidate->displayWidget == display)
                return agent::isVideoTool(name) ? runVideoTool(candidate, name, args)
                                                : runPcapTool(candidate, name, args);
        }
        return QJsonObject{{"error", "The session has closed."}};
    });
    display->setLocalPrintHandler([this, display](bool activate) {
        const auto *current = m_sessions.value(m_activeIndex);
        if (!current || current->displayWidget != display)
            return false;
        using State = tn5250::client::TN5250Client::ConnectionState;
        const auto state = current->connectionStatus->state();
        if (!current->config.isReplay() && state != State::Disconnected && state != State::Error)
            return false;
        if (activate && !m_headless) {
            // Let the key event finish before the printer dialog starts its event loop.
            QTimer::singleShot(0, display, [this, display] {
                if (m_displayWidget == display && !QApplication::activeModalWidget())
                    onPrintScreen();
            });
        }
        return true;
    });

    // Wire display input - per-session, routes directly to this session's worker
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::inputReady, this,
        [session](const QByteArray &data) {
            if (session->sessionLogger && data.size() >= 3)
                session->sessionLogger->logAIDKey(
                    QStringLiteral("0x%1").arg(static_cast<uint8_t>(data[2]), 2, 16, QLatin1Char('0')));
            if (session->worker) {
                QMetaObject::invokeMethod(session->worker, "sendInput",
                    Qt::QueuedConnection, Q_ARG(QByteArray, data));
            }
        });
    // RFC 1205 Help in Error State uses the HLP bit and a No-Op GDS record.
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::operatorHelpRequested, this,
        [session](const QByteArray &packedErrorCode) {
            if (session->sessionLogger)
                session->sessionLogger->logAIDKey(QStringLiteral("Error Help"));
            if (session->worker) {
                QMetaObject::invokeMethod(session->worker, "sendGDS", Qt::QueuedConnection,
                    Q_ARG(uint8_t, 0x01), Q_ARG(uint8_t, 0x00), Q_ARG(QByteArray, packedErrorCode));
            }
        });
    // RFC 1205 Test Request uses the TRQ bit in a No-Op GDS record.
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::testRequestRequested, this,
        [session]() {
            if (session->worker) {
                QMetaObject::invokeMethod(session->worker, "sendGDS", Qt::QueuedConnection,
                    Q_ARG(uint8_t, 0x02), Q_ARG(uint8_t, 0x00), Q_ARG(QByteArray, QByteArray()));
            }
        });
    // Attention key - telnet-level GDS(flags=0x40)
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::attentionRequested, this,
        [session]() {
            if (session->sessionLogger)
                session->sessionLogger->logAIDKey(QStringLiteral("Attention"));
            if (session->worker) {
                QMetaObject::invokeMethod(session->worker, "sendAttention",
                    Qt::QueuedConnection);
            }
        });
    // System Request - telnet-level GDS(flags=0x04)
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::systemRequestRequested, this,
        [session]() {
            if (session->sessionLogger)
                session->sessionLogger->logAIDKey(QStringLiteral("System Request"));
            if (session->worker) {
                QMetaObject::invokeMethod(session->worker, "sendSystemRequest",
                    Qt::QueuedConnection);
            }
        });

    // Update coordinates label font when the screen widget resizes
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::cellSizeChanged, this,
        [this, session]() {
            if (m_sessions.indexOf(session) != m_activeIndex) return;
            updateCursorCoordinatesFont();
        });

    connect(session->parser, &tn5250::client::DecoderAdapter::parsingStarted, this, [session] {
        session->presentationGeneration = session->connectionGeneration;
    });
    // Detect a sign-on label after the host's presentation is drawn, before
    // any asynchronous events can substitute a screen from another connection.
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::hostPresentationChanged,
            this, [session] {
        using State = tn5250::client::TN5250Client::ConnectionState;
        if (session->config.isReplay() || session->connectionStatus->state() != State::Connected ||
            session->presentationGeneration != session->connectionGeneration)
            return;
        if (!session->hostAvailable) {
            session->hostAvailable = true;
            updateOperatorStatus(session);
        }
        if (session->confirmedSystemName || !session->systemNameLabel->text().isEmpty())
            return;
        const auto *display = session->displayWidget;
        const auto *buf = display->screenBuffer();
        QStringList rows;
        for (int r = 0; r < qMin(buf->rows(), 8); ++r) {
            QByteArray row;
            row.reserve(buf->cols());
            for (int c = 0; c < buf->cols(); ++c)
                row.append(static_cast<char>(buf->displayedCharacter(r, c)));
            rows << display->codePage().toUnicode(row);
        }
        const QString systemName = core::signOnSystemName(rows);
        if (!systemName.isEmpty()) {
            session->systemNameLabel->setText(systemName);
            session->systemNameLabel->show();
        }
    });

    auto syncKeypad = [this, display = session->displayWidget] {
        if (display == m_displayWidget)
            updateKeypadActions();
    };
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::terminalStateChanged, this, syncKeypad);
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::historyViewChanged, this, syncKeypad);

    // Wire terminal state to status bar indicators
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::terminalStateChanged, this,
        [session]() { updateOperatorStatus(session); });

    // Wire history view changes
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::historyViewChanged, this,
        [this, session](int index, int total) {
            if (m_activeIndex >= 0 && m_sessions[m_activeIndex] == session)
                syncHistoryActions(session->displayWidget);
            if (!session->historyLabel) return;
            if (index < 0) {
                session->historyLabel->setText("");
            } else {
                session->historyLabel->setText(
                    QString("HISTORY %1/%2").arg(index + 1).arg(total));
            }
        });

    // Create per-session macro recorder and session logger
    session->macroRecorder = new core::MacroRecorder(session->container);
    session->sessionLogger = new core::SessionLogger(session->container);
    connect(session->sessionLogger, &core::SessionLogger::writeFailed, this,
            [this](const QString &path, const QString &error) {
                const Session *active = m_sessions.value(m_activeIndex, nullptr);
                m_sessionLoggingAction->setChecked(
                    active && active->sessionLogger && active->sessionLogger->isActive());
                auto *warning = new QMessageBox(QMessageBox::Warning, "Session Logging",
                    QString("Could not write the session log:\n%1\n\n%2").arg(path, error),
                    QMessageBox::Ok, this);
                warning->setTextFormat(Qt::PlainText);
                warning->setAttribute(Qt::WA_DeleteOnClose);
                warning->open();
            }, Qt::QueuedConnection);
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::displayedScreenRecorded,
            session->sessionLogger, &core::SessionLogger::logScreenTransition);
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::sessionKeyUsed,
            session->sessionLogger, &core::SessionLogger::logKeystroke);
    connect(session->worker, &tn5250::session::Worker::applicationBytesQueued,
            session->sessionLogger, [logger = session->sessionLogger](qsizetype bytes) {
                logger->logProtocolData(bytes, false);
            });
    // Reconnect keeps a running log going, appending to the same file
    if (reopened && !reopened->logPath.isEmpty())
        session->sessionLogger->start(reopened->logPath, reopened->logVerbosity);

    // Wire keyboard events to macro recorder for real-time capture
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::keyRecorded, this,
        [session](int key, Qt::KeyboardModifiers mods, const QString &text) {
            if (session->macroRecorder && session->macroRecorder->isRecording())
                session->macroRecorder->recordKeyPress(key, mods, text);
        });
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::logicalKeyRecorded, this,
        [session](core::MappedAction action) {
            if (session->macroRecorder && session->macroRecorder->isRecording())
                session->macroRecorder->recordKeyPress(0, Qt::NoModifier, {}, action);
        });
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::secretInputRecorded,
            session->macroRecorder, &core::MacroRecorder::recordSecretInput);
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::textInputRecorded,
            session->macroRecorder, [recorder = session->macroRecorder](const QString &text) {
                recorder->recordKeyPress(0, Qt::NoModifier, text);
            });
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::cursorPositionRecorded,
            session->macroRecorder, &core::MacroRecorder::recordCursorPosition);
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::aidKeyRecorded, this,
        [session](uint8_t aidByte) {
            if (session->macroRecorder && session->macroRecorder->isRecording())
                session->macroRecorder->recordAIDKey(aidByte);
        });

    // Wire hotspot activation - send AID key or type menu number
    connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::hotspotActivated, this,
        [session](const core::Hotspot &hotspot) {
            if (!session->displayWidget) return;
            // A hotspot sends an AID (or types an option and Enter): not in a
            // read-only session or while the keyboard is locked
            if (!session->displayWidget->acceptsInput(core::MappedAction::Enter)) return;
            if (hotspot.type == core::Hotspot::FunctionKey && hotspot.aidByte != 0) {
                QByteArray aid;
                aid.append(static_cast<char>(hotspot.aidByte));
                session->displayWidget->processEncodedInput(aid, true);
            } else if (hotspot.type == core::Hotspot::MenuItem && !hotspot.menuNumber.isEmpty()) {
                session->displayWidget->activateMenuOption(hotspot.menuNumber);
            }
        });

    // Refresh the active pointers now that the tab is wired. This is the new
    // tab, unless it is an MCP tab left in the background above.
    setActiveSession(m_tabWidget->currentIndex());

    // Create command handler for this session
    session->commandHandler = new ui::rendering::TN5250CommandHandler(session->container);
    session->commandHandler->setDisplayWidget(session->displayWidget);
    session->commandHandler->setSendToHostCallback(
        [session](const QByteArray &data) {
            if (session->worker && !session->config.isReplay()) {
                QMetaObject::invokeMethod(session->worker, "sendInput",
                    Qt::QueuedConnection, Q_ARG(QByteArray, data));
            }
        });
    session->commandHandler->setSendGDSCallback(
        [session](uint8_t flagsHi, uint8_t opcode, const QByteArray &payload) {
            if (session->worker && !session->config.isReplay()) {
                QMetaObject::invokeMethod(session->worker, "sendGDS",
                    Qt::QueuedConnection,
                    Q_ARG(uint8_t, flagsHi),
                    Q_ARG(uint8_t, opcode),
                    Q_ARG(QByteArray, payload));
            }
        });

    // STRPCCMD runner: per-session, owned by the command handler's parent so
    // it dies with the session container. Disabled by default — the host
    // cannot run anything on the workstation unless the user explicitly
    // enabled it in session settings.
    session->commandRunner = new core::CommandRunner(session->container);
    // The handler dispatches on the STRPCCMD policy; the runner itself stays
    // disabled here and is enabled per-call in the AllowWithPrompt /
    // AllowAlways branches. This keeps the policy as the single source of
    // truth and prevents accidental "enabled but no policy" states.
    session->commandHandler->setCommandRunner(session->commandRunner);
    session->commandHandler->setCodePage(session->config.codePage());
    session->displayWidget->setCodePage(session->config.codePage());
    session->commandHandler->setHostname(session->config.hostname());
    session->commandHandler->setDialogParent(session->container);
    session->commandHandler->setPcCommandPolicy(session->config.pcCommandPolicy());
    // Nobody answers STRPCCMD dialogs on a session MCP drives or a replay
    session->commandHandler->setUnattended(session->mcpControlled || config.isReplay());
    if (config.isReplay()) {
        session->commandHandler->setReplayMode(config.replayGeometryOverride()
            ? QSize(config.screenCols(), config.screenRows()) : QSize());
    }

    session->commandHandler->connectDecoder(session->parser);
    if (session->mcpControlled && m_mcpServer) {
        const auto markFirstDisplay = [this, session, workerTabOpen] {
            using State = tn5250::client::TN5250Client::ConnectionState;
            if (workerTabOpen() && session->connectionStatus->state() == State::Connected &&
                session->presentationGeneration == session->connectionGeneration)
                m_mcpServer->onFirstDisplayReceived(session->mcpSessionId);
        };
        connect(session->commandHandler, &ui::rendering::TN5250CommandHandler::hostDisplayCommitted,
                this, markFirstDisplay);
        connect(session->displayWidget, &ui::widgets::Q5250ScreenWidget::hostPresentationChanged,
                this, markFirstDisplay);
        connect(session->commandHandler, &ui::rendering::TN5250CommandHandler::hostDisplayCommitted,
                this, [this, session, workerTabOpen] {
            if (m_mcpServer && workerTabOpen())
                m_mcpServer->onHostDisplayCommitted(session->mcpSessionId);
        });
    }

    // Notify MCP server that the session tab is ready
    if (session->mcpControlled && m_mcpServer) {
        m_mcpServer->onSessionCreated(session->mcpSessionId, session->displayWidget);
    }

    // Start the session thread (which triggers the worker start)
    session->thread->start();
    // Status indicator will be updated via worker stateChanged signal
    updateEmptyState();
    // Opening the optional agent panel must leave keyboard input with the terminal.
    if (m_activeIndex == newIndex && session->agentPanel && !session->agentPanel->isHidden())
        session->displayWidget->setFocus();
}

void MainWindow::refreshAgentProviders() {
    auto &cfg = agent::AgentConfig::instance();
    cfg.load();
    for (Session *session : m_sessions) {
        if (!session->agentPanel) continue;
        session->agentPanel->refreshProviderSettings();
    }
}

void MainWindow::persistViewOption(session::SessionViewOption option, bool enabled) {
    if (m_activeIndex < 0 || m_activeIndex >= m_sessions.size())
        return;

    auto *session = m_sessions[m_activeIndex];
    session->config.setViewOption(option, enabled);
    m_currentSession.setViewOption(option, enabled);

    const QString name = session->config.name();
    if (session->mcpControlled || session->config.isReplay() || name.isEmpty() ||
        name == "Current Session" || name == "Command Line Session")
        return;

    session::SessionManager manager;
    session::SessionConfig saved;
    if (!manager.loadSession(name, saved))
        return;

    // Apply just this toggle to the current profile. A second tab or the
    // Connect dialog may have changed another preference since this tab opened.
    const auto snapshot = QJsonDocument(saved.toJson()).toJson(QJsonDocument::Compact);
    saved.setViewOption(option, enabled);
    if (manager.saveSession(saved) && snapshot == session->profileSnapshot)
        session->profileSnapshot = QJsonDocument(saved.toJson()).toJson(QJsonDocument::Compact);
}

void MainWindow::onToggleCursorRules() {
    if (m_displayWidget) {
        m_displayWidget->toggleCursorRules();
        m_cursorRulesAction->setChecked(m_displayWidget->showCursorRules());
        persistViewOption(&session::SessionViewOptions::cursorRules, m_displayWidget->showCursorRules());
    }
}

void MainWindow::onToggleLinks() {
    if (!m_displayWidget)
        return;
    const bool enabled = m_linksAction->isChecked();
    m_displayWidget->setLinksEnabled(enabled);
    persistViewOption(&session::SessionViewOptions::links, enabled);
}

void MainWindow::onToggleFieldProtection() {
    if (m_displayWidget) {
        m_displayWidget->toggleFieldProtection();
        m_showFieldProtectionAction->setChecked(m_displayWidget->showFieldProtection());
        persistViewOption(&session::SessionViewOptions::fieldProtection, m_displayWidget->showFieldProtection());
    }
}

void MainWindow::onToggleInputFields() {
    if (m_displayWidget) {
        m_displayWidget->toggleInputFields();
        m_showInputFieldsAction->setChecked(m_displayWidget->showInputFields());
        persistViewOption(&session::SessionViewOptions::inputFields, m_displayWidget->showInputFields());
    }
}

void MainWindow::onToggleCellGrid() {
    if (m_displayWidget) {
        m_displayWidget->toggleCellGrid();
        m_showCellGridAction->setChecked(m_displayWidget->showCellGrid());
        persistViewOption(&session::SessionViewOptions::cellGrid, m_displayWidget->showCellGrid());
    }
}

void MainWindow::onGddmCanvasOpacityChanged(int percent) {
    const int boundedPercent = qBound(0, percent, 100);
    m_gddmCanvasOpacity = boundedPercent / 100.0;

    QSettings settings;
    settings.setValue("Display/gddmCanvasOpacity", boundedPercent);

    for (Session *session : m_sessions) {
        if (session && session->displayWidget) {
            session->displayWidget->setGddmGraphicsOpacity(m_gddmCanvasOpacity);
        }
    }
}

/**
 * Schedule an automatic connection with a short delay.
 *
 * Useful on application startup to let the UI settle before connecting.
 *
 * @param config Session configuration to use for connecting.
 */
void MainWindow::autoConnect(const session::SessionConfig &config) {
    // Connect after a short delay to ensure UI is ready
    QTimer::singleShot(100, this, [this, config]() {
        if (m_headless)
            m_mcpServer->openSession(config);
        else
            connectToServer(config);
    });
}

// handleTN5250Command, handleStructuredField, handleRawScreenData
// are now in ui::rendering::TN5250CommandHandler

/**
 * Update the coordinates label with the current cursor position.
 *
 * Reads the screen buffer cursor, converts to 1-based row/column, and updates
 * the per-tab footer label.
 */
void MainWindow::updateCursorCoordinates() {
    if (!m_displayWidget || !m_displayWidget->screenBuffer() ||
        !m_cursorCoordinates) {
        return;
    }

    // Update font to match display widget (in case it changed due to resize)
    updateCursorCoordinatesFont();

    m_cursorCoordinates->setText(m_displayWidget->cursorPositionText());
}

/**
 * Keep the coordinates label font in sync with the display widget.
 *
 * Ensures the label uses the display font and reserves enough space for the
 * largest expected coordinate text.
 */
void MainWindow::updateCursorCoordinatesFont() {
    if (!m_displayWidget || !m_cursorCoordinates) {
        return;
    }

    // Use the BASE (unscaled) theme font rather than the scaled rendering font.
    // A QLabel's sizeHint depends on its font metrics, so using scaledFont() makes
    // the footer's sizeHint grow/shrink as the terminal resizes — which in turn
    // resizes the terminal view, recomputes the cell size, and re-emits
    // cellSizeChanged. That positive-feedback loop produced the ±3px resize
    // oscillation observed in fullscreen. The base font is stable across resizes,
    // so the footer layout no longer oscillates.
    QFont displayFont = m_displayWidget->baseFont();
    if (m_cursorCoordinates->font() != displayFont) {
        m_cursorCoordinates->setFont(displayFont);
    }
}

/**
 * Sets the View, Scripts and Tools items that toggle per-session state to
 * the given session's state (checked or not), or disables them when no
 * session is open: their handlers act on the active session only.
 */
void MainWindow::syncSessionActions(Session *s) {
    updateKeypadActions();
    auto *display = s ? s->displayWidget : nullptr;
    syncHistoryActions(display);
    m_printScreenAction->setEnabled(display != nullptr);
    auto set = [](QAction *action, bool enabled, bool checked) {
        if (!action) return;
        action->setEnabled(enabled);
        action->setChecked(enabled && checked);
    };
    set(m_hotspotsAction, display, display && display->hotspotsEnabled());
    m_mcpReadOnlyAction->setEnabled(display && !s->config.isReplay());
    m_mcpReadOnlyAction->setChecked(display && display->isReadOnly());
    if (m_terminalZoomInAction) m_terminalZoomInAction->setEnabled(s != nullptr);
    if (m_terminalZoomOutAction) m_terminalZoomOutAction->setEnabled(s != nullptr);
    if (m_terminalZoomResetAction) m_terminalZoomResetAction->setEnabled(s != nullptr);
    set(m_historyExportAction, display, false);
    set(m_historyImportAction, display, false);
    set(m_cursorRulesAction, display, display && display->showCursorRules());
    set(m_linksAction, display, display && display->linksEnabled());
    set(m_scanBarcodeAction, display && !display->isReadOnly(), false);
    set(m_showFieldProtectionAction, display, display && display->showFieldProtection());
    set(m_showInputFieldsAction, display, display && display->showInputFields());
    set(m_showCellGridAction, display, display && display->showCellGrid());
    using State = tn5250::client::TN5250Client::ConnectionState;
    const bool canRecordPcap = display && !s->config.isReplay()
        && s->connectionStatus && s->connectionStatus->state() == State::Connected;
    set(m_pcapRecordingAction, canRecordPcap, canRecordPcap && s->pcapRecording);
    const bool canRecordVideo = display && s->videoRecorder && s->connectionStatus
        && s->connectionStatus->state() == State::Connected;
    set(m_videoRecordingAction, canRecordVideo, canRecordVideo && s->videoRecorder->active());
    set(m_sessionLoggingAction, s, s && s->sessionLogger && s->sessionLogger->isActive());
    set(m_matchReplaceEnableAction, s, s && s->matchReplace && s->matchReplace->isEnabled());
    set(m_scriptRecordAction, s, s && s->macroRecorder && s->macroRecorder->isRecording());
    // MCP-controlled sessions have no agent panel
    set(m_agentPanelAction, s && s->agentPanel, s && s->agentPanel && !s->agentPanel->isHidden());
    if (m_scriptStopAction) {
        // Stop applies while recording, playing a macro or running a script
        m_scriptStopAction->setEnabled(
            s && ((s->macroRecorder && (s->macroRecorder->isRecording() || s->macroRecorder->isPlaying()))
                  || (s->scriptExecutor && s->scriptExecutor->isRunning())));
    }
}

/**
 * Update convenience pointers and UI to target the session at index.
 *
 * @param index Index in the sessions vector, or -1 to clear active state.
 */
void MainWindow::setActiveSession(int index) {
    auto *s = m_sessions.value(index);
    const bool printerSelected = s && !s->displayWidget;
    m_globalConnectionStatus->setVisible(!printerSelected);
    if (!s || printerSelected) {
        m_activeIndex = -1;
        m_displayWidget = nullptr;
        m_parser = nullptr;
        m_cursorCoordinates = nullptr;
        if (printerSelected)
            m_currentSession = s->config;
        m_currentSession.setReplayPcapFile({});
        m_connected = false;
        m_disconnectAction->setEnabled(false);
        m_reconnectAction->setEnabled(false);
        m_duplicateAction->setEnabled(false);
        m_saveSessionAction->setEnabled(false);
        m_saveSessionAsAction->setEnabled(false);
        m_copyGuidAction->setEnabled(false);
        m_sessionLogsAction->setEnabled(false);
        // Reset global status to disconnected when no session is active
        m_globalConnectionStatus->setState(tn5250::client::TN5250Client::ConnectionState::Disconnected);
        m_globalConnectionStatus->setStatusText("Not connected");
        syncSessionActions(nullptr);
        return;
    }
    m_activeIndex = index;
    m_displayWidget = s->displayWidget;
    m_parser = s->parser;
    m_cursorCoordinates = s->coordinatesLabel;
    m_currentSession = s->config;
    core::EBCDIC::setCodePage(s->config.codePage());
    // Sync menu actions with this session's actual connection state
    auto state = s->connectionStatus->state();
    bool connected = (state == tn5250::client::TN5250Client::ConnectionState::Connected
                   || state == tn5250::client::TN5250Client::ConnectionState::Negotiating);
    m_connected = connected;
    m_disconnectAction->setEnabled(connected || s->reconnectPending);
    m_reconnectAction->setEnabled(true);
    m_duplicateAction->setEnabled(true);
    m_saveSessionAction->setEnabled(true);
    m_saveSessionAsAction->setEnabled(true);
    m_copyGuidAction->setEnabled(true);
    m_sessionLogsAction->setEnabled(true);
    // Sync global bottom-bar status from active session
    m_globalConnectionStatus->setState(state);
    m_globalConnectionStatus->setStatusText(s->connectionStatus->statusText());
    syncSessionActions(s);
    updateCursorCoordinatesFont();
    updateCursorCoordinates();
}

void MainWindow::adjustTerminalZoom(Session *s, int steps) {
    const int previous = s->config.terminalZoomPercent();
    const int percent = steps == 0 ? session::SessionConfig::kDefaultTerminalZoom
                                   : previous + steps * 10;
    s->config.setTerminalZoomPercent(percent);
    const int zoom = s->config.terminalZoomPercent();
    if (zoom == previous)
        return;

    s->terminalView->setZoomPercent(zoom);
    if (m_activeIndex >= 0 && m_sessions[m_activeIndex] == s)
        m_currentSession.setTerminalZoomPercent(zoom);

    // Update only the preference, preserving other edits to the saved profile.
    const QString name = s->config.name();
    if (!s->config.replayPcapFile().isEmpty() || name.isEmpty()
        || name == "Current Session" || name == "Command Line Session")
        return;
    session::SessionManager manager;
    session::SessionConfig saved;
    if (manager.loadSession(name, saved)) {
        const auto before = QJsonDocument(saved.toJson()).toJson(QJsonDocument::Compact);
        saved.setTerminalZoomPercent(zoom);
        if (manager.saveSession(saved) && before == s->profileSnapshot)
            s->profileSnapshot = QJsonDocument(saved.toJson()).toJson(QJsonDocument::Compact);
    }
}

ui::themes::TerminalTheme MainWindow::SessionThemeOverrides::apply(ui::themes::TerminalTheme theme) const {
    using Theme = ui::themes::TerminalTheme;
    if (backgroundColor.isValid())
        theme.backgroundColor = backgroundColor;
    if (backgroundImage) {
        theme.backgroundMode = backgroundImage->isEmpty() ? Theme::Color : Theme::Image;
        theme.backgroundImageData = *backgroundImage;
        theme.backgroundImagePath.clear();
        theme.backgroundImageLayout = imageLayout;
    }
    theme.backgroundImageOpacity = imageOpacity.value_or(theme.backgroundImageOpacity);
    theme.screenBackgroundOpacity = screenOpacity.value_or(theme.screenBackgroundOpacity);
    theme.crtEffectEnabled = crtEnabled.value_or(theme.crtEffectEnabled);
    theme.crtScanlineIntensity = scanlines.value_or(theme.crtScanlineIntensity);
    theme.crtGlowRadius = glow.value_or(theme.crtGlowRadius);
    theme.crtCurvature = curvature.value_or(theme.crtCurvature);
    theme.crtPhosphorBloom = bloom.value_or(theme.crtPhosphorBloom);
    return theme;
}

MainWindow::Session *MainWindow::sessionForDisplay(const ui::widgets::Q5250ScreenWidget *display) const {
    for (auto *session : m_sessions) {
        if (session->displayWidget == display)
            return session;
    }
    return nullptr;
}

ui::themes::TerminalTheme MainWindow::effectiveTerminalTheme(const Session *session) const {
    const auto &overrides = session->themeOverrides;
    if (overrides.fileTheme)
        return overrides.apply(*overrides.fileTheme);
    auto &manager = ui::themes::TerminalThemeManager::instance();
    auto theme = manager.resolvedTheme(session->config.terminalThemeId());
    if (theme.id.isEmpty())
        theme = manager.resolvedTheme(manager.defaultThemeId());
    return overrides.apply(std::move(theme));
}

void MainWindow::refreshSessionTheme(Session *session) {
    applyTerminalTheme(session, effectiveTerminalTheme(session));
}

void MainWindow::applyThemeToSession(Session *session, const QString &themeId) {
    auto &manager = ui::themes::TerminalThemeManager::instance();
    if (!manager.hasTheme(themeId))
        return;
    session->config.setTerminalThemeId(themeId);
    session->themeOverrides.fileTheme.reset();
    session->themeOverrides.filePath.clear();
    session->themeOverrides.userThemeId.clear();
    refreshSessionTheme(session);
}

void MainWindow::applyTerminalTheme(Session *session, const ui::themes::TerminalTheme &theme) {
    if (session->terminalView)
        session->terminalView->applyTerminalTheme(theme);
    session->bgImage = session->displayWidget->currentCaptureStyle().backgroundImage();
    session->bgImageLayout = theme.backgroundImageLayout;
    session->bgImageOpacity = theme.backgroundImageOpacity;
    session->terminalBackground = theme.adjustColor(theme.backgroundColor);

    // Container transparency when background image is active
    const bool hasBgImage = !session->bgImage.isNull() && theme.screenBackgroundOpacity < 1.0;
    session->terminalContainer->setAttribute(Qt::WA_TranslucentBackground, hasBgImage);
    session->terminalContainer->setAutoFillBackground(false);
    session->terminalContainer->update();

    QColor bgWithAlpha = session->terminalBackground;
    if (hasBgImage)
        bgWithAlpha.setAlphaF(theme.screenBackgroundOpacity);
    QString bgRgba = hasBgImage
        ? QString("rgba(%1,%2,%3,%4)")
              .arg(bgWithAlpha.red()).arg(bgWithAlpha.green())
              .arg(bgWithAlpha.blue()).arg(bgWithAlpha.alphaF(), 0, 'f', 2)
        : session->terminalBackground.name(QColor::HexRgb);
    if (session->statusBar) {
        session->statusBar->setStyleSheet(
            QString("background-color: %1;").arg(bgRgba));
        session->statusBar->setAttribute(Qt::WA_TranslucentBackground, hasBgImage);
    }

    // Footer indicator colors: use explicit theme value, falling back to protocol colors
    // Apply brightness/saturation adjustment so footer matches the terminal screen
    using TT = ui::themes::TerminalTheme;
    QColor kbdColor   = theme.adjustColor(TT::resolveFooterColor(theme.footerKbdStateColor,   theme.colorYellow));
    QColor sysColor   = theme.adjustColor(TT::resolveFooterColor(theme.footerSystemNameColor, theme.colorCyan));
    QColor histColor  = theme.adjustColor(TT::resolveFooterColor(theme.footerHistoryColor,    QColor("#ffa500")));
    QColor macroColor = theme.adjustColor(TT::resolveFooterColor(theme.footerMacroColor,      theme.colorRed));
    QColor coordColor = theme.adjustColor(TT::resolveFooterColor(theme.footerCoordinatesColor, theme.colorWhite));

    if (session->kbdStateLabel) {
        session->kbdStateLabel->setStyleSheet(
            QString("color: %1; background-color: %2; padding: 0px 4px;")
                .arg(kbdColor.name(QColor::HexRgb), bgRgba));
    }
    for (auto *label : {session->systemNameLabel, session->deviceNameLabel, session->codePageLabel}) {
        label->setStyleSheet(QString("color: %1; background-color: %2;")
                                 .arg(sysColor.name(QColor::HexRgb), bgRgba));
    }
    session->tlsDetailsButton->setStyleSheet(QString("color: %1;").arg(sysColor.name(QColor::HexRgb)));
    session->tlsDetailsButton->setIcon(tlsLockIcon(sysColor));
    if (session->historyLabel) {
        session->historyLabel->setStyleSheet(
            QString("color: %1; background-color: %2; padding: 0px 4px;")
                .arg(histColor.name(QColor::HexRgb), bgRgba));
    }
    if (session->macroLabel) {
        session->macroLabel->setStyleSheet(
            QString("color: %1; background-color: %2; padding: 0px 4px; font-weight: bold;")
                .arg(macroColor.name(QColor::HexRgb), bgRgba));
    }
    if (session->coordinatesLabel) {
        session->coordinatesLabel->setStyleSheet(
            QString("color: %1; background-color: %2; padding: 0px;")
                .arg(coordColor.name(QColor::HexRgb), bgRgba));
    }
    if (session->connectionStatus) {
        session->connectionStatus->setTextColor(
            theme.adjustColor(TT::resolveFooterColor(theme.footerCoordinatesColor, theme.colorGreen)));
    }
    // CRT overlay applies to the entire tab
    if (session->crtOverlay) {
        session->crtOverlay->setScanlineIntensity(theme.crtScanlineIntensity);
        session->crtOverlay->setGlowRadius(theme.crtGlowRadius);
        session->crtOverlay->setGlowColor(theme.adjustColor(theme.colorGreen));
        session->crtOverlay->setCurvature(theme.crtCurvature);
        session->crtOverlay->setPhosphorBloom(theme.crtPhosphorBloom);
        session->crtOverlay->setEnabled(theme.crtEffectEnabled);
        session->crtOverlay->setGeometry(session->terminalContainer->rect());
        session->crtOverlay->raise();
        if (session->replayControls)
            session->replayControls->raise();
    }

    // Update tab tooltip to show theme name
    int idx = m_sessions.indexOf(session);
    if (idx >= 0) {
        QString host = session->config.hostname();
        m_tabWidget->setTabToolTip(idx,
            QString("%1 - Theme: %2").arg(host.isEmpty() ? "Session" : host,
                                           theme.displayName));
    }
}


void MainWindow::resizeEvent(QResizeEvent *event) {
    MainWindowBase::resizeEvent(event);
    m_resizeLogTimer.start(); // Debounce: log only after resizing stops
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event) {
    if (event->mimeData()->hasUrls()) {
        for (const QUrl &url : event->mimeData()->urls()) {
            QString path = url.toLocalFile();
            if (path.endsWith(".5250theme", Qt::CaseInsensitive)
                || path.endsWith(".json", Qt::CaseInsensitive)) {
                event->acceptProposedAction();
                return;
            }
        }
    }
}

void MainWindow::dropEvent(QDropEvent *event) {
    auto &mgr = ui::themes::TerminalThemeManager::instance();
    int imported = 0;
    for (const QUrl &url : event->mimeData()->urls()) {
        QString path = url.toLocalFile();
        if (path.endsWith(".5250theme", Qt::CaseInsensitive)
            || path.endsWith(".json", Qt::CaseInsensitive)) {
            if (mgr.importTheme(path)) {
                ++imported;
            }
        }
    }
    if (imported > 0) {
        qt_ui_style::StyledMessageBox::information(this, "Import Theme",
            QString("Imported %1 theme(s) successfully.").arg(imported));
    }
}

/**
 * Intercept context menu events on the tab bar to support per-tab actions.
 *
 * @param obj   The watched object.
 * @param event The incoming event.
 * @return true if the event was handled, false to propagate.
 */
bool MainWindow::eventFilter(QObject *obj, QEvent *event) {
    // BaseFramelessWindow installs an application-wide filter so resize
    // gestures also work over child widgets. Events can therefore arrive
    // before setupUI() has created the tab widget.
    if (!m_tabWidget) {
        return MainWindowBase::eventFilter(obj, event);
    }

    // Resize CRT overlay to match tab container; repaint bg image
    if (event->type() == QEvent::Resize) {
        for (auto *s : m_sessions) {
            if (obj == s->terminalContainer) {
                if (s->crtOverlay) {
                    s->crtOverlay->setGeometry(s->terminalContainer->rect());
                    s->crtOverlay->raise();
                    if (s->replayControls)
                        s->replayControls->raise();
                }
                break;
            }
        }
    }
    if (event->type() == QEvent::Paint) {
        for (auto *session : m_sessions) {
            if (obj == session->terminalContainer && session->terminalBackground.isValid()) {
                QPainter painter(session->terminalContainer);
                const auto bounds = session->terminalContainer->rect();
                painter.fillRect(bounds, session->terminalBackground);
                ui::themes::paintTerminalBackgroundImage(painter, bounds, session->bgImage,
                    session->bgImageLayout, session->bgImageOpacity);
                break;
            }
        }
    }
    // Middle-click on a tab to close it
    if (obj == m_tabWidget->tabBar() && event->type() == QEvent::MouseButtonRelease) {
        QMouseEvent *me = static_cast<QMouseEvent *>(event);
        if (me->button() == Qt::MiddleButton) {
            int tabIndex = m_tabWidget->tabBar()->tabAt(me->pos());
            if (tabIndex >= 0) {
                onCloseTabRequested(tabIndex);
                return true;
            }
        }
    }
    if (obj == m_tabWidget->tabBar() && event->type() == QEvent::ContextMenu) {
        QContextMenuEvent *ce = static_cast<QContextMenuEvent *>(event);
        int tabIndex = m_tabWidget->tabBar()->tabAt(ce->pos());
        if (tabIndex >= 0) {
            QMenu menu(this);
            QAction *rename = menu.addAction(tr("Rename Tab…"));

            // Theme submenu in context menu
            QMenu *themeSubMenu = nullptr;
            if (m_sessions.value(tabIndex) && m_sessions[tabIndex]->displayWidget) {
                themeSubMenu = menu.addMenu("Theme");
                auto &mgr = ui::themes::TerminalThemeManager::instance();
                QString curId = m_sessions[tabIndex]->config.terminalThemeId();
                for (const QString &id : mgr.availableThemes()) {
                    ui::themes::TerminalTheme t = mgr.theme(id);
                    // Color swatch icon
                    QPixmap swatch(16, 16);
                    swatch.fill(t.backgroundColor);
                    QPainter sp(&swatch);
                    sp.setPen(Qt::NoPen);
                    sp.setBrush(t.colorGreen);
                    sp.drawRect(4, 4, 8, 8);
                    sp.end();

                    QString label = t.displayName;
                    QAction *a = themeSubMenu->addAction(QIcon(swatch), label);
                    a->setData(id);
                    a->setCheckable(true);
                    a->setChecked(id == curId);
                }
            }

            menu.addSeparator();
            QAction *close = menu.addAction("Close");
            // A tab can be closed or moved while the context menu is open.
            const QPointer<QWidget> targetTab = m_tabWidget->widget(tabIndex);
            QAction *chosen = menu.exec(ce->globalPos());
            const int targetIndex = targetTab ? m_tabWidget->indexOf(targetTab) : -1;
            if (chosen == rename) {
                onRenameTabRequested(targetIndex);
            } else if (chosen == close) {
                onCloseTabRequested(targetIndex);
            } else if (themeSubMenu && chosen && chosen->parent() == themeSubMenu) {
                // Theme was chosen from context menu
                QString themeId = chosen->data().toString();
                if (!themeId.isEmpty() && targetIndex >= 0 && targetIndex < m_sessions.size()) {
                    Session *target = m_sessions[targetIndex];
                    applyThemeToSession(target, themeId);
                    persistThemeChoice(target);
                    if (targetIndex == m_activeIndex) {
                        m_currentSession.setTerminalThemeId(themeId);
                    }
                }
            }
            return true;
        }
    }
    return MainWindowBase::eventFilter(obj, event);
}

// onClearScreenRequested, onKeyboardUnlockRequested, onControlCharactersReceived,
// processDeferredCC2, onSohReceived, onRollRequested, onWriteErrorCode
// are now in ui::rendering::TN5250CommandHandler

// onClearScreenAlternateRequested, onClearFormatTableRequested
// are now in ui::rendering::TN5250CommandHandler

/**
 * Show or hide the empty-state placeholder when there are no tabs.
 *
 * Also refreshes the quick-open dropdown when the placeholder is visible.
 */
void MainWindow::updateEmptyState() {
    bool hasTabs = !m_sessions.isEmpty();
    m_tabWidget->setVisible(hasTabs);
    m_emptyPlaceholder->setVisible(!hasTabs);
    if (!hasTabs && m_emptyOpenCombo) {
        fillSessionsCombo(m_emptyOpenCombo, "(Open saved session)");
    }
}

/**
 * Rebuild the "Open saved session" submenu with current sessions list.
 *
 * Populates actions that, when triggered, open the corresponding session.
 */
void MainWindow::rebuildQuickOpenMenu() {
    if (!m_quickOpenMenu)
        return;
    m_quickOpenMenu->clear();
    session::SessionManager mgr(this);
    QStringList sessions = mgr.listSessions();
    sessions.sort(Qt::CaseInsensitive);
    if (sessions.isEmpty()) {
        QAction *none = m_quickOpenMenu->addAction("(No saved sessions)");
        none->setEnabled(false);
        return;
    }
    for (const QString &name : sessions) {
        QAction *a = m_quickOpenMenu->addAction(name);
        a->setData(name);
    }
}

// renderTN5250Stream is now in ui::rendering::TN5250StreamRenderer
// buildFieldResponse is now in ui::rendering::TN5250CommandHandler

/**
 * Populate a QComboBox with the list of saved sessions.
 *
 * @param combo        Target combo box to fill.
 * @param placeholder  First item text shown when no session is chosen.
 */
void MainWindow::fillSessionsCombo(QComboBox *combo, const QString &placeholder) {
    if (!combo)
        return;
    QString current = combo->currentText();
    combo->blockSignals(true);
    combo->clear();
    combo->addItem(placeholder);
    session::SessionManager mgr(this);
    QStringList sessions = mgr.listSessions();
    sessions.sort(Qt::CaseInsensitive);
    for (const QString &name : sessions) {
        combo->addItem(name);
    }
    int idx = combo->findText(current);
    if (idx >= 0) {
        combo->setCurrentIndex(idx);
    } else {
        combo->setCurrentIndex(0);
    }
    combo->blockSignals(false);
}
