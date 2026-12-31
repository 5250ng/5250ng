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

#include "wait_for_text.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSize>
#include <QList>
#include <QString>

namespace agent {

// ---------------------------------------------------------------------------
// run_5250script — execute a script on the terminal
// ---------------------------------------------------------------------------

inline const QString kToolRunScript = QStringLiteral("run_5250script");

inline const QString kRunScriptSyntax = QStringLiteral(
    "Use one statement per line. Line comments start with #. The // and /* */ comment forms are invalid. "
    "Double-quote string literals. Example statements include TYPE \"text\", PRESS ENTER, "
    "EXPECT KEYBOARD UNLOCKED, and WAIT 500 (milliseconds).");

inline const QString kRunScriptUsage = QStringLiteral(
    "A script must contain at least one statement. If no terminal action is needed, "
    "skip run_5250script and reply in text.");

inline const QString kToolRunScriptDescription = QStringLiteral(
    "Execute a 5250script on the live AS/400 session. "
    "If using generate_5250script, pass its script unchanged. ")
    + kRunScriptSyntax + QStringLiteral(" ") + kRunScriptUsage;

inline QJsonObject toolRunScriptSchema() {
    QJsonObject scriptProp;
    scriptProp["type"] = "string";
    scriptProp["description"] = "5250script source with at least one statement. Line comments start with #.";

    QJsonObject properties;
    properties["script"] = scriptProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"script"};
    return schema;
}

// ---------------------------------------------------------------------------
// generate_5250script — generate a script via subagent
// ---------------------------------------------------------------------------

inline const QString kToolGenerateScript = QStringLiteral("generate_5250script");

inline const QString kToolGenerateScriptDescription = QStringLiteral(
    "Generate a 5250script from a natural language task description. "
    "A specialized subagent with full knowledge of the 5250script language "
    "will generate the script code. The generated script is returned as text "
    "which you can then pass to run_5250script to execute it. "
    "Ask the user for any missing values before calling this tool and include those values in the task. "
    "Use this for any terminal automation task.");

inline QJsonObject toolGenerateScriptSchema() {
    QJsonObject taskProp;
    taskProp["type"] = "string";
    taskProp["description"] =
        "Natural language description of the task the script should perform";

    QJsonObject properties;
    properties["task"] = taskProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"task"};
    return schema;
}

inline const QString kToolRequestApproval = QStringLiteral("request_approval");

inline const QString kToolRequestApprovalDescription = QStringLiteral(
    "Ask the user to approve a consequential action before doing it. "
    "Describe the action and why it is needed, and include the exact planned commands or changes. "
    "Wait for the result and proceed only if approved is true.");

inline QJsonObject toolRequestApprovalSchema() {
    return {
        {"type", "object"},
        {"properties", QJsonObject{
            {"summary", QJsonObject{{"type", "string"}, {"description", "What you plan to do and why"}}},
            {"details", QJsonObject{{"type", "string"}, {"description", "Exact commands or changes"}}},
            {"approve_label", QJsonObject{{"type", "string"}, {"description", "Optional text to display beside Approve"}}},
            {"reject_label", QJsonObject{{"type", "string"}, {"description", "Optional text to display beside Reject"}}},
        }},
        {"required", QJsonArray{"summary"}},
    };
}

// ---------------------------------------------------------------------------
// read_file — read a file from the local filesystem
// ---------------------------------------------------------------------------

inline const QString kToolReadFile = QStringLiteral("read_file");

inline const QString kToolReadFileDescription = QStringLiteral(
    "Read the contents of a file from the local filesystem. "
    "Returns text from a regular file up to 16 MiB. Defaults to UTF-8 and "
    "detects Unicode byte order marks. Pass encoding for other supported encodings.");

inline QJsonObject toolReadFileSchema() {
    QJsonObject pathProp;
    pathProp["type"] = "string";
    pathProp["description"] = "The absolute or relative path to the file to read";

    QJsonObject encodingProp;
    encodingProp["type"] = "string";
    encodingProp["description"] = "Text encoding such as UTF-8, UTF-16LE, UTF-32BE, or ISO-8859-1. "
                                  "Omit to detect a Unicode byte order mark and otherwise use UTF-8.";

    QJsonObject properties;
    properties["path"] = pathProp;
    properties["encoding"] = encodingProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"path"};
    return schema;
}

// ---------------------------------------------------------------------------
// write_file — write content to a file on the local filesystem
// ---------------------------------------------------------------------------

inline const QString kToolWriteFile = QStringLiteral("write_file");

inline const QString kToolWriteFileDescription = QStringLiteral(
    "Write content to a file on the local filesystem. "
    "Creates the file if it does not exist, or overwrites it if it does.");

inline QJsonObject toolWriteFileSchema() {
    QJsonObject pathProp;
    pathProp["type"] = "string";
    pathProp["description"] = "The absolute or relative path to the file to write";

    QJsonObject contentProp;
    contentProp["type"] = "string";
    contentProp["description"] = "The text content to write to the file";

    QJsonObject properties;
    properties["path"] = pathProp;
    properties["content"] = contentProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"path", "content"};
    return schema;
}

// ---------------------------------------------------------------------------
// read_screen — read the current terminal screen content
// ---------------------------------------------------------------------------

inline const QString kToolReadScreen = QStringLiteral("read_screen");

