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

#include "version.h"
#include "agent/config.h"
#include "agent/tool_definitions.h"
#include "core/keyboard_mapping.h"
#include "logger/logger.h"
#include "session/config.h"
#include "session/manager.h"
#include "ui/main_window.h"
#include "ui/rendering/pcap_video_job.h"
#include "ui/themes/manager.h"
#include "ui/themes/app_theme_setting.h"
#include "ui/themes/font_loader.h"
#include "ui/themes/terminal_theme_manager.h"
#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStandardPaths>
#include <QStyleFactory>
#include <QTimer>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// On Windows GUI apps (WinMain), stdout/stderr are not connected to any
// console.  If launched from cmd.exe or PowerShell, attach to the parent
// console so qDebug/qInfo output is visible.  Otherwise allocate a new one.
static void attachWindowsConsole(bool allocate = true) {
#ifdef Q_OS_WIN
    if (AttachConsole(ATTACH_PARENT_PROCESS) || (allocate && AllocConsole())) {
        FILE *f = nullptr;
        if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_CHAR)
            freopen_s(&f, "CONOUT$", "w", stdout);
        if (GetFileType(GetStdHandle(STD_ERROR_HANDLE)) == FILE_TYPE_CHAR)
            freopen_s(&f, "CONOUT$", "w", stderr);
    }
#else
    Q_UNUSED(allocate);
#endif
}

// Reports a command-line error on stderr and returns the exit status. The
// message is printed as is (Logger output goes through qCritical, which
// quotes it, and is hidden unless -d is given), and on Windows a console is
// attached first when stderr is not already redirected, since a GUI app has
// none.
static int commandLineError(const QString &message) {
#ifdef Q_OS_WIN
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (err == nullptr || err == INVALID_HANDLE_VALUE)
        attachWindowsConsole(false);
#endif
    std::fprintf(stderr, "5250ng: %s\n", qPrintable(message));
    std::fflush(stderr);
    return 1;
}

