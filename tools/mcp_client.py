#!/usr/bin/env python3
"""Python client for the 5250ng MCP server.

Provides a high-level class that wraps every MCP tool exposed by 5250ng
into a simple Python method call. Communication uses HTTP + JSON-RPC 2.0.

Usage:
    from mcp_client import Client5250

    client = Client5250()
    client.initialize()

    session_id = client.create_session("myhost.example.com")
    client.login(session_id, "MYUSER", "MYPASS")

    print(client.read_screen(session_id))
    client.send_keys(session_id, '"WRKACTJOB" ENTER')

    client.close_session(session_id)
    client.close()
"""

from __future__ import annotations

import http.client
import json
import math
import os
import socket
import threading
import time
from typing import Any


DEFAULT_MCP_PORT = 9250
# A valid wait_for_text request can take up to 120 seconds on the server.
DEFAULT_HTTP_TIMEOUT = 150.0
PROTOCOL_CLOSE_TIMEOUT = 2.0
TERMINAL_CLOSE_TIMEOUT = 15.0
MCP_TOKEN_ENV = "MCP_5250NG_TOKEN"


class McpError(Exception):
    """Raised when the MCP server returns a JSON-RPC error or a tool error."""

    def __init__(self, message: str, code: int | None = None):
        super().__init__(message)
        self.code = code