inline const QString kToolReadScreenDescription = QStringLiteral(
    "Read the current content of the 5250 terminal screen. "
    "Returns the full text of all rows on the screen. "
    "Use this to see what is displayed after running a script or at any time.");

inline QJsonObject toolReadScreenSchema() {
    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = QJsonObject();
    return schema;
}

inline const QString kToolListScreenHistory = QStringLiteral("list_screen_history");

inline const QString kToolListScreenHistoryDescription = QStringLiteral(
    "List recorded terminal screens from this session, newest first. "
    "Each entry includes a stable snapshot index, timestamp, dimensions, "
    "1-based cursor position and first non-blank row. History is limited to the session's retention depth.");

inline QJsonObject toolListScreenHistorySchema() {
    return {
        {"type", "object"},
        {"properties", QJsonObject{
            {"limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"default", 20},
                                  {"description", "Maximum entries, capped by the session's history depth"}}},
            {"search", QJsonObject{{"type", "string"}, {"description", "Case-insensitive text to find"}}},
        }},
    };
}

inline const QString kToolReadScreenHistory = QStringLiteral("read_screen_history");

inline const QString kToolReadScreenHistoryDescription = QStringLiteral(
    "Read a recorded terminal screen from this session. Use an index from list_screen_history. "
    "Returns the snapshot's timestamp, cursor position and displayed text with 1-based row numbers.");

inline QJsonObject toolReadScreenHistorySchema() {
    return {
        {"type", "object"},
        {"properties", QJsonObject{
            {"index", QJsonObject{{"type", "integer"}, {"minimum", 0},
                                  {"description", "Stable snapshot index returned by list_screen_history"}}},
        }},
        {"required", QJsonArray{"index"}},
    };
}

// ---------------------------------------------------------------------------
// list_files — list files and directories
// ---------------------------------------------------------------------------

inline const QString kToolListFiles = QStringLiteral("list_files");

inline const QString kToolListFilesDescription = QStringLiteral(
    "List files and directories at a given path on the local filesystem. "
    "Returns names, types (file or directory), and sizes.");

inline QJsonObject toolListFilesSchema() {
    QJsonObject pathProp;
    pathProp["type"] = "string";
    pathProp["description"] = "The directory path to list. Defaults to current directory if empty.";

    QJsonObject properties;
    properties["path"] = pathProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    return schema;
}

// ---------------------------------------------------------------------------
// send_keys — send keystrokes to the terminal
// ---------------------------------------------------------------------------

inline const QString kToolSendKeys = QStringLiteral("send_keys");

inline const QString kToolSendKeysDescription = QStringLiteral(
    "Send one or more keystrokes to the terminal session. "
    "Accepts a space-separated list of key names. "
    "Supported keys: ENTER, F1-F24, TAB, BACKSPACE, PAGEUP, PAGEDOWN, "
    "HOME, END, INSERT, DELETE, ESC (ESCAPE), ATTN, HELP, UP, DOWN, LEFT, RIGHT, FIELDEXIT. "
    "ESC is Error Reset and clears an operator error. Only ESC, ATTN and HELP are accepted "
    "while the keyboard is ERRORLOCKED. "
    "PAGEDOWN shows the next page (5250 Roll Up), PAGEUP the previous page (Roll Down). "
    "Text can be typed by wrapping in quotes, e.g. send_keys with keys='\"hello\" ENTER'. "
    R"(Write \" to type a double quote. In escaped sequences, double literal backslashes immediately before a quote. )"
    "Set escape_quotes to true to apply this syntax even when the sequence has a valid legacy interpretation. "
    "This is lighter weight than run_5250script for simple key presses.");

inline QJsonObject toolSendKeysSchema() {
    QJsonObject keysProp;
    keysProp["type"] = "string";
    keysProp["description"] =
        R"(Space-separated keys and quoted text, e.g. Tab "a\"b" Enter. Double literal backslashes immediately before a quote.)";

    QJsonObject properties;
    properties["keys"] = keysProp;
    properties["escape_quotes"] = QJsonObject{
        {"type", "boolean"}, {"default", false},
        {"description", "Always use escaped quoting. When false, valid legacy sequences keep their original meaning."},
    };

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"keys"};
    return schema;
}

// ---------------------------------------------------------------------------
// clear_inputs — clear modified input fields on the screen
// ---------------------------------------------------------------------------

inline const QString kToolClearInputs = QStringLiteral("clear_inputs");

inline const QString kToolClearInputsDescription = QStringLiteral(
    "Clear modified input fields on the current terminal screen. "
    "Keeps the Modified Data Tags (MDT) set and returns the cursor to "
    "the initial input position. Equivalent to the Erase Input key.");

inline QJsonObject toolClearInputsSchema() {
    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = QJsonObject();
    return schema;
}

// ---------------------------------------------------------------------------
// get_cursor_position — get the current cursor position
// ---------------------------------------------------------------------------

inline const QString kToolGetCursorPosition = QStringLiteral("get_cursor_position");

inline const QString kToolGetCursorPositionDescription = QStringLiteral(
    "Get the current cursor position on the terminal screen. "
    "Returns the row and column (0-based) of the cursor.");

inline QJsonObject toolGetCursorPositionSchema() {
    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = QJsonObject();
    return schema;
}

// ---------------------------------------------------------------------------
// get_field_at — get field information at a screen position
// ---------------------------------------------------------------------------