int main(int argc, char *argv[]) {
    bool headless = false;
    bool offlineVideo = false;
    bool platformOverride = false;
    bool informationOnly = false;
    // Qt selects its platform before QCommandLineParser processes the app's
    // options. Detect the documented switch before constructing QApplication.
    for (int i = 1; i < argc && std::strcmp(argv[i], "--") != 0; ++i) {
        const QByteArrayView arg(argv[i]);
        headless |= arg == "--headless";
        informationOnly |= arg == "--help" || arg == "-h" || arg == "--help-all"
            || arg == "--version" || arg == "-v";
        offlineVideo |= arg == "--render-pcap" || arg.startsWith("--render-pcap=");
        platformOverride |= arg == "-platform" || arg == "--platform"
            || arg.startsWith("-platform=") || arg.startsWith("--platform=");
        if (arg == "--host" || arg == "-H" || arg == "--port" || arg == "-p"
            || arg == "--load-session-from-name" || arg == "-s"
            || arg == "--load-session-from-file" || arg == "-f"
            || arg == "--replay-pcap" || arg == "--mcp-server-port"
            || arg == "--render-pcap" || arg == "--output" || arg == "--width" || arg == "--height"
            || arg == "--stream" || arg == "--max-idle" || arg == "--theme")
            ++i;
    }
    const bool offscreen = headless || offlineVideo;
    if (offscreen) {
        attachWindowsConsole(false);
        if (platformOverride)
            return commandLineError(offlineVideo ? "--render-pcap selects the Qt platform automatically"
                                                 : "--headless selects the Qt platform automatically");
        qputenv("QT_QPA_PLATFORM", "offscreen");
        qputenv("QT_QPA_OFFSCREEN_NO_GLX", "1");
#ifdef Q_OS_WIN
        qputenv("QT_COMMAND_LINE_PARSER_NO_GUI_MESSAGE_BOXES", "1");
#endif
    }

    // Qt's built-in help and version options exit before creating a window.
    // On Linux they still need a platform plugin for QApplication itself.
#if defined(Q_OS_LINUX)
    if (informationOnly && !platformOverride && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
        qputenv("QT_QPA_OFFSCREEN_NO_GLX", "1");
    }
#else
    Q_UNUSED(informationOnly);
#endif

    QApplication app(argc, argv);
    if (offscreen)
        app.setQuitOnLastWindowClosed(false);

    // Force Fusion style for cross-platform visual consistency
    app.setStyle(QStyleFactory::create("Fusion"));

    // Register uint8_t for queued signal/slot connections (used by sendGDS)
    qRegisterMetaType<uint8_t>("uint8_t");

    app.setApplicationName("5250ng");
    app.setApplicationDisplayName("5250ng");
    app.setApplicationVersion(APP_VERSION);
    app.setOrganizationName("5250ng");
    app.setWindowIcon(QIcon(":/icons/5250ng.png"));

    // Parse command line arguments
    QCommandLineParser parser;
    parser.setApplicationDescription("5250ng - TN5250 Terminal Emulator");
    parser.addHelpOption();
    parser.addVersionOption();

    // Debug option
    QCommandLineOption debugOption(QStringList() << "d" << "debug", "Enable debug output");
    parser.addOption(debugOption);

    // Host option
    QCommandLineOption hostOption(QStringList() << "H" << "host", "Hostname or IP address to connect to", "hostname");
    parser.addOption(hostOption);

    // Port option
    QCommandLineOption portOption(QStringList() << "p" << "port", "Port number (default: 23, or 992 with --tls)", "port");
    parser.addOption(portOption);

    // TLS option
    QCommandLineOption tlsOption(QStringList() << "tls", "Use TLS/SSL encryption");
    parser.addOption(tlsOption);

    // Session option (load saved session by name)
    QCommandLineOption sessionOption(QStringList() << "s" << "load-session-from-name", "Load a saved session by name", "name");
    parser.addOption(sessionOption);

    // Session file option (load session from JSON file path)
    QCommandLineOption sessionFileOption(QStringList() << "f" << "load-session-from-file", "Load a session from a JSON file", "path");
    parser.addOption(sessionFileOption);

    // PCAP replay option (replay a captured session instead of connecting)
    QCommandLineOption replayPcapOption(QStringList() << "replay-pcap", "Replay a TN5250 session from a pcap/pcapng capture file", "path");
    parser.addOption(replayPcapOption);

    const QCommandLineOption renderPcapOption("render-pcap", "Render a TN5250 capture to video offline", "capture");
    const QCommandLineOption outputOption("output", "Video destination ending in .mp4 or .webm", "path");
    const QCommandLineOption widthOption("width", "Video width in pixels (default: 1280)", "pixels");
    const QCommandLineOption heightOption("height", "Video height in pixels (default: 720)", "pixels");
    const QCommandLineOption streamOption("stream", "One-based TN5250 stream index (default: 1)", "index");
    const QCommandLineOption idleOption("max-idle", "Limit pauses between captured screens", "seconds");
    const QCommandLineOption themeOption("theme", "Terminal theme ID for the video", "id");
    const auto videoOptions = {outputOption, widthOption, heightOption, streamOption, idleOption, themeOption};
    parser.addOption(renderPcapOption);
    for (const auto &option : videoOptions)
        parser.addOption(option);

    // MCP server options
    QCommandLineOption mcpEnableOption(QStringList() << "enable-mcp-server", "Enable the MCP server on startup");
    parser.addOption(mcpEnableOption);
    QCommandLineOption headlessOption("headless", "Run without windows, controlled by the MCP server");
    parser.addOption(headlessOption);
    QCommandLineOption mcpPortOption(QStringList() << "mcp-server-port", "MCP server port (default: 9250)", "port");
    parser.addOption(mcpPortOption);

#if defined(Q_OS_WIN) && QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
    // Older Qt versions do not support suppressing native parser dialogs.
    if (offscreen) {
        if (!parser.parse(app.arguments()))
            return commandLineError(parser.errorText());
        if (parser.isSet("version")) {
            std::fprintf(stdout, "%s %s\n", qPrintable(app.applicationName()),
                         qPrintable(app.applicationVersion()));
            return 0;
        }
        if (parser.isSet("help") || parser.isSet("help-all")) {
            std::fputs(qPrintable(parser.helpText()), stdout);
            return 0;
        }
    } else
#endif
    {
        parser.process(app);
    }

    // Set debug level if requested on the command line or turned on from
    // Help > Enable Debug Logging in a previous run
    if (parser.isSet(debugOption)) {
        attachWindowsConsole(!offscreen);
    }
    if (parser.isSet(debugOption)
        || QSettings().value(logger::kDebugLoggingSettingKey, false).toBool()) {
        logger::Logger::instance()->setDebugLogging(true);
    }

    // Options that only make sense together with another one are an error
    // on their own, rather than being silently ignored.
    if (!parser.positionalArguments().isEmpty()) {
        return commandLineError(
            QString("Unexpected argument: %1").arg(parser.positionalArguments().constFirst()));
    }
    if (!parser.isSet(hostOption)) {
        if (parser.isSet(portOption))
            return commandLineError("--port requires --host");
        if (parser.isSet(tlsOption))
            return commandLineError("--tls requires --host");
    }
    const bool renderPcap = parser.isSet(renderPcapOption);
    for (const auto &option : videoOptions) {
        if (parser.isSet(option) && !renderPcap)
            return commandLineError(QString("--%1 requires --render-pcap").arg(option.names().first()));
    }
    if (parser.isSet(headlessOption) && !renderPcap && !parser.isSet(mcpEnableOption))
        return commandLineError("--headless requires --enable-mcp-server");
    if (parser.isSet(mcpPortOption) && !parser.isSet(mcpEnableOption))
        return commandLineError("--mcp-server-port requires --enable-mcp-server");

    // Create session config from command line options
    session::SessionConfig autoConnectConfig;
    bool autoConnect = false;

    int connectOptionCount = (parser.isSet(hostOption) ? 1 : 0)
                           + (parser.isSet(sessionOption) ? 1 : 0)
                           + (parser.isSet(sessionFileOption) ? 1 : 0)
                           + (parser.isSet(replayPcapOption) ? 1 : 0);
    if (connectOptionCount > 1) {
        return commandLineError(
            "Options --host, --load-session-from-name, --load-session-from-file, "
            "and --replay-pcap are mutually exclusive");
    }

    ui::rendering::PcapVideoOptions video;
    if (renderPcap) {
        if (connectOptionCount || parser.isSet(mcpEnableOption))
            return commandLineError("--render-pcap cannot be combined with a startup session or --enable-mcp-server");
        if (!parser.isSet(outputOption) || parser.value(outputOption).trimmed().isEmpty())
            return commandLineError("--render-pcap requires --output");
        video.path = parser.value(outputOption);
        video.pcapPath = parser.value(renderPcapOption);
        const auto suffix = QFileInfo(video.path).suffix().toLower();
        if (suffix == "mp4")
            video.format = core::VideoFormat::Mp4;
        else if (suffix == "webm")
            video.format = core::VideoFormat::WebM;
        else
            return commandLineError("--output must end in .mp4 or .webm");

        QJsonObject dimensions;
        for (const auto &option : {widthOption, heightOption}) {
            if (parser.isSet(option)) {
                bool ok = false;
                const int value = parser.value(option).toInt(&ok);
                if (!ok)
                    return commandLineError(QString("--%1 must be an integer").arg(option.names().first()));
                dimensions.insert(option.names().first(), value);
            }
        }
        video.size = agent::terminalCaptureSize(dimensions);
        if (!video.size.isValid())
            return commandLineError("--width must be 320–7680 and --height must be 200–4320");

        if (parser.isSet(streamOption)) {
            bool ok = false;
            video.stream = parser.value(streamOption).toInt(&ok);
            if (!ok || video.stream < 1)
                return commandLineError("--stream must be a positive, one-based index");
        }
        if (parser.isSet(idleOption)) {
            bool ok = false;
            const double seconds = parser.value(idleOption).toDouble(&ok);
            constexpr auto maxSeconds = std::numeric_limits<qint64>::max() / 1000000 - 1;
            if (!ok || !std::isfinite(seconds) || seconds < 0.000001 || seconds > maxSeconds)
                return commandLineError("--max-idle must be a positive duration in seconds (at least one microsecond)");
            video.maxIdleUsec = std::llround(seconds * 1000000);
        }
        if (parser.isSet(themeOption)) {
            video.themeId = parser.value(themeOption);
            if (video.themeId.trimmed().isEmpty())
                return commandLineError("--theme requires a terminal theme ID");
        }
    }

    QString replayPcapPath;
    if (parser.isSet(replayPcapOption)) {
        replayPcapPath = parser.value(replayPcapOption);
        if (!QFile::exists(replayPcapPath)) {
            return commandLineError(QString("Capture file not found: %1").arg(replayPcapPath));
        }
    }

    if (parser.isSet(sessionOption)) {
        QString sessionName = parser.value(sessionOption);
        session::SessionManager mgr;
        if (!mgr.loadSession(sessionName, autoConnectConfig)) {
            return commandLineError(QString("Session not found: %1").arg(sessionName));
        }
        autoConnect = true;
        logger::Logger::instance()->debug(
            QString("Loading saved session: %1").arg(sessionName)
        );
    } else if (parser.isSet(sessionFileOption)) {
        QString filePath = parser.value(sessionFileOption);
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly)) {
            return commandLineError(QString("Cannot open session file: %1").arg(filePath));
        }
        QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
        file.close();
        if (doc.isNull() || !doc.isObject()) {
            return commandLineError(QString("Invalid JSON in session file: %1").arg(filePath));
        }
        const QJsonObject profile = doc.object();
        const QJsonValue tlsOption = profile.value("useTLS");
        if (!tlsOption.isUndefined() && !tlsOption.isBool()) {
            return commandLineError(QString("useTLS must be a boolean in session file: %1").arg(filePath));
        }
        if (!autoConnectConfig.fromJson(profile)) {
            return commandLineError(QString("Invalid session configuration in: %1").arg(filePath));
        }
        autoConnect = true;
        logger::Logger::instance()->debug(
            QString("Loading session from file: %1").arg(filePath)
        );
    } else if (parser.isSet(hostOption)) {
        QString hostname = parser.value(hostOption);
        bool useTLS = parser.isSet(tlsOption);
        bool portOk = true;
        int portInt = useTLS ? 992 : 23;
        if (parser.isSet(portOption))
            portInt = parser.value(portOption).toInt(&portOk);

        if (!portOk || portInt < 1 || portInt > 65535) {
            return commandLineError(QString("Invalid port number: %1").arg(parser.value(portOption)));
        }

        quint16 port = static_cast<quint16>(portInt);

        autoConnectConfig.setName("Command Line Session");
        autoConnectConfig.setHostname(hostname);
        autoConnectConfig.setPort(port);
        autoConnectConfig.setUseTLS(useTLS);
        autoConnectConfig.setDeviceType("IBM-3179-2");
        autoConnectConfig.setScreenRows(24);
        autoConnectConfig.setScreenCols(80);

        if (autoConnectConfig.isValid()) {
            autoConnect = true;
            logger::Logger::instance()->debug(
                QString("Auto-connect configured: %1:%2%3")
                    .arg(hostname)
                    .arg(port)
                    .arg(useTLS ? " (TLS)" : "")
            );
        } else {
            return commandLineError("Invalid connection parameters from command line");
        }
    }

    // Apply MCP server CLI overrides to in-memory config (before MainWindow reads it).
    // These are session-only overrides — not persisted to disk, so the next launch
    // without the flag will respect the saved config (default: disabled).
    if (parser.isSet(mcpEnableOption)) {
        auto &agentCfg = agent::AgentConfig::instance();
        agentCfg.load();
        agentCfg.setMcpServerEnabled(true);
        if (parser.isSet(mcpPortOption)) {
            bool portOk = false;
            int mcpPort = parser.value(mcpPortOption).toInt(&portOk);
            if (portOk && mcpPort >= 1024 && mcpPort <= 65535) {
                agentCfg.pinMcpServerPort(static_cast<quint16>(mcpPort));
            } else {
                return commandLineError(
                    QString("Invalid MCP port number: %1").arg(parser.value(mcpPortOption)));
            }
        }
        logger::Logger::instance()->debug(
            QString("MCP server enabled via CLI (port %1)").arg(agentCfg.mcpServerPort()));
    }

    // Register bundled terminal fonts before any widget creation
    ui::themes::loadBundledFonts();

    // Load themes early so UI can query theme colors
    ui::themes::ThemeManager::instance().loadBuiltinThemes();
    // A stored theme that no longer exists falls back to the system appearance.
    if (!ui::themes::ThemeManager::instance().setCurrentTheme(ui::themes::savedAppTheme()))
        ui::themes::ThemeManager::instance().setCurrentTheme(ui::themes::automaticAppTheme());

    // Load terminal themes (builtin + user-created)
    ui::themes::TerminalThemeManager::instance().loadBuiltinThemes();
    ui::themes::TerminalThemeManager::instance().loadUserThemes();

    if (renderPcap) {
        ui::rendering::PcapVideoJob job;
        int previous = 0;
        std::fprintf(stdout, "Reading capture…\n");
        std::fflush(stdout);
        QObject::connect(&job, &ui::rendering::PcapVideoJob::progress, &app, [&previous](int progress) {
            if (progress - previous >= 5 || progress == 100) {
                std::fprintf(stdout, "Rendering %d%%\n", progress);
                std::fflush(stdout);
                previous = progress;
            }
        });
        QObject::connect(&job, &ui::rendering::PcapVideoJob::finished, &app, [&app](const QJsonObject &result) {
            const QString error = result.value("error").toString();
            if (!error.isEmpty()) {
                app.exit(commandLineError(error));
                return;
            }
            const auto warnings = result.value("warnings").toArray();
            for (const auto &warning : warnings)
                std::fprintf(stderr, "5250ng: %s\n", qPrintable(warning.toString()));
            std::fprintf(stdout, "Video saved to: %s\n", qPrintable(result.value("path").toString()));
            std::fflush(stdout);
            app.exit(0);
        });
        job.start(std::move(video));
        return app.exec();
    }

    // Load user keyboard mapping (falls back to defaults when none saved).
    core::KeyboardMapping::instance().load();

    MainWindow win(nullptr, headless);
    if (headless) {
        const auto port = agent::AgentConfig::instance().mcpServerPort();
        const QString error = win.startHeadlessMcp(port);
        if (!error.isEmpty())
            return commandLineError(error);
        const QByteArray token = win.mcpBearerToken();
        std::fprintf(stdout, "MCP endpoint: http://localhost:%u/mcp\n", static_cast<unsigned>(port));
        if (token == qgetenv("MCP_5250NG_TOKEN"))
            std::fprintf(stdout, "Authenticate with the MCP_5250NG_TOKEN environment value as a bearer token.\n");
        else
            std::fprintf(stdout, "Authorization: Bearer %s\n", token.constData());
        std::fflush(stdout);
    } else {
        win.show();
    }

    // Auto-connect if host was provided
    if (autoConnect) {
        win.autoConnect(autoConnectConfig);
    } else if (!replayPcapPath.isEmpty()) {
        // Open the replay tab once the event loop is running, mirroring
        // the autoConnect() startup deferral.
        QTimer::singleShot(100, &win, [&win, replayPcapPath]() {
            win.startPcapReplay(replayPcapPath);
        });
    }

    return app.exec();
}
