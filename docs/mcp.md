# MCP server

The built-in [Model Context Protocol](https://modelcontextprotocol.io/) server
lets clients manage terminal sessions, read screens and fields, send keys,
run 5250script, capture screenshots and video, and read or write local files.

## Start and connect

In the desktop app, use **File → MCP Server → Enabled** to start the
listener. Configure startup and port settings and copy the bearer token
under **Settings → Integrations → MCP Server**. The server listens on
loopback at `http://localhost:9250/mcp` by default.

Use the following command to start the listener.

```bash
5250ng --enable-mcp-server --mcp-server-port 9250
```

Since v1.3.0, requests require an `Authorization: Bearer <token>` header.
The server returns HTTP 401 if authentication fails. By default, 5250ng
generates a fresh token each time it launches.

Launchers can set `MCP_5250NG_TOKEN` to share a token with 5250ng and the
[bundled Python client](../tools/mcp_client.py). The token must contain 32
to 4096 printable ASCII characters without spaces. If it is invalid,
5250ng logs the reason and generates a new token. The Python client also
accepts a token through the `token=` argument to `Client5250`.

## Run headless

```bash
5250ng --headless --enable-mcp-server --mcp-server-port 9250
```

The app prints the local endpoint and authentication instructions to
stdout. If 5250ng generates the token, it prints the token there as well.

Add `--host`, `-s`, `-f`, or `--replay-pcap` to open a terminal session
on startup. Use `list_sessions` to find its terminal session ID and
`quit` for a clean shutdown.

## Open sessions and sign on

`create_session` normally returns as soon as the terminal tab opens. Set
`await_ready_seconds` to an integer from 1 to 60 to wait for TN5250
negotiation, or use `Client5250.create_session_and_wait()` in Python.
Set `await_first_screen` to `true` along with a positive wait to wait
for the host's first screen as well.

Wait results include the terminal `session_id`, a `status`, the current
connection `state` when available, and any connection error in
`result._meta["5250ng/connection"]`. A `timeout` leaves the connection
attempt running. Use `list_sessions` to follow it or `close_session` to
close the tab. Choosing **Disconnect** in the app ends the wait with
a `disconnected` outcome.

`read_screen` reports in `result._meta["5250ng/display"].sequence` how many
displays the host has sent to the session, and `list_sessions` reports the
same number as `display_sequence`. Read it before an input: a higher number
afterwards shows that the host has answered with a display, even when the
screen text is the same. An unlocked keyboard alone does not show that.

`wait_for_display` waits for that answer. Pass the number read before the
input as `after_sequence`. It returns the screen, as `read_screen` does, when
the host has sent a later display and the keyboard is unlocked, and at once if
that has already happened. Set `require_unlocked` to `false` to ignore the
keyboard. It fails when the `timeout` (milliseconds, default 30000) runs out,
the keyboard is error-locked, or the connection ends. A host can answer with
more than one display, so check that the screen is the expected one.

In the desktop app, call `login` with a `username` and omit the password
to have 5250ng prompt for it in a masked dialog. Headless sign-on requires
a password argument or saved credentials.

For unattended sign-on, enable **Allow MCP clients to open this session**
under **Connection → Sign-on** on a saved profile. A client can discover
it with `list_saved_sessions` and open it with `create_session` and a
`profile` argument. If the profile has saved credentials, 5250ng can use
them for encrypted sign-on or when the client calls `login` with just the
terminal session ID. Credentials stay in the app.

Set the bearer token in the Python client's environment before running
these commands.

```bash
python3 tools/mcp_client.py --list-saved-sessions
python3 tools/mcp_client.py --profile "My profile" --login
```

## Capture and theme tools

Use `list_themes` to discover terminal themes and the app default. Pass
`session_id` to see the theme, background, and CRT settings for that
session. `get_theme` returns the resolved settings for an installed theme ID.

- Pass a `theme` ID to `screenshot` or `start_video_recording` to set the
  capture appearance. A recording keeps its starting appearance, and
  `video_recording_status` reports its theme ID.
- Use `theme_background_set_image`, `theme_background_set_color`,
  `theme_background_remove`, `theme_crt_set`, and `theme_crt_remove` to
  customize one session. These settings apply over the capture theme.
- Use `theme_set_from_file` to apply a portable theme to a session or
  `theme_import` to add it to the library. Use `theme_export` with a theme
  ID or session ID to export a portable theme with its background image.
  `theme_reset_session` restores the session's profile theme.
- Call `render_pcap_to_video` with `pcap_path`, `path`, and `format` to render
  a saved capture. Optional arguments include `theme`, `width`, `height`,
  `stream` (starting at 1), and `max_idle_seconds`.

Screenshots default to 1280 × 720. Pass `width` and `height` in pixels to
choose a size from 320 × 200 to 7680 × 4320. `start_video_recording` accepts
the same dimensions and defaults to 1280 × 720 in headless mode. The PCAP
tools work in both modes.

## HTTP protocol details

1. Send `initialize` and retain the returned `Mcp-Session-Id` header.
2. On subsequent requests, send that header and the negotiated
   `MCP-Protocol-Version`, along with the bearer credential. Supported
   versions are `2025-03-26` and `2025-06-18`. March sessions accept JSON-RPC
   batches. June sessions accept one message per request. The Python client
   defaults to March and accepts `protocol_version` in `initialize()`.
3. Send `DELETE /mcp` with the session header when the protocol session
   is no longer needed. Idle sessions expire after an hour. If the server
   returns HTTP 404 for the ID, initialize a new protocol session. Terminal
   session IDs are independent of protocol sessions, and terminal tabs
   stay open when the protocol session ends.

To cancel a pending tool call, such as a PCAP video render, send
`notifications/cancelled` over a separate HTTP connection with the same
`Mcp-Session-Id`. Set `params.requestId` to the original JSON-RPC ID with
its original JSON type. The cancellation receives HTTP 202. Closing a
terminal tab also stops any script running in that tab.