inline const QString kToolGetFieldAt = QStringLiteral("get_field_at");

inline const QString kToolGetFieldAtDescription = QStringLiteral(
    "Get information about the input field at a given screen position. "
    "Returns the field's start position, length, whether it is protected (read-only), "
    "and its current text content. Returns an error if no field exists at the position.");

inline QJsonObject toolGetFieldAtSchema() {
    QJsonObject rowProp;
    rowProp["type"] = "integer";
    rowProp["description"] = "Row on the screen (0-based)";

    QJsonObject colProp;
    colProp["type"] = "integer";
    colProp["description"] = "Column on the screen (0-based)";

    QJsonObject properties;
    properties["row"] = rowProp;
    properties["col"] = colProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"row", "col"};
    return schema;
}

// ---------------------------------------------------------------------------
// Legacy MCP tool name retained for migration feedback
// ---------------------------------------------------------------------------

inline const QString kToolConnect = QStringLiteral("connect");

// ---------------------------------------------------------------------------
// login — auto-login to the AS/400 using username and password
// ---------------------------------------------------------------------------

inline const QString kToolLogin = QStringLiteral("login");

inline const QString kToolLoginDescription = QStringLiteral(
    "Log in to the AS/400 system using a username and password. "
    "Waits for the sign-on screen, types the credentials, and presses Enter. "
    "Omit password to have 5250ng ask the user for it in a masked dialog and "
    "type it itself; the password is then never sent to or returned by this "
    "tool. On a session opened from a saved session (create_session with "
    "profile), omit username and password to sign on with its saved "
    "credentials. Pass the session_id from create_session or list_sessions. "
    "Wait until the terminal is ready before calling login.");

inline QJsonObject toolLoginSchema() {
    QJsonObject userProp;
    userProp["type"] = "string";
    userProp["description"] =
        "AS/400 user profile name. Optional on a session opened from a saved "
        "session with saved credentials.";

    QJsonObject passProp;
    passProp["type"] = "string";
    passProp["description"] =
        "Password for the user profile. Omit it to have 5250ng prompt the user "
        "for the password instead of passing it through this call.";

    QJsonObject properties;
    properties["username"] = userProp;
    properties["password"] = passProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray();
    return schema;
}

// ---------------------------------------------------------------------------
// MCP-only tools (not sent to AI providers, only exposed via MCP server)
// ---------------------------------------------------------------------------

// create_session — create a new MCP-controlled TN5250 session
inline const QString kToolCreateSession = QStringLiteral("create_session");
inline constexpr int kMaxCreateSessionWaitSeconds = 60;

inline const QString kToolCreateSessionDescription = QStringLiteral(
    "Create a new TN5250 terminal session and connect to an AS/400 host. "
    "Returns a session_id that must be used in subsequent tool calls to "
    "target this session. The session appears as a read-only tab in the UI. "
    "It returns once the tab exists, while the connection is still being "
    "opened. To wait for TN5250 negotiation to finish or fail, pass "
    "await_ready_seconds. Also pass await_first_screen to wait for the first host display. "
    "Use list_sessions to check the connection state. "
    "Pass either hostname, or profile with the name of a saved session from "
    "list_saved_sessions: the saved session's settings are used and its "
    "saved credentials sign the session on (encrypted sign-on, or login "
    "without username and password) without being returned to the caller.");

inline QJsonObject toolCreateSessionSchema() {
    QJsonObject hostProp;
    hostProp["type"] = "string";
    hostProp["description"] = "Hostname or IP address of the AS/400 system";

    QJsonObject portProp;
    portProp["type"] = "integer";
    portProp["description"] = "TCP port number (default 23)";
    portProp["minimum"] = 1;
    portProp["maximum"] = 65535;

    QJsonObject tlsProp;
    tlsProp["type"] = "boolean";
    tlsProp["description"] = "Use TLS/SSL encryption (default false)";

    QJsonObject deviceTypeProp;
    deviceTypeProp["type"] = "string";
    deviceTypeProp["description"] =
        "TN5250 terminal type (default IBM-3179-2; use IBM-5292-2 for GDDM graphics)";
    deviceTypeProp["default"] = "IBM-3179-2";

    QJsonObject profileProp;
    profileProp["type"] = "string";
    profileProp["description"] =
        "Name of a saved session to open instead of hostname (see "
        "list_saved_sessions). Its connection settings and saved credentials "
        "are used; port, useTLS and deviceType are ignored.";

    QJsonObject waitProp;
    waitProp["type"] = "integer";
    waitProp["description"] = "Maximum wait for a ready or failed connection. "
                              "Omit or use 0 to return when the tab opens.";
    waitProp["minimum"] = 0;
    waitProp["maximum"] = kMaxCreateSessionWaitSeconds;
    waitProp["default"] = 0;

    QJsonObject displayProp;
    displayProp["type"] = "boolean";
    displayProp["description"] = "Wait for the first host display within await_ready_seconds.";
    displayProp["default"] = false;

    QJsonObject properties;
    properties["hostname"] = hostProp;
    properties["profile"] = profileProp;
    properties["port"] = portProp;
    properties["useTLS"] = tlsProp;
    properties["deviceType"] = deviceTypeProp;
    properties["await_ready_seconds"] = waitProp;
    properties["await_first_screen"] = displayProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    return schema;
}

