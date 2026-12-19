![](./.github/)

<p align="center">
  A modern TN5250 terminal emulator for connecting to IBM AS/400 and IBM i systems, built with Qt6 and C++17.
  <br>
  <a href="https://github.com/5250ng/5250ng/releases"><img alt="GitHub release (latest by date)" src="https://img.shields.io/github/v/release/5250ng/5250ng"></a>
  <a href="https://github.com/5250ng/5250ng/actions"><img src="https://img.shields.io/github/actions/workflow/status/5250ng/5250ng/build.yml?branch=main" alt="Build"></a>
  <img src="https://img.shields.io/badge/C%2B%2B-17-blue" alt="C++17">
  <img src="https://img.shields.io/badge/Qt-6-41cd52?logo=qt&logoColor=white" alt="Qt6">
  <a href="https://twitter.com/intent/follow?screen_name=podalirius_" title="Follow"><img src="https://img.shields.io/twitter/follow/podalirius_?label=Podalirius&style=social"></a>
  <a href="https://www.youtube.com/c/Podalirius_?sub_confirmation=1" title="Subscribe"><img alt="YouTube Channel Subscribers" src="https://img.shields.io/youtube/channel/subscribers/UCF_x5O7CSfr82AfNVTKOv_A?style=social"></a>
  <br>
</p>

<img src="./.github/i5_OS_Login.png" width=48%> <img src="./.github/i5_OS_Main_Menu.png" width=48%>