class Client5250:
    """High-level Python wrapper around the 5250ng MCP server.

    Most tool methods return text and raise :class:`McpError` on failure.
    `create_session_and_wait` returns the structured connection outcome.
    `timeout` sets the HTTP timeout in seconds. Closing either type of
    session uses a shorter timeout.
    """

    def __init__(
        self, host: str = "localhost", port: int = DEFAULT_MCP_PORT, *,
        token: str | None = None, timeout: float = DEFAULT_HTTP_TIMEOUT,
    ):
        self._host = host
        self._port = port
        if not math.isfinite(timeout) or timeout <= 0:
            raise ValueError("HTTP timeout must be a positive, finite number of seconds")
        self._timeout = timeout
        self._token = os.getenv(MCP_TOKEN_ENV) if token is None else token
        if self._token and any(not 33 <= ord(char) <= 126 for char in self._token):
            raise McpError("Invalid MCP access token format")
        self._request_id = 0
        self._session_id: str | None = None  # MCP protocol session
        self._protocol_version: str | None = None
        self._endpoint = "/mcp"

    # ------------------------------------------------------------------
    # Low-level JSON-RPC helpers
    # ------------------------------------------------------------------

    def _next_id(self) -> int:
        self._request_id += 1
        return self._request_id

    def _exchange(
        self, method: str, body: bytes | None = None, *, timeout: float | None = None,
    ) -> tuple[bytes, str | None]:
        headers = {"Accept": "application/json, text/event-stream"}
        if self._token:
            headers["Authorization"] = f"Bearer {self._token}"
        if body is not None:
            headers["Content-Type"] = "application/json"
        if self._session_id:
            headers["Mcp-Session-Id"] = self._session_id
        if self._protocol_version:
            headers["MCP-Protocol-Version"] = self._protocol_version

        seconds = self._timeout if timeout is None else min(self._timeout, timeout)
        deadline = time.monotonic() + seconds
        conn = http.client.HTTPConnection(self._host, self._port, timeout=seconds)
        timer = None
        expired = threading.Event()

        def interrupt(sock: socket.socket) -> None:
            expired.set()
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass  # The response may already have closed the socket.

        try:
            conn.connect()
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError
            # Keep the original socket: HTTPConnection may detach it once
            # response headers indicate the peer will close the connection.
            sock = conn.sock
            sock.settimeout(remaining)
            timer = threading.Timer(remaining, interrupt, (sock,))
            timer.daemon = True
            timer.start()
            conn.request(method, self._endpoint, body=body, headers=headers)
            response = conn.getresponse()
            status, reason = response.status, response.reason
            data = response.read()
            session_id = response.getheader("Mcp-Session-Id")
            if expired.is_set() or time.monotonic() >= deadline:
                raise TimeoutError
        except (OSError, http.client.HTTPException) as error:
            if not isinstance(error, TimeoutError) and not expired.is_set():
                raise
            raise McpError(f"MCP HTTP {method} timed out after {seconds:g} seconds") from error
        finally:
            if timer is not None:
                timer.cancel()
            conn.close()

        if status >= 400:
            if status == 401:
                raise McpError(f"MCP authentication failed. Set {MCP_TOKEN_ENV} to the current access token.", 401)
            if status == 404:
                self._session_id = None
                self._protocol_version = None
            try:
                result = json.loads(data)
            except (UnicodeDecodeError, json.JSONDecodeError):
                result = {}
            error = result.get("error") if isinstance(result, dict) else None
            message = error.get("message") if isinstance(error, dict) else error
            raise McpError(message or f"HTTP {status} {reason}", status)
        return data, session_id

    def _rpc(
        self, method: str, params: dict[str, Any] | None = None, *,
        notification: bool = False, timeout: float | None = None,
    ) -> Any:
        """Send a JSON-RPC 2.0 request and return the ``result`` field."""
        payload = {
            "jsonrpc": "2.0",
            "method": method,
        }
        if not notification:
            payload["id"] = self._next_id()
        if params is not None:
            payload["params"] = params

        data, session_id = self._exchange("POST", json.dumps(payload).encode(), timeout=timeout)
        if not data:
            return None

        try:
            result = json.loads(data)
        except (json.JSONDecodeError, UnicodeDecodeError) as error:
            raise McpError("Invalid JSON in the MCP response") from error
        if not isinstance(result, dict):
            raise McpError("Expected a JSON object in the MCP response")
        if "error" in result:
            err = result["error"]
            if not isinstance(err, dict):
                raise McpError("Invalid JSON-RPC error in the MCP response")
            raise McpError(err.get("message", str(err)), err.get("code"))

        if method == "initialize":
            self._session_id = session_id
        return result.get("result")

    def _call_tool(
        self, name: str, arguments: dict[str, Any] | None = None, *, timeout: float | None = None,
    ) -> str:
        """Call an MCP tool and return its text content.

        Raises :class:`McpError` if the tool signals an error.
        """
        params = {"name": name, "arguments": arguments or {}}
        result = self._rpc("tools/call", params, timeout=timeout)
        if not isinstance(result, dict):
            raise McpError("Expected a tool result in the MCP response")
        content_list = result.get("content", [])
        if not isinstance(content_list, list) or not all(
            isinstance(item, dict) and isinstance(item.get("text", ""), str)
            for item in content_list
        ):
            raise McpError("Invalid tool content in the MCP response")
        text = "\n".join(item.get("text", "") for item in content_list)

        if result.get("isError", False):
            raise McpError(text)
        return text

    # ------------------------------------------------------------------
    # MCP protocol methods
    # ------------------------------------------------------------------

    def initialize(self, *, protocol_version: str = "2025-03-26") -> dict[str, Any]:
        """Initialize the MCP protocol session. Must be called first.

        Returns the server capability object.
        """
        supported_versions = ("2025-03-26", "2025-06-18")
        if protocol_version not in supported_versions:
            raise ValueError("Unsupported MCP protocol version")
        self.close()
        result = self._rpc("initialize", {
            "protocolVersion": protocol_version,
            "capabilities": {},
            "clientInfo": {"name": "python-5250ng-client", "version": "1.0.0"},
        })
        negotiated = result.get("protocolVersion")
        if negotiated not in supported_versions:
            self.close()
            raise McpError("The server returned an unsupported MCP protocol version")
        self._protocol_version = negotiated
        self._rpc("notifications/initialized", notification=True)
        return result

    def close(self) -> None:
        """Terminate the MCP protocol session. Terminal tabs stay open."""
        if self._session_id:
            try:
                self._exchange("DELETE", timeout=PROTOCOL_CLOSE_TIMEOUT)
            except McpError as error:
                if error.code != 404:
                    raise
            self._session_id = None
        self._protocol_version = None

    def ping(self) -> None:
        """Send a ping to verify the server is responsive."""
        self._rpc("ping")

    def list_tools(self) -> list[dict[str, Any]]:
        """Return the list of tools the server exposes."""
        result = self._rpc("tools/list")
        return result.get("tools", [])

    # ------------------------------------------------------------------
    # Session lifecycle tools
    # ------------------------------------------------------------------

    @staticmethod
    def _create_session_arguments(
        hostname: str | None, port: int, use_tls: bool, profile: str | None,
    ) -> dict[str, Any]:
        if bool(hostname) == bool(profile):
            raise ValueError("Provide either hostname or profile")
        if profile:
            if port != 23 or use_tls:
                raise ValueError("Port and TLS settings come from the saved profile")
            return {"profile": profile}
        return {"hostname": hostname, "port": port, "useTLS": use_tls}

    def create_session(
        self,
        hostname: str | None = None,
        port: int = 23,
        use_tls: bool = False,
        *,
        profile: str | None = None,
    ) -> str:
        """Create a new session using a hostname or an allowed saved profile.

        Returns the ``session_id`` when the tab opens. A saved profile supplies
        its own port and TLS settings.
        """
        args = self._create_session_arguments(hostname, port, use_tls, profile)
        text = self._call_tool("create_session", args)
        # Response format: "session_id: <uuid>\nConnecting to host:port. ..."
        for line in text.splitlines():
            if line.startswith("session_id:"):
                return line.split(":", 1)[1].strip()
        raise McpError("Could not parse session_id from response: " + text)

    def create_session_and_wait(
        self,
        hostname: str | None = None,
        port: int = 23,
        use_tls: bool = False,
        *,
        profile: str | None = None,
        await_ready_seconds: int = 15,
        await_first_screen: bool = False,
    ) -> dict[str, Any]:
        """Open a tab and wait for negotiation and optionally the first host display."""
        if type(await_ready_seconds) is not int or not 1 <= await_ready_seconds <= 60:
            raise ValueError("await_ready_seconds must be an integer between 1 and 60")
        if type(await_first_screen) is not bool:
            raise ValueError("await_first_screen must be a boolean")
        args = self._create_session_arguments(hostname, port, use_tls, profile)
        args["await_ready_seconds"] = await_ready_seconds
        if await_first_screen:
            args["await_first_screen"] = True
        result = self._rpc("tools/call", {"name": "create_session", "arguments": args})
        outcome = result.get("_meta", {}).get("5250ng/connection")
        if outcome is None:
            text = "\n".join(content.get("text", "") for content in result.get("content", []))
            raise McpError(text if result.get("isError") else "Server did not return a connection outcome")
        return outcome

    def close_session(self, session_id: str) -> str:
        """Close a TN5250 session."""
        return self._call_tool("close_session", {"session_id": session_id}, timeout=TERMINAL_CLOSE_TIMEOUT)

    def list_sessions(self) -> str:
        """List all active MCP-managed sessions.

        Returns a human-readable multi-line string with session details.
        """
        return self._call_tool("list_sessions")

    def list_saved_sessions(self) -> str:
        """List profiles that the desktop user has made available to MCP."""
        return self._call_tool("list_saved_sessions")

    # ------------------------------------------------------------------
    # Diagnostics tools (session-independent)
    # ------------------------------------------------------------------

    def set_debug_logging(self, enabled: bool) -> str:
        """Turn 5250ng debug logging on or off."""
        return self._call_tool("set_debug_logging", {"enabled": enabled})

    def get_logs(self, max_lines: int = 1000, filter: str | None = None) -> str:
        """Return the application log with its environment header.

        ``max_lines`` limits the result to the most recent lines (0 for all);
        ``filter`` keeps only lines containing that text (case-insensitive).
        """
        args: dict[str, Any] = {"max_lines": max_lines}
        if filter:
            args["filter"] = filter
        return self._call_tool("get_logs", args)

    # ------------------------------------------------------------------
    # Screen tools (require session_id)
    # ------------------------------------------------------------------

    def read_screen(self, session_id: str) -> str:
        """Read the full text content of the 5250 terminal screen."""
        return self._call_tool("read_screen", {"session_id": session_id})

    def get_cursor_position(self, session_id: str) -> tuple[int, int]:
        """Return the current cursor position as ``(row, col)`` (0-based)."""
        text = self._call_tool("get_cursor_position", {"session_id": session_id})
        # Response format: "row: N, col: M"
        parts = {}
        for token in text.split(","):
            key, _, value = token.partition(":")
            parts[key.strip()] = int(value.strip())
        return parts["row"], parts["col"]

    def get_field_at(self, session_id: str, row: int, col: int) -> dict[str, Any]:
        """Get field information at a screen position.

        Returns a dict with keys: ``startRow``, ``startCol``, ``length``,
        ``protected``, ``modified``, ``text``.
        """
        text = self._call_tool("get_field_at", {
            "session_id": session_id,
            "row": row,
            "col": col,
        })
        # The final field is free-form text enclosed in one pair of quotes.
        metadata, separator, field_text = text.partition(', text: "')
        if not separator or not field_text.endswith('"'):
            raise McpError("Invalid get_field_at response")

        result: dict[str, Any] = {"text": field_text[:-1]}
        for token in metadata.split(", "):
            key, _, value = token.partition(": ")
            if key in ("startRow", "startCol", "length"):
                result[key] = int(value)
            elif key in ("protected", "modified"):
                result[key] = value == "true"
        return result

    def get_screen_size(self, session_id: str) -> tuple[int, int]:
        """Return the screen dimensions as ``(rows, cols)``."""
        text = self._call_tool("get_screen_size", {"session_id": session_id})
        parts = {}
        for token in text.split(","):
            key, _, value = token.partition(":")
            parts[key.strip()] = int(value.strip())
        return parts["rows"], parts["cols"]

    def set_cursor_position(self, session_id: str, row: int, col: int) -> str:
        """Move the cursor to an absolute screen position (0-based)."""
        return self._call_tool("set_cursor_position", {
            "session_id": session_id,
            "row": row,
            "col": col,
        })

    def move_cursor(
        self, session_id: str, rows: int = 0, cols: int = 0
    ) -> str:
        """Move the cursor relative to its current position.

        Positive *rows* moves down, negative moves up.
        Positive *cols* moves right, negative moves left.
        """
        return self._call_tool("move_cursor", {
            "session_id": session_id,
            "rows": rows,
            "cols": cols,
        })

    def find_text(self, session_id: str, text: str) -> list[tuple[int, int]]:
        """Find all occurrences of *text* on the screen.

        Returns a list of ``(row, col)`` tuples (0-based).
        Raises :class:`McpError` if the text is not found.
        """
        result = self._call_tool("find_text", {
            "session_id": session_id,
            "text": text,
        })
        matches = []
        for line in result.splitlines():
            parts = {}
            for token in line.split(","):
                key, _, value = token.partition(":")
                parts[key.strip()] = int(value.strip())
            matches.append((parts["row"], parts["col"]))
        return matches

    def wait_for_text(
        self, session_id: str, text: str, timeout: int = 30000
    ) -> str:
        """Wait until *text* appears on the screen.

        Blocks until the text is found or *timeout* (milliseconds) expires.
        """
        return self._call_tool("wait_for_text", {
            "session_id": session_id,
            "text": text,
            "timeout": timeout,
        })

    def read_line(self, session_id: str, row: int) -> str:
        """Read a single line of text from the screen at *row* (0-based)."""
        return self._call_tool("read_line", {
            "session_id": session_id,
            "row": row,
        })

    def read_region(
        self,
        session_id: str,
        row: int,
        col: int,
        num_rows: int,
        num_cols: int,
    ) -> str:
        """Read a rectangular region of text from the screen.

        All coordinates are 0-based.
        """
        return self._call_tool("read_region", {
            "session_id": session_id,
            "row": row,
            "col": col,
            "numRows": num_rows,
            "numCols": num_cols,
        })

    def screenshot(self, session_id: str, path: str) -> str:
        """Capture the terminal screen as a PNG image saved to *path*."""
        return self._call_tool("screenshot", {
            "session_id": session_id,
            "path": path,
        })

    # ------------------------------------------------------------------
    # Input / script tools (require session_id)
    # ------------------------------------------------------------------

    def press_key(self, session_id: str, key: str) -> str:
        """Press a single key on the terminal.

        *key* is one key name, e.g. ``"ENTER"``, ``"F5"``, ``"TAB"``.

        Supported keys: ENTER, F1-F24, TAB, BACKTAB, BACKSPACE, DELETE,
        INSERT, HOME, END, ESCAPE, PAGEUP, PAGEDOWN, FIELDPLUS, FIELDMINUS,
        FIELDEXIT, DUP, ERASEINPUT, ERASEFIELD, ERASEEOF, ATTN, SYSREQ,
        HELP, CLEAR, PRINT, UP, DOWN, LEFT, RIGHT.

        PAGEDOWN shows the next page (5250 Roll Up), PAGEUP the previous
        page (Roll Down).
        """
        return self._call_tool("press_key", {
            "session_id": session_id,
            "key": key,
        })

    def press_keys(self, session_id: str, keys: list[str]) -> str:
        """Press a sequence of keys on the terminal.

        *keys* is an ordered list of key names, e.g. ``["F5", "ENTER"]``.
        Same supported keys as :meth:`press_key`.
        """
        return self._call_tool("press_keys", {
            "session_id": session_id,
            "keys": keys,
        })

    def type_text(self, session_id: str, text: str) -> str:
        """Type a text string at the current cursor position.

        *text* is typed character by character into the current field.
        Does not press Enter or any other key after typing.
        """
        return self._call_tool("type_text", {
            "session_id": session_id,
            "text": text,
        })

    def send_keys(self, session_id: str, keys: str, *, escape_quotes: bool = False) -> str:
        """Send keystrokes to the terminal session.

        *keys* is a space-separated string of key names. Text is quoted:
        ``'"hello" ENTER'``. In the decoded keys string, use ``\\"`` to type a
        double quote and double literal backslashes immediately before a quote.
        Set *escape_quotes* to force escaped quoting in otherwise valid legacy
        sequences.

        Supported keys: ENTER, F1-F24, TAB, BACKSPACE, PAGEUP, PAGEDOWN,
        HOME, END, INSERT, DELETE, ESCAPE, UP, DOWN, LEFT, RIGHT, FIELDEXIT.
        PAGEDOWN shows the next page (5250 Roll Up), PAGEUP the previous
        page (Roll Down).
        """
        args: dict[str, Any] = {"session_id": session_id, "keys": keys}
        if escape_quotes:
            args["escape_quotes"] = True
        return self._call_tool("send_keys", args)

    def run_script(self, session_id: str, script: str) -> str:
        """Execute a 5250script on the terminal session.

        *script* is the full 5250script source code.
        """
        return self._call_tool("run_5250script", {
            "session_id": session_id,
            "script": script,
        })

    def login(
        self, session_id: str, username: str | None = None,
        password: str | None = None,
    ) -> str:
        """Log in to the AS/400 on the given session.

        Omit the password to use saved credentials or prompt in the desktop app.
        A saved profile can supply the username as well. An explicit empty
        password is sent as supplied.
        """
        args = {"session_id": session_id}
        if username is not None:
            args["username"] = username
        if password is not None:
            args["password"] = password
        return self._call_tool("login", args)

    def clear_inputs(self, session_id: str) -> str:
        """Clear modified input fields on the current screen (Erase Input)."""
        return self._call_tool("clear_inputs", {"session_id": session_id})

    # ------------------------------------------------------------------
    # Filesystem tools (no session_id needed)
    # ------------------------------------------------------------------

    def list_files(self, path: str = "") -> str:
        """List files and directories at *path* on the server host."""
        args = {}
        if path:
            args["path"] = path
        return self._call_tool("list_files", args)

    def read_file(self, path: str, *, encoding: str | None = None) -> str:
        """Read text from a server-host file, detecting a Unicode BOM by default."""
        args = {"path": path}
        if encoding is not None:
            args["encoding"] = encoding
        return self._call_tool("read_file", args)

    def write_file(self, path: str, content: str) -> str:
        """Write *content* to a file on the server host filesystem."""
        return self._call_tool("write_file", {"path": path, "content": content})