// close_session — close an MCP-controlled session
inline const QString kToolCloseSession = QStringLiteral("close_session");

inline const QString kToolCloseSessionDescription = QStringLiteral(
    "Close an MCP-controlled terminal session. "
    "Disconnects from the host and removes the tab.");

inline QJsonObject toolCloseSessionSchema() {
    QJsonObject sidProp;
    sidProp["type"] = "string";
    sidProp["description"] = "Session ID returned by create_session";

    QJsonObject properties;
    properties["session_id"] = sidProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"session_id"};
    return schema;
}

// list_sessions — list all MCP-managed sessions
inline const QString kToolListSessions = QStringLiteral("list_sessions");

inline const QString kToolListSessionsDescription = QStringLiteral(
    "List all MCP-managed terminal sessions with their IDs, "
    "hostnames, ports, and connection status.");

inline QJsonObject toolListSessionsSchema() {
    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = QJsonObject();
    return schema;
}

// list_saved_sessions — saved sessions the user allowed MCP clients to open
inline const QString kToolListSavedSessions = QStringLiteral("list_saved_sessions");

inline const QString kToolListSavedSessionsDescription = QStringLiteral(
    "List the saved 5250ng sessions the user allowed MCP clients to open, "
    "with their host, port, TLS setting and whether saved credentials are "
    "available. Credentials themselves are never returned. Open one with "
    "create_session and its name as profile.");

inline QJsonObject toolListSavedSessionsSchema() {
    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = QJsonObject();
    return schema;
}

inline const QSize kDefaultTerminalCaptureSize(1280, 720);

inline QSize terminalCaptureSize(const QJsonObject &args, QSize defaults = kDefaultTerminalCaptureSize) {
    const auto width = args.value("width");
    const auto height = args.value("height");
    const int w = width.isUndefined() ? defaults.width() : width.toInt(-1);
    const int h = height.isUndefined() ? defaults.height() : height.toInt(-1);
    return w >= 320 && w <= 7680 && h >= 200 && h <= 4320 ? QSize(w, h) : QSize();
}

inline QJsonObject terminalCaptureDimensions(QJsonObject properties) {
    properties["width"] = QJsonObject{{"type", "integer"}, {"minimum", 320}, {"maximum", 7680}};
    properties["height"] = QJsonObject{{"type", "integer"}, {"minimum", 200}, {"maximum", 4320}};
    return properties;
}

inline QJsonObject captureThemeProperty() {
    return {{"type", "string"}, {"description", "Installed terminal theme ID from list_themes"}};
}

// screenshot — capture terminal screen as PNG
inline const QString kToolScreenshot = QStringLiteral("screenshot");

inline const QString kToolScreenshotDescription = QStringLiteral(
    "Capture the terminal screen of a session as a PNG image. "
    "Saves the screenshot to the specified file path. Default resolution is 1280 by 720 pixels. "
    "Useful for generating visual reports.");

inline QJsonObject toolScreenshotSchema() {
    QJsonObject sidProp;
    sidProp["type"] = "string";
    sidProp["description"] = "Session ID returned by create_session";

    QJsonObject pathProp;
    pathProp["type"] = "string";
    pathProp["description"] = "File path where the PNG screenshot will be saved";

    QJsonObject properties;
    properties["session_id"] = sidProp;
    properties["path"] = pathProp;
    properties["theme"] = captureThemeProperty();

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = terminalCaptureDimensions(properties);
    schema["required"] = QJsonArray{"session_id", "path"};
    return schema;
}

inline const QString kToolStartPcap = QStringLiteral("start_pcap_recording");
inline const QString kToolStopPcap = QStringLiteral("stop_pcap_recording");
inline const QString kToolPcapStatus = QStringLiteral("pcap_recording_status");
inline const QString kToolStartPcapDescription = QStringLiteral(
    "Record this live display session to a replayable PCAP file. The file contains "
    "plaintext TN5250 traffic even over TLS, including credentials, password substitutes "
    "and typed passwords. The file is published when recording stops.");
inline const QString kToolStopPcapDescription = QStringLiteral("Stop and save the session's PCAP recording.");
inline const QString kToolPcapStatusDescription = QStringLiteral(
    "Get the session's PCAP recording status, path, plaintext byte count and packet record count.");

inline bool isPcapTool(const QString &name) {
    return name == kToolStartPcap || name == kToolStopPcap || name == kToolPcapStatus;
}

inline QJsonObject recordingControlSchema() {
    return {{"type", "object"}, {"properties", QJsonObject{}}};
}

inline QJsonObject toolStartPcapSchema() {
    return {{"type", "object"}, {"required", QJsonArray{"path"}},
            {"properties", QJsonObject{{"path", QJsonObject{{"type", "string"},
                {"description", "Path where the PCAP file will be saved"}}}}}};
}

inline const QString kToolStartVideo = QStringLiteral("start_video_recording");
inline const QString kToolStopVideo = QStringLiteral("stop_video_recording");
inline const QString kToolVideoStatus = QStringLiteral("video_recording_status");
inline const QString kToolStartVideoDescription = QStringLiteral(
    "Record the current session's terminal display to an MP4 or WebM file. "
    "Visible sensitive text appears in the video. Requires FFmpeg on PATH.");