## Features

 - [x] Full TN5250 protocol ([RFC 1205](https://datatracker.ietf.org/doc/html/rfc1205)) with telnet option negotiation and TLS/SSL encryption
 - [x] Custom QPainter rendering with 24×80 and 27×132 modes
 - [x] CRT effects: scanline overlay, phosphor bloom, curvature vignette, and glow radius
 - [x] PF1-PF24 function keys, field navigation, and keyboard remapping
 - [x] Multi-tab sessions with persistent profiles (JSON), auto-connect, and per-session settings
 - [x] Scripting engine with `5250script` language:
    + [x] Record and playback macros with timing
    + [x] Convert recorded macros to editable 5250script code
    + [x] Screen inspection with `EXPECT`, `EXTRACT`, and `IF`/`WHILE` control flow
    + [x] User input prompts with `INPUT` and variable interpolation
    + [x] Functions, error handlers, and `GOTO` labels
 - [x] MCP server ([Model Context Protocol](https://modelcontextprotocol.io/)) exposing terminal tools over JSON-RPC 2.0:
    + [x] Screen reading, keystroke sending, cursor/field inspection
    + [x] Session management (create, list, close) and screenshot capture
    + [x] 5250script execution and generation
    + [x] Local file read/write/list operations
 - [x] AI assistant integration with OpenAI and Anthropic providers:
    + [x] API key and OAuth 2.0 authentication
    + [x] Configurable models and system prompts
    + [x] Natural language to 5250script generation
 - [x] 13 built-in terminal themes + user-defined themes with live preview
 - [x] Background image support with layout modes (stretch, tile, center, fit) and opacity control
 - [x] Screen overlays: cursor rules (crosshair), field protection, input field indicators, cell grid
 - [x] Code page support: `CP037`, `CP273`, `CP277`, `CP278`, `CP280`, `CP284`, `CP285`, `CP297`, `CP500`, `CP870`, `CP420`, `CP424`, `CP838`
 - [x] Hotspot detection, screen history/scrollback, regex match & replace, session logging
 - [x] Per-session approval policy for host-requested PC commands (STRPCCMD)
 - [x] Session logging with configurable verbosity (screens only, screens + keys, full protocol)
 - [x] Session replay from pcap/pcapng capture files with original timing
 - [x] Screenshot capture to PNG
 - [x] Cross-platform: Linux, macOS, and Windows

## Installation

### Linux (Ubuntu / Debian)

The Linux release archives target Ubuntu 24.04 LTS on x64 and arm64. On
Ubuntu 24.04, install the runtime dependencies before extracting and running
the archive for your architecture.

```bash
sudo apt install libicu74 libssl3t64 libqt6network6t64 libqt6printsupport6t64 libqt6svg6 qt6-qpa-plugins
```

The v1.3.0 Linux x64 archive requires newer ICU and Qt libraries. If it fails
to start on Ubuntu 24.04, build from source using the steps below.

```bash
git clone --recurse-submodules https://github.com/5250ng/5250ng.git
cd 5250ng
sudo apt install qt6-base-dev qt6-svg-dev cmake g++ libxkbcommon-dev libssl-dev
cmake -S . -B build
cmake --build build
./build/bin/5250ng
```

### macOS

Download the DMG for your Mac (`arm64` for Apple Silicon or `x64` for Intel)
from the [latest release](https://github.com/5250ng/5250ng/releases). Open it,
then drag **5250ng** to **Applications**. The supported deployment baseline is
macOS 13 Ventura or newer.

Current releases are not yet notarized by Apple, so the first launch shows
*"5250ng" Not Opened — Apple could not verify "5250ng" is free of malware*.
To open it anyway, either:

- Try to open 5250ng once, then go to **System Settings → Privacy & Security**,
  scroll to the message about "5250ng", click **Open Anyway** and confirm; or
- Remove the download quarantine flag from Terminal:

  ```bash
  xattr -dr com.apple.quarantine /Applications/5250ng.app
  ```

To build from source:

```bash
brew install qt@6 cmake openssl@3
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$(brew --prefix qt@6);$(brew --prefix openssl@3)"
cmake --build build
open build/bin/5250ng.app
```

Create a self-contained, drag-to-Applications installer with:

```bash
make package-macos
open dist/5250ng-macos-$(uname -m).dmg
```

The packaging step bundles Qt frameworks and plugins, verifies that no
Homebrew or build-machine library paths remain, signs the app ad hoc for local
use, and creates a compressed DMG. The DMG opens on a drag-to-Applications
window built with [dmgbuild](https://pypi.org/project/dmgbuild/), which
`make package-macos` installs into a virtual environment under `build/`; the
window layout lives in `resources/macos/dmg/` and the background artwork is
regenerated with `scripts/generate_dmg_background.py`. Public releases can be
Developer ID signed and notarized by configuring the repository secrets
documented below.

### Windows

**Prerequisites:** Install [Qt6](https://www.qt.io/download-qt-installer) (select a **MinGW** or **MSVC 2022** kit — Qt bundles CMake, Ninja, and MinGW automatically). For TLS, install [OpenSSL](https://slproweb.com/products/Win32OpenSSL.html) (Win64).

**Using `build.bat` (recommended):**

```cmd
git clone --recursive https://github.com/5250ng/5250ng.git
cd 5250ng
build.bat release
```

The script auto-detects Qt6, CMake, Ninja, and the compiler from common install paths. Run `build.bat help` for all options (`clean`, `test`, `package`). To create a distributable folder with all Qt DLLs bundled, run `build.bat package`.

**Manual CMake (MinGW example):**

```cmd
set PATH=C:\Qt\Tools\CMake_64\bin;C:\Qt\Tools\Ninja;C:\Qt\Tools\mingw1310_64\bin;%PATH%
cmake -G "Ninja" -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:\Qt\6.10.2\mingw_64
cmake --build build
.\build\bin\5250ng.exe
```

> **TLS support** requires Qt6 SSL libraries. On Debian/Ubuntu: `sudo apt install libqt6network6 libssl-dev` then rebuild.

## Usage

```
$ 5250ng -h
5250ng [options]

Options:
  -H, --host <hostname>            Host to connect to (auto-connects at startup)
  -p, --port <port>                Port number (default: 23, or 992 with --tls)
  --tls                            Use TLS/SSL encryption
  -s, --load-session-from-name     Load a saved session by name
  -f, --load-session-from-file     Load a session from a JSON file
  --replay-pcap <path>             Replay a TN5250 session from a pcap/pcapng capture file
  --render-pcap <capture>          Render a capture to a video file offline
  --output <path>                  Destination for an MP4 or WebM
  --enable-mcp-server              Enable the MCP server on startup
  --mcp-server-port <port>         MCP server port (default: 9250)
  -d, --debug                      Enable debug output
  -h, --help                       Show help
  -v, --version                    Show version
```

 + Auto-connect to a server:

    ```
    ./build/bin/5250ng --host as400.example.com
    ```

 + Connect with TLS (port 992 unless `--port` is given):

    ```
    ./build/bin/5250ng --host as400.example.com --tls
    ```

 + Load a saved session profile:

    ```
    ./build/bin/5250ng --load-session-from-name "Production AS400"
    ```

 + Replay a captured session from a PCAP file (also available via File → Replay Session from PCAP):

    ```
    ./build/bin/5250ng --replay-pcap session-capture.pcapng
    ```

### Render a PCAP capture to video

Choose **Session → Render PCAP to Video…**, select the capture and stream,
and choose the output file, format, dimensions, and terminal theme.

The same renderer runs without a display or an MCP server:

```sh
5250ng --render-pcap session.pcap --output session.mp4 \
  --width 1280 --height 720 --stream 1 --max-idle 5 --theme amber_phosphor
```

The optional stream index starts at 1. The default resolution is 1280 × 720.
The video follows the capture's timing. Use `--max-idle` to shorten pauses
to the given number of seconds. The renderer uses FFmpeg on `PATH`.

### Host-requested PC commands (STRPCCMD)

Set the policy for a trusted host in its connection profile under
**Connection → PC Commands**.

| Policy | What 5250ng does |
|---|---|
| Deny silently | Refuses the request. |
| Deny and alert (default) | Refuses the request and shows the attempted command. |
| Allow with confirmation | Shows the command and asks for approval before launching it. |
| Allow without prompting | Gives the host permission to launch programs under your local account without asking. This option is insecure. |

IBM i CL normally converts an unquoted `PCCMD` value to uppercase. Put
apostrophes around the value to preserve its case. Enter the apostrophes
yourself in the F4 prompter.

```text
STRPCCMD PCCMD('date') PAUSE(*NO)
STRPCCMD PCCMD(date) PAUSE(*NO)
```

The first form sends `date` to 5250ng. The second sends `DATE`. 5250ng
preserves the case it receives. Executable lookup typically distinguishes
case on Linux and on case-sensitive macOS volumes. Windows lookup usually
ignores case.

5250ng splits the received value into a program and arguments on whitespace.
Use double quotes around an argument that contains spaces, inside the CL
apostrophes, as in `PCCMD('viewer "My Report.txt"')`. An unmatched double quote
refuses the request. 5250ng launches the program directly, so shell operators
are passed as arguments.

See IBM’s [STRPCCMD reference](https://www.ibm.com/docs/en/i/7.5.0?topic=ssw_ibm_i_75%2Fcl%2Fstrpccmd.html)
and [CL character-string rules](https://www.ibm.com/docs/en/i/7.4.0?topic=values-character-strings).

### Collecting logs for a bug report

No command line needed:

1. **Help → Enable Debug Logging**. The setting is remembered across launches.
2. Reproduce the problem.
3. **Help → Save Diagnostic Log...** and attach the saved file (on the Desktop by default) to your report.

**Help → Show Log Folder** opens the folder holding `tn5250.log`, which is written while debug logging is on (`~/Library/Application Support/5250ng/5250ng/` on macOS). Starting 5250ng with `--debug` has the same effect as the menu option. Over MCP, the `set_debug_logging` and `get_logs` tools do the same.

 + Start with the MCP server enabled:

    ```
    ./build/bin/5250ng --enable-mcp-server --mcp-server-port 9250
    ```

 + Launch the GUI and use the connect dialog:

    ```
    ./build/bin/5250ng
    ```

### Record a session to video

Choose **Session → Record Session to Video…**, then select MP4 or WebM and a destination. Choose the menu item again to stop and save the video. The recorder also saves the file when the session disconnects or its tab closes.

Install [FFmpeg](https://ffmpeg.org/download.html) with the `libx264` encoder for MP4 and `libvpx-vp9` for WebM, and make `ffmpeg` available on the application's `PATH`. Recordings include the terminal content visible on screen, which may contain sensitive text.

## Example

<details>
<summary><strong>Themes</strong></summary>

5250ng ships with 12 terminal themes. Switch themes instantly from the menu or per-session settings.

| Theme | Style |
|-------|-------|
| `amber_phosphor` | Classic amber CRT |
| `blue_terminal` | Blue-on-black retro |
| `classic_white` | White terminal |
| `dracula` | Dark with purple/red accents |
| `high_contrast` | Accessibility-focused |
| `ibm_3179` | Faithful IBM 3179 color display |
| `ibm_infowindow_ii` | IBM InfoWindow II 3488 green screen (default) |
| `matrix` | Green Matrix style |
| `modern_dark` | Contemporary dark |
| `monokai` | Developer-friendly dark |
| `nord` | Arctic north-bluish palette |
| `solarized_dark` | Solarized dark scheme |

You can also create your own themes by adding JSON files to the themes directory.

</details>

<details>
<summary><strong>Macro Recording & Playback</strong></summary>

Use **Scripts → Record** to start and stop recording a sequence of
keystrokes and delays. When you stop recording, save it as an editable
`.5250script` file in the script library. Choose **Scripts → Scripts**, select the
recording, and choose **Run** to play it back. To move a recording to another
installation, copy the `.5250script` file and use **Scripts → Import Script…** there.

</details>

<details>
<summary><strong>Multi-Session Tabs</strong></summary>

Open multiple connections in tabs. Each session has its own settings, theme, and connection profile. Sessions can be duplicated, renamed, and persist across restarts.

Use **View → Export History…** to save the active tab's recorded screens as
JSON. **View → Import History…** replaces the active tab's history. Use History
Back and Forward to browse the imported screens.

In **Connect… → Saved Sessions**, use **Export Profile…** and **Import Profile…**
to move connection profiles between workstations. Exports omit credentials,
session variables, and startup script contents. If the profile refers to local
scripts or certificate files, the import lists those paths so you can attach
the files on the destination workstation.

</details>

<details>
<summary><strong>Hotspot Detection</strong></summary>

Automatically detects clickable elements on screen - function key labels (F3=Exit), menu options, and URLs - and makes them clickable.

</details>

<details>
<summary><strong>MCP Server & AI Integration</strong></summary>

Open **Settings → AI → Provider** to choose a model and configure authentication
for the built-in agent. **AI → Agent Panel** controls whether the panel opens
with new terminal tabs. For MCP startup and port settings, use **Settings →
Integrations → MCP Server**.

5250ng includes a built-in [Model Context Protocol](https://modelcontextprotocol.io/) (MCP) server that exposes terminal tools over JSON-RPC 2.0, enabling AI agents to interact with AS/400 sessions programmatically. Tools include screen reading, keystroke sending, session management, screenshot capture, and 5250script execution.

Since v1.3.0, MCP clients receive HTTP 401 until they send the access token
as a bearer credential in the `Authorization` header. By default, 5250ng
generates a fresh token each time it launches. Copy it from **Settings →
Integrations → MCP Server** into your client's bearer authentication settings.

Launchers can generate a random token (for example with `openssl rand -hex 32`)
and set `MCP_5250NG_TOKEN` in the environment of both 5250ng and the bundled
Python client. Pass `--enable-mcp-server` when launching 5250ng to start the
listener. The launcher token must be 32 to 4096 printable ASCII characters
with no spaces. If it is invalid, 5250ng logs the reason and generates a new
token. The Python client also accepts the token through `token=` when
constructing `Client5250`.

When using HTTP directly, send `initialize` first and include the returned
`Mcp-Session-Id` header on subsequent MCP requests. Idle sessions expire
after an hour. If the server returns HTTP 404 for that ID, start a new
protocol session. Send `DELETE /mcp` with
the header when the protocol session is no longer needed. Terminal tabs use
their own `session_id` values and remain open when the protocol session ends.

The server negotiates MCP versions `2025-03-26` and `2025-06-18`. Include
the selected version in `MCP-Protocol-Version` on subsequent requests.
March sessions accept JSON-RPC batches. June sessions accept one message
per HTTP request. The Python client defaults to March and accepts a
`protocol_version` argument to `initialize()`.

To cancel a pending tool call, send `notifications/cancelled` over a
separate HTTP connection using the same `Mcp-Session-Id`. Set
`params.requestId` to the original JSON-RPC ID, with the same JSON type.
A cancellation receives HTTP 202. An in-progress terminal script stops
when its tab closes.

`create_session` normally returns as soon as the terminal tab opens. Set
`await_ready_seconds` to an integer from 1 to 60 to wait for TN5250
negotiation, or use `Client5250.create_session_and_wait()` in Python.
The tool returns the terminal `session_id`, a `status`, the current
connection `state` when available, and any connection error in
`result._meta["5250ng/connection"]`. A `ready` outcome means negotiation
finished. The host can still be preparing its first screen. A `timeout`
leaves the tab connecting in the background. Use `list_sessions` to follow
its state and `close_session` to close the tab. Choosing **Disconnect**
in the app ends the wait with a `disconnected` outcome.

### Capture and theme tools

Use `list_themes` to discover terminal themes and the application default. Include `session_id` to see which theme, background and CRT settings a session currently uses. `get_theme` accepts an installed theme ID and returns its resolved settings without embedding the background image.

- Use the optional `theme` ID with `screenshot` and `start_video_recording` to choose a capture theme. A recording keeps its starting appearance, and `video_recording_status` reports its theme ID.
- Use `theme_background_set_image`, `theme_background_set_color`, `theme_background_remove`, `theme_crt_set`, and `theme_crt_remove` to customize one session. These settings apply over the selected capture theme.
- Use `theme_set_from_file` to apply a portable theme to a session, or `theme_import` to install one in the library. `theme_reset_session` returns the session to its profile theme.
- Use `theme_export` with an installed theme ID or a session ID to save a portable theme with its background image.
- Use `render_pcap_to_video` with `pcap_path`, `path`, and `format` to create a video from a saved capture. Optional arguments include `theme`, `width`, `height`, `stream` (starting at 1), and `max_idle_seconds`. Cancel an in-flight render with the MCP `notifications/cancelled` notification.

### Run without a display

```sh
5250ng --headless --enable-mcp-server --mcp-server-port 9250
```

The application prints its local MCP endpoint and authentication instructions to stdout. Set `MCP_5250NG_TOKEN` to supply a bearer token. Otherwise keep the generated token printed on startup private.

To open a session on startup, add `--host`, `-s`, `-f`, or `--replay-pcap`. Use `list_sessions` to find its session ID. Headless `login` requires a password argument or saved credentials. Use the authenticated `quit` tool for a clean shutdown.

The MCP `screenshot` tool renders at 1280 × 720 by default. Set `width` and `height` in pixels for a different size, from 320 × 200 to 7680 × 4320. `start_video_recording` accepts the same dimensions and uses 1280 × 720 by default in headless mode. The PCAP tools use the same commands in both modes.

To sign an MCP session on without handing the IBM i password to the agent, call `login` with only `username`: 5250ng asks you for the password in a masked dialog and types it into the sign-on screen itself, so the password never appears in the MCP client's tool calls or results.

For unattended use, tick **Allow MCP clients to open this session** on a saved session that stores a username and password. MCP clients can then find it with `list_saved_sessions` and open it with `create_session` and `profile`; its saved credentials are used for encrypted sign-on, or by `login` without a username and password, and are never returned to the client.

The bundled Python client exposes the same flow through `list_saved_sessions()`,
`create_session(profile="My profile")`, and `login(session_id)`. Pass a username
without a password to prompt in the desktop app when saved credentials do not
apply. Run `python3 tools/mcp_client.py --list-saved-sessions` to discover profiles,
or `python3 tools/mcp_client.py --profile "My profile" --login` to open one and sign on.

The integrated AI assistant supports OpenAI and Anthropic providers with API key or OAuth 2.0 authentication. It can generate 5250script from natural language descriptions and execute it on the terminal.

For a self-hosted server such as [Ollama](https://docs.ollama.com/api/openai-compatibility)
or [LM Studio](https://lmstudio.ai/docs/developer/openai-compat), open
**Settings → AI → Provider** and select **Local AI**. Enter the server URL and
the model name. An API key is optional. Choose the API flavour, test the
connection, and save. Chat and 5250script generation use the same endpoint.

- **OpenAI Chat Completions** (`/v1/chat/completions`)
- **OpenAI Responses** (`/v1/responses`)
- **Anthropic Messages** (`/v1/messages`)
- **Ollama native** (`/api/chat`)

Auto-detect recognizes the endpoint paths and treats `/api` as Ollama.
For a root URL or `/v1`, it probes the standard routes and prefers Chat
Completions, Ollama, Messages, then Responses. Choose a flavour explicitly
when the probe cannot identify the endpoint. Agent tools require a model
that supports tool calls, and they can be disabled under **Settings → AI →
Tools**. Chat Completions and Messages support streamed replies. Responses
and Ollama display each reply when it completes.

</details>

<details>
<summary><strong>CRT Effects</strong></summary>

Recreate the look of vintage CRT monitors with configurable effects: scanline overlay, phosphor bloom (per-character glow), CRT curvature vignette, and adjustable glow radius. Effects can be tuned per-session or per-theme.

</details>

<details>
<summary><strong>Screen Overlays</strong></summary>

Toggle visual overlays for debugging and navigation: cursor rules (crosshair showing current row/column), field protection indicators, input field highlights, and cell grid lines.

</details>

## Contributing

Pull requests are welcome. Feel free to open an issue if you want to add other features.

### Signed and notarized macOS releases

The release workflow always builds installable Intel and Apple Silicon DMGs.
For Gatekeeper-ready public releases, configure these GitHub Actions secrets:

| Secret | Value |
|---|---|
| `MACOS_CERTIFICATE_P12` | Base64-encoded Developer ID Application `.p12` |
| `MACOS_CERTIFICATE_PASSWORD` | Password for the `.p12` file |
| `MACOS_NOTARY_KEY_P8` | Base64-encoded App Store Connect API `.p8` key |
| `MACOS_NOTARY_KEY_ID` | App Store Connect API key ID |
| `MACOS_NOTARY_ISSUER_ID` | App Store Connect issuer ID |

Without those secrets the workflow still produces an ad-hoc-signed DMG for
testing, but macOS Gatekeeper may require the user to explicitly approve it.

## Credits

 - [@p0dalirius](https://github.com/p0dalirius) for developing 5250ng