# ----------------------------------------------------------------------
# CLI demo
# ----------------------------------------------------------------------

if __name__ == "__main__":
    import argparse
    import sys

    parser = argparse.ArgumentParser(description="5250ng MCP client demo")
    parser.add_argument("--mcp-host", default="localhost", help="MCP server host")
    parser.add_argument("--mcp-port", type=int, default=DEFAULT_MCP_PORT,
                        help=f"MCP server port (default: {DEFAULT_MCP_PORT})")
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("--hostname", help="AS/400 hostname to connect to")
    target.add_argument("--profile", help="Saved 5250ng profile to open")
    target.add_argument("--list-saved-sessions", action="store_true", help="List available profiles")
    parser.add_argument("--port", type=int, help="AS/400 TN5250 port (default: 23)")
    parser.add_argument("--tls", action="store_true", help="Use TLS for a hostname")
    parser.add_argument("--username", help="AS/400 username for sign-on")
    parser.add_argument("--password", help="AS/400 password (omit to use the desktop sign-on flow)")
    parser.add_argument("--login", action="store_true", help="Sign on using the saved profile")
    args = parser.parse_args()
    if not args.hostname and (args.port is not None or args.tls):
        parser.error("--port and --tls require --hostname")
    if args.login and not (args.profile or args.username):
        parser.error("--login requires --profile or --username")
    if args.password is not None and not args.username:
        parser.error("--password requires --username")

    client = None
    session_id = None
    try:
        client = Client5250(args.mcp_host, args.mcp_port)
        print("[*] Initializing MCP session ...")
        info = client.initialize()
        print(f"    Server: {info['serverInfo']['name']} v{info['serverInfo']['version']}")

        if args.list_saved_sessions:
            print(client.list_saved_sessions())
            sys.exit(0)

        if args.profile:
            print(f"[*] Opening saved profile {args.profile!r} ...")
            connection = client.create_session_and_wait(profile=args.profile, await_first_screen=True)
        else:
            port = 23 if args.port is None else args.port
            print(f"[*] Creating session to {args.hostname}:{port} (TLS={args.tls}) ...")
            connection = client.create_session_and_wait(args.hostname, port, args.tls, await_first_screen=True)
        session_id = connection.get("session_id")
        if not session_id or not connection.get("ready") or not connection.get("display_ready"):
            raise McpError(connection.get("error") or "The terminal has no confirmed host display.")
        print(f"    Session ID: {session_id}")

        if args.login or args.username:
            print("[*] Signing on ...")
            client.login(session_id, args.username, args.password)

        print("[*] Reading screen ...")
        screen = client.read_screen(session_id)
        print(screen)

        row, col = client.get_cursor_position(session_id)
        print(f"[*] Cursor at row={row}, col={col}")

        print("[*] Closing session ...")
        client.close_session(session_id)
        session_id = None
        print("[*] Done.")

    except (McpError, OSError, http.client.HTTPException) as error:
        print(f"    ERROR: {error}", file=sys.stderr)
        sys.exit(1)
    finally:
        if client is not None:
            if session_id is not None:
                try:
                    client.close_session(session_id)
                except (McpError, OSError, http.client.HTTPException) as error:
                    print(f"    Could not close terminal: {error}", file=sys.stderr)
            try:
                client.close()
            except (McpError, OSError, http.client.HTTPException):
                # Preserve the command's original result if the connection is gone.
                pass