inline const QString kToolStopVideoDescription = QStringLiteral("Stop and save the session's video recording.");
inline const QString kToolVideoStatusDescription = QStringLiteral(
    "Get the session's video recording status, path, elapsed milliseconds and frame count.");

inline bool isVideoTool(const QString &name) {
    return name == kToolStartVideo || name == kToolStopVideo || name == kToolVideoStatus;
}

inline bool isRecordingTool(const QString &name) {
    return isPcapTool(name) || isVideoTool(name);
}

inline bool isStartRecordingTool(const QString &name) {
    return name == kToolStartPcap || name == kToolStartVideo;
}

inline QJsonObject toolStartVideoSchema() {
    auto schema = toolStartPcapSchema();
    schema["required"] = QJsonArray{"path", "format"};
    schema["properties"] = terminalCaptureDimensions({
        {"path", QJsonObject{{"type", "string"}, {"description", "Path where the video will be saved"}}},
        {"format", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"mp4", "webm"}}}}});
    return schema;
}

inline const QString kToolQuit = QStringLiteral("quit");
inline const QString kToolQuitDescription = QStringLiteral("Stop the headless 5250ng process.");

inline QJsonObject toolQuitSchema() {
    return {{"type", "object"}, {"properties", QJsonObject{}}};
}

inline QJsonObject toolMcpStartVideoSchema() {
    auto schema = toolStartVideoSchema();
    auto properties = schema.value("properties").toObject();
    properties["session_id"] = QJsonObject{{"type", "string"}};
    properties["theme"] = captureThemeProperty();
    schema["properties"] = properties;
    auto required = schema.value("required").toArray();
    required.append("session_id");
    schema["required"] = required;
    return schema;
}

inline const QString kToolListThemes = QStringLiteral("list_themes");
inline const QString kToolListThemesDescription = QStringLiteral(
    "List installed terminal themes and the application default. A session_id also reports "
    "that session's active theme, background and CRT settings.");

inline QJsonObject themeToolSchema(QJsonObject properties, QJsonArray required = {}) {
    return {{"type", "object"}, {"properties", properties}, {"required", required}};
}

inline QJsonObject themeSessionToolSchema(QJsonObject properties = {}, QJsonArray required = {}) {
    properties["session_id"] = QJsonObject{{"type", "string"}};
    required.append("session_id");
    return themeToolSchema(properties, required);
}

inline QJsonObject toolListThemesSchema() {
    return themeToolSchema({{"session_id", QJsonObject{{"type", "string"}}}});
}

inline QJsonObject themeFractionSchema() {
    return {{"type", "number"}, {"minimum", 0}, {"maximum", 1}};
}

inline const QString kToolThemeSetImage = QStringLiteral("theme_background_set_image");
inline const QString kToolThemeSetImageDescription = QStringLiteral(
    "Set a background image for one session, with optional layout and opacity.");

inline QJsonObject toolThemeSetImageSchema() {
    return themeSessionToolSchema({
        {"path", QJsonObject{{"type", "string"}}},
        {"layout", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"stretch", "tile", "center", "fit"}}}},
        {"opacity", themeFractionSchema()}, {"screen_opacity", themeFractionSchema()}}, {"path"});
}

inline const QString kToolThemeSetColor = QStringLiteral("theme_background_set_color");
inline const QString kToolThemeSetColorDescription = QStringLiteral(
    "Set one session's background color using #RRGGBB.");

inline QJsonObject toolThemeSetColorSchema() {
    return themeSessionToolSchema(
        {{"color", QJsonObject{{"type", "string"}, {"pattern", "^#[0-9A-Fa-f]{6}$"}}}}, {"color"});
}

inline const QString kToolThemeRemoveImage = QStringLiteral("theme_background_remove");
inline const QString kToolThemeRemoveImageDescription = QStringLiteral(
    "Remove the background image from one session, including an image from its theme.");

inline QJsonObject toolThemeRemoveImageSchema() {
    return themeSessionToolSchema();
}

inline const QString kToolThemeSetCrt = QStringLiteral("theme_crt_set");
inline const QString kToolThemeSetCrtDescription = QStringLiteral(
    "Enable the CRT effect for one session and optionally adjust its settings.");

inline QJsonObject toolThemeSetCrtSchema() {
    return themeSessionToolSchema({
        {"scanline_intensity", themeFractionSchema()}, {"glow_radius", themeFractionSchema()},
        {"curvature", themeFractionSchema()}, {"phosphor_bloom", themeFractionSchema()}});
}

inline const QString kToolThemeRemoveCrt = QStringLiteral("theme_crt_remove");
inline const QString kToolThemeRemoveCrtDescription = QStringLiteral(
    "Disable the CRT effect for one session even when its theme enables it.");

inline QJsonObject toolThemeRemoveCrtSchema() {
    return themeSessionToolSchema();
}

inline const QString kToolThemeReset = QStringLiteral("theme_reset_session");
inline const QString kToolThemeResetDescription = QStringLiteral(
    "Clear the terminal theme overrides for one session and restore its profile theme.");

inline QJsonObject toolThemeResetSchema() {
    return themeSessionToolSchema();
}

inline const QString kToolThemeSetFromFile = QStringLiteral("theme_set_from_file");
inline const QString kToolThemeSetFromFileDescription = QStringLiteral(
    "Apply a .5250theme file to one session. Set save_as_user_theme to install a copy in the theme library.");

inline QJsonObject toolThemeSetFromFileSchema() {
    return themeSessionToolSchema({
        {"path", QJsonObject{{"type", "string"}}},
        {"save_as_user_theme", QJsonObject{{"type", "boolean"}, {"default", false}}}}, {"path"});
}

inline const QString kToolThemeImport = QStringLiteral("theme_import");
inline const QString kToolThemeImportDescription = QStringLiteral(
    "Install a terminal theme from a .5250theme or JSON file without applying it to any session.");

inline QJsonObject toolThemeImportSchema() {
    return themeToolSchema({{"path", QJsonObject{{"type", "string"}}}}, {"path"});
}

inline const QString kToolThemeExport = QStringLiteral("theme_export");
inline const QString kToolThemeExportDescription = QStringLiteral(
    "Export an installed or session theme to a standalone .5250theme file, including its background image.");

inline QJsonObject toolThemeExportSchema() {
    auto schema = themeToolSchema({
        {"path", QJsonObject{{"type", "string"}}}, {"id", QJsonObject{{"type", "string"}}},
        {"session_id", QJsonObject{{"type", "string"}}}}, {"path"});
    schema["oneOf"] = QJsonArray{QJsonObject{{"required", QJsonArray{"id"}}},
                                 QJsonObject{{"required", QJsonArray{"session_id"}}}};
    return schema;
}

inline const QString kToolRenderPcapVideo = QStringLiteral("render_pcap_to_video");
inline const QString kToolRenderPcapVideoDescription = QStringLiteral(
    "Render a TN5250 PCAP to an MP4 or WebM file using its recorded timestamps. "
    "The optional stream number starts at 1. Cancel with an MCP cancellation notification.");

inline QJsonObject toolRenderPcapVideoSchema() {
    return themeToolSchema(terminalCaptureDimensions({
        {"pcap_path", QJsonObject{{"type", "string"}}}, {"path", QJsonObject{{"type", "string"}}},
        {"format", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"mp4", "webm"}}}},
        {"stream", QJsonObject{{"type", "integer"}, {"minimum", 1}}},
        {"max_idle_seconds", QJsonObject{{"type", "number"}, {"exclusiveMinimum", 0}}},
        {"theme", captureThemeProperty()}}), {"pcap_path", "path", "format"});
}

inline const QString kToolGetTheme = QStringLiteral("get_theme");
inline const QString kToolGetThemeDescription = QStringLiteral(
    "Read the resolved settings of an installed terminal theme. Call list_themes for available IDs. "
    "Embedded image bytes are omitted.");

inline QJsonObject toolGetThemeSchema() {
    return {{"type", "object"}, {"required", QJsonArray{"id"}},
            {"properties", QJsonObject{{"id", QJsonObject{{"type", "string"}}}}}};
}

// set_debug_logging — turn application debug logging on or off
inline const QString kToolSetDebugLogging = QStringLiteral("set_debug_logging");

inline const QString kToolSetDebugLoggingDescription = QStringLiteral(
    "Turn 5250ng debug logging on or off, like Help > Enable Debug Logging. "
    "When on, debug-level messages (telnet negotiation, data stream "
    "decoding, ...) are recorded and also written to the log file. "
    "The setting is remembered for the next launch.");

inline QJsonObject toolSetDebugLoggingSchema() {
    QJsonObject enabledProp;
    enabledProp["type"] = "boolean";
    enabledProp["description"] = "true to turn debug logging on, false to turn it off";

    QJsonObject properties;
    properties["enabled"] = enabledProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"enabled"};
    return schema;
}

// get_logs — return the buffered application log
inline const QString kToolGetLogs = QStringLiteral("get_logs");

inline const QString kToolGetLogsDescription = QStringLiteral(
    "Return the 5250ng application log: an environment header (version, OS, "
    "Qt, debug logging state, log file path) followed by the most recent "
    "buffered log lines, oldest first. Debug-level lines are only present "
    "while debug logging is on (see set_debug_logging).");

inline QJsonObject toolGetLogsSchema() {
    QJsonObject maxLinesProp;
    maxLinesProp["type"] = "integer";
    maxLinesProp["description"] =
        "Maximum number of most recent lines to return (default 1000, 0 for all buffered lines)";

    QJsonObject filterProp;
    filterProp["type"] = "string";
    filterProp["description"] =
        "Only return lines containing this text (case-insensitive)";

    QJsonObject properties;
    properties["max_lines"] = maxLinesProp;
    properties["filter"] = filterProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    return schema;
}

// ---------------------------------------------------------------------------
// press_key — press a single key on the terminal
// ---------------------------------------------------------------------------

inline const QString kToolPressKey = QStringLiteral("press_key");

inline const QString kToolPressKeyDescription = QStringLiteral(
    "Press a single key on the terminal session. "
    "Accepts one key name. "
    "Supported keys: ENTER, F1-F24, TAB, BACKTAB, BACKSPACE, DELETE, "
    "INSERT, HOME, END, ESCAPE, PAGEUP, PAGEDOWN, "
    "FIELDPLUS, FIELDMINUS, FIELDEXIT, DUP, "
    "ERASEINPUT, ERASEFIELD, ERASEEOF, "
    "ATTN, SYSREQ, HELP, CLEAR, PRINT, "
    "UP, DOWN, LEFT, RIGHT. "
    "PAGEDOWN shows the next page (5250 Roll Up), PAGEUP the previous page (Roll Down).");

inline QJsonObject toolPressKeySchema() {
    QJsonObject keyProp;
    keyProp["type"] = "string";
    keyProp["description"] =
        "The key name to press, e.g. 'ENTER' or 'F5'";

    QJsonObject properties;
    properties["key"] = keyProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"key"};
    return schema;
}

// ---------------------------------------------------------------------------
// type_text — type a string at the current cursor position
// ---------------------------------------------------------------------------

inline const QString kToolTypeText = QStringLiteral("type_text");

inline const QString kToolTypeTextDescription = QStringLiteral(
    "Type a text string at the current cursor position on the terminal. "
    "The text is entered character by character into the current field. "
    "Does not press Enter or any other key after typing.");

inline QJsonObject toolTypeTextSchema() {
    QJsonObject textProp;
    textProp["type"] = "string";
    textProp["description"] = "The text string to type at the current cursor position";

    QJsonObject properties;
    properties["text"] = textProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"text"};
    return schema;
}

// ---------------------------------------------------------------------------
// press_keys — press a sequence of keys on the terminal
// ---------------------------------------------------------------------------

inline const QString kToolPressKeys = QStringLiteral("press_keys");

inline const QString kToolPressKeysDescription = QStringLiteral(
    "Press a sequence of keys on the terminal session. "
    "Accepts an ordered array of key names, executed one after another. "
    "Supported keys: ENTER, F1-F24, TAB, BACKTAB, BACKSPACE, DELETE, "
    "INSERT, HOME, END, ESCAPE, PAGEUP, PAGEDOWN, "
    "FIELDPLUS, FIELDMINUS, FIELDEXIT, DUP, "
    "ERASEINPUT, ERASEFIELD, ERASEEOF, "
    "ATTN, SYSREQ, HELP, CLEAR, PRINT, "
    "UP, DOWN, LEFT, RIGHT. "
    "PAGEDOWN shows the next page (5250 Roll Up), PAGEUP the previous page (Roll Down).");

inline QJsonObject toolPressKeysSchema() {
    QJsonObject keyItem;
    keyItem["type"] = "string";

    QJsonObject keysProp;
    keysProp["type"] = "array";
    keysProp["items"] = keyItem;
    keysProp["description"] =
        "Ordered list of key names to press, e.g. [\"F5\", \"ENTER\"]";

    QJsonObject properties;
    properties["keys"] = keysProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"keys"};
    return schema;
}

// ---------------------------------------------------------------------------
// set_cursor_position — move cursor to an absolute screen position
// ---------------------------------------------------------------------------

inline const QString kToolSetCursorPosition = QStringLiteral("set_cursor_position");

inline const QString kToolSetCursorPositionDescription = QStringLiteral(
    "Move the cursor to an absolute position on the terminal screen. "
    "Row and column are 0-based.");

inline QJsonObject toolSetCursorPositionSchema() {
    QJsonObject rowProp;
    rowProp["type"] = "integer";
    rowProp["description"] = "Target row on the screen (0-based)";

    QJsonObject colProp;
    colProp["type"] = "integer";
    colProp["description"] = "Target column on the screen (0-based)";

    QJsonObject properties;
    properties["row"] = rowProp;
    properties["col"] = colProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"row", "col"};
    return schema;
}

// ---------------------------------------------------------------------------
// move_cursor — move cursor relative to current position
// ---------------------------------------------------------------------------

inline const QString kToolMoveCursor = QStringLiteral("move_cursor");

inline const QString kToolMoveCursorDescription = QStringLiteral(
    "Move the cursor relative to its current position. "
    "Positive rows move down, negative move up. "
    "Positive cols move right, negative move left. "
    "Either parameter can be omitted to move in only one direction.");

inline QJsonObject toolMoveCursorSchema() {
    QJsonObject rowsProp;
    rowsProp["type"] = "integer";
    rowsProp["description"] = "Number of rows to move (positive=down, negative=up, default 0)";

    QJsonObject colsProp;
    colsProp["type"] = "integer";
    colsProp["description"] = "Number of columns to move (positive=right, negative=left, default 0)";

    QJsonObject properties;
    properties["rows"] = rowsProp;
    properties["cols"] = colsProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    return schema;
}

// ---------------------------------------------------------------------------
// get_screen_size — return screen dimensions
// ---------------------------------------------------------------------------

inline const QString kToolGetScreenSize = QStringLiteral("get_screen_size");

inline const QString kToolGetScreenSizeDescription = QStringLiteral(
    "Get the dimensions of the terminal screen. "
    "Returns the number of rows and columns.");

inline QJsonObject toolGetScreenSizeSchema() {
    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = QJsonObject();
    return schema;
}

// ---------------------------------------------------------------------------
// find_text — find text position on screen
// ---------------------------------------------------------------------------

inline const QString kToolFindText = QStringLiteral("find_text");

inline const QString kToolFindTextDescription = QStringLiteral(
    "Find the position of a text string on the terminal screen. "
    "Searches the entire screen and returns the row and column (0-based) "
    "of the first occurrence. Returns all occurrences if multiple are found.");

inline QJsonObject toolFindTextSchema() {
    QJsonObject textProp;
    textProp["type"] = "string";
    textProp["description"] = "The text string to search for on the screen";

    QJsonObject properties;
    properties["text"] = textProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"text"};
    return schema;
}

// ---------------------------------------------------------------------------
// wait_for_text — wait until text appears on screen
// ---------------------------------------------------------------------------

inline const QString kToolWaitForText = QStringLiteral("wait_for_text");

inline const QString kToolWaitForTextDescription = QStringLiteral(
    "Wait until a specific text string appears on the terminal screen. "
    "Blocks until the text is found or the timeout expires. "
    "Default timeout is 30 seconds.");

inline QJsonObject toolWaitForTextSchema() {
    QJsonObject textProp;
    textProp["type"] = "string";
    textProp["description"] = "The text string to wait for on the screen";

    QJsonObject timeoutProp;
    timeoutProp["type"] = "integer";
    timeoutProp["description"] = "Timeout in milliseconds";
    timeoutProp["minimum"] = kMinWaitForTextTimeoutMs;
    timeoutProp["maximum"] = kMaxWaitForTextTimeoutMs;
    timeoutProp["default"] = kDefaultWaitForTextTimeoutMs;

    QJsonObject properties;
    properties["text"] = textProp;
    properties["timeout"] = timeoutProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"text"};
    return schema;
}

// ---------------------------------------------------------------------------
// wait_for_display — wait until the host has sent a new display (MCP only)
// ---------------------------------------------------------------------------

inline const QString kToolWaitForDisplay = QStringLiteral("wait_for_display");

inline const QString kToolWaitForDisplayDescription = QStringLiteral(
    "Wait until the host has sent a display after the given display number, then "
    "return the screen as read_screen does. Works when the new screen has the same "
    "text as the old one. Read the number from _meta[\"5250ng/display\"].sequence of "
    "read_screen before the input and pass it as after_sequence. "
    "Fails at once when the keyboard is error-locked or the connection ends.");

inline QJsonObject toolWaitForDisplaySchema() {
    QJsonObject sidProp;
    sidProp["type"] = "string";
    sidProp["description"] = "Session ID returned by create_session";

    QJsonObject afterProp;
    afterProp["type"] = "integer";
    afterProp["description"] =
        "Return when the session's display number is higher than this. "
        "Without it, the wait is for the next display after this call.";
    afterProp["minimum"] = 0;

    QJsonObject unlockedProp;
    unlockedProp["type"] = "boolean";
    unlockedProp["description"] =
        "Also wait until the keyboard accepts input. When false, the keyboard state is ignored.";
    unlockedProp["default"] = true;

    QJsonObject timeoutProp;
    timeoutProp["type"] = "integer";
    timeoutProp["description"] = "Timeout in milliseconds";
    timeoutProp["minimum"] = kMinWaitForTextTimeoutMs;
    timeoutProp["maximum"] = kMaxWaitForTextTimeoutMs;
    timeoutProp["default"] = kDefaultWaitForTextTimeoutMs;

    QJsonObject properties;
    properties["session_id"] = sidProp;
    properties["after_sequence"] = afterProp;
    properties["require_unlocked"] = unlockedProp;
    properties["timeout"] = timeoutProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"session_id"};
    return schema;
}

// ---------------------------------------------------------------------------
// read_line — read a single line from the screen
// ---------------------------------------------------------------------------

inline const QString kToolReadLine = QStringLiteral("read_line");

inline const QString kToolReadLineDescription = QStringLiteral(
    "Read a single line of text from the terminal screen at the given row. "
    "Row is 0-based. Returns the full text content of that row.");

inline QJsonObject toolReadLineSchema() {
    QJsonObject rowProp;
    rowProp["type"] = "integer";
    rowProp["description"] = "Row number to read (0-based)";

    QJsonObject properties;
    properties["row"] = rowProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"row"};
    return schema;
}

// ---------------------------------------------------------------------------
// read_region — read a rectangular region of the screen
// ---------------------------------------------------------------------------

inline const QString kToolReadRegion = QStringLiteral("read_region");

inline const QString kToolReadRegionDescription = QStringLiteral(
    "Read a rectangular region of text from the terminal screen. "
    "All coordinates are 0-based. Returns the text content of the region.");

inline QJsonObject toolReadRegionSchema() {
    QJsonObject rowProp;
    rowProp["type"] = "integer";
    rowProp["description"] = "Starting row (0-based)";

    QJsonObject colProp;
    colProp["type"] = "integer";
    colProp["description"] = "Starting column (0-based)";

    QJsonObject numRowsProp;
    numRowsProp["type"] = "integer";
    numRowsProp["description"] = "Number of rows to read";

    QJsonObject numColsProp;
    numColsProp["type"] = "integer";
    numColsProp["description"] = "Number of columns to read";

    QJsonObject properties;
    properties["row"] = rowProp;
    properties["col"] = colProp;
    properties["numRows"] = numRowsProp;
    properties["numCols"] = numColsProp;

    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = properties;
    schema["required"] = QJsonArray{"row", "col", "numRows", "numCols"};
    return schema;
}

// ---------------------------------------------------------------------------
// Provider-specific tool array builders (defined in tool_definitions.cpp)
// ---------------------------------------------------------------------------

struct ToolDefinition {
    QString name;
    QString defaultDescription;
    QJsonObject (*schema)();
};

const QList<ToolDefinition> &providerToolDefinitions();
QJsonArray anthropicToolsArray();
QJsonArray openaiToolsArray();

} // namespace agent
