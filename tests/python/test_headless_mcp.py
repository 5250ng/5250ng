"""Start the real application without a display and exercise MCP over HTTP."""

import http.client
import json
import os
import shutil
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest


BINARY = os.path.abspath(sys.argv.pop(1))


class HeadlessMcpTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.directory = Path(work.name)
        self.env = os.environ.copy()
        for key in ("QT_QPA_PLATFORM", "DISPLAY", "WAYLAND_DISPLAY", "MCP_5250NG_TOKEN"):
            self.env.pop(key, None)
        self.env["XDG_CONFIG_HOME"] = work.name
        self.env["XDG_DATA_HOME"] = work.name
        self.request_id = 0

    def start(self, *args, token=None):
        with socket.socket() as reserve:
            reserve.bind(("127.0.0.1", 0))
            self.port = reserve.getsockname()[1]

        if token:
            self.env["MCP_5250NG_TOKEN"] = token
        self.process = subprocess.Popen(
            [BINARY, "--headless", "--enable-mcp-server", "--mcp-server-port", str(self.port), *args],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env=self.env,
        )

        def cleanup():
            if self.process.poll() is None:
                self.process.kill()
            self.process.communicate(timeout=5)

        self.addCleanup(cleanup)
        output = []

        def read_startup():
            for _ in range(2):
                output.append(self.process.stdout.readline())

        reader = threading.Thread(target=read_startup, daemon=True)
        reader.start()
        reader.join(timeout=8)
        self.assertFalse(reader.is_alive(), "The MCP endpoint was not reported")
        self.assertIn(f"http://localhost:{self.port}/mcp", output[0])
        if token:
            self.assertIn("MCP_5250NG_TOKEN", output[1])
            self.assertNotIn(token, output[1])
            self.token = token
        else:
            prefix = "Authorization: Bearer "
            self.assertTrue(output[1].startswith(prefix))
            self.token = output[1][len(prefix):].strip()
            self.assertEqual(len(self.token), 64)

        _, session = self.rpc("initialize", {"protocolVersion": "2025-03-26"})
        self.protocol_session = session
        self.assertTrue(session)

    def request(self, payload):
        headers = {
            "Content-Type": "application/json",
            "Accept": "application/json, text/event-stream",
            "Authorization": f"Bearer {self.token}",
        }
        if hasattr(self, "protocol_session"):
            headers["Mcp-Session-Id"] = self.protocol_session
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
        try:
            conn.request("POST", "/mcp", json.dumps(payload), headers)
            response = conn.getresponse()
            self.assertEqual(response.status, 200)
            return json.loads(response.read()), response.getheader("Mcp-Session-Id")
        finally:
            conn.close()

    def rpc(self, method, params):
        self.request_id += 1
        result, session = self.request(
            {"jsonrpc": "2.0", "id": self.request_id, "method": method, "params": params}
        )
        self.assertIn("result", result, result)
        return result["result"], session

    def tool(self, name, **args):
        return self.rpc("tools/call", {"name": name, "arguments": args})[0]

    def test_create_session_rejects_non_boolean_tls_before_connecting(self):
        self.start()
        with socket.socket() as host:
            host.bind(("127.0.0.1", 0))
            host.listen()
            for value in ("true", 1, None):
                with self.subTest(useTLS=value):
                    result = self.tool("create_session", hostname="127.0.0.1",
                                       port=host.getsockname()[1], useTLS=value)
                    self.assertTrue(result["isError"], result)
                    self.assertIn("useTLS must be a boolean", result["content"][0]["text"])
            host.setblocking(False)
            with self.assertRaises(BlockingIOError):
                host.accept()

    def test_create_waits_for_host_display_after_negotiation(self):
        self.start()
        fixtures = (
            ("text", "001512a0000004000003044004110000c8c5d3d3d6ffef"),
            ("blank", "000c12a00000040000020440ffef"),
            ("silent", None),
        )
        for name, display in fixtures:
            with self.subTest(display=name), socket.socket() as host:
                host.bind(("127.0.0.1", 0))
                host.listen()
                host.settimeout(4)
                host_errors = []

                def serve():
                    try:
                        conn, _ = host.accept()
                        with conn:
                            conn.settimeout(4)
                            conn.sendall(bytes.fromhex("fffb00fffd00fffb19fffd19fffd18fffa1801fff0"))
                            # Neither a No-Op nor a keyboard-only write supplies a display.
                            conn.sendall(bytes.fromhex("000a12a0000004000000ffef"
                                                       "000e12a000000400000304110008ffef"))
                            if display:
                                time.sleep(0.35)
                                conn.sendall(bytes.fromhex(display))
                            while conn.recv(4096):
                                pass
                    except OSError as error:
                        host_errors.append(error)

                thread = threading.Thread(target=serve, daemon=True)
                thread.start()
                start = time.monotonic()
                result = self.tool("create_session", hostname="127.0.0.1",
                                   port=host.getsockname()[1], await_ready_seconds=2 if display else 1,
                                   await_first_screen=True)
                outcome = result["_meta"]["5250ng/connection"]
                session_id = outcome["session_id"]
                try:
                    self.assertTrue(outcome["ready"], outcome)
                    self.assertEqual(outcome["display_ready"], display is not None, result)
                    if display:
                        self.assertFalse(result["isError"], result)
                        self.assertGreaterEqual(time.monotonic() - start, 0.30)
                        if name == "text":
                            screen = self.tool("read_screen", session_id=session_id)
                            self.assertIn("HELLO", screen["content"][0]["text"])
                    else:
                        self.assertTrue(result["isError"], result)
                        self.assertEqual(outcome["status"], "timeout")
                        self.assertIn("first display", outcome["error"])
                finally:
                    self.tool("close_session", session_id=session_id)
                    thread.join(timeout=5)
                self.assertFalse(thread.is_alive())
                self.assertEqual(host_errors, [])

    def test_python_cli_reads_delayed_host_display_and_closes(self):
        self.start()
        with socket.socket() as host:
            host.bind(("127.0.0.1", 0))
            host.listen()
            host.settimeout(5)
            host_closed = threading.Event()

            def serve():
                conn, _ = host.accept()
                with conn:
                    conn.settimeout(5)
                    conn.sendall(bytes.fromhex("fffb00fffd00fffb19fffd19fffd18fffa1801fff0"))
                    conn.sendall(bytes.fromhex("000e12a000000400000304110008ffef"))
                    time.sleep(0.5)
                    conn.sendall(bytes.fromhex("001612a0000004000003044004110000d9c5e5c9c5e6ffef"))
                    while conn.recv(4096):
                        pass
                host_closed.set()

            threading.Thread(target=serve, daemon=True).start()
            result = subprocess.run(
                [sys.executable, str(Path(__file__).resolve().parents[2] / "tools/mcp_client.py"),
                 "--mcp-host", "127.0.0.1", "--mcp-port", str(self.port),
                 "--hostname", "127.0.0.1", "--port", str(host.getsockname()[1])],
                env={**self.env, "MCP_5250NG_TOKEN": self.token},
                capture_output=True, text=True, timeout=8,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("REVIEW", result.stdout)
            self.assertTrue(host_closed.wait(timeout=4))
            self.assertEqual(self.tool("list_sessions")["_meta"]["5250ng/connections"], [])

    @unittest.skipUnless(sys.platform.startswith("linux"), "Checks Linux display discovery")
    def test_help_and_version_without_display(self):
        for display in ({}, {"DISPLAY": ":9999", "WAYLAND_DISPLAY": "missing-socket"}):
            for option, expected in (("--help", "--enable-mcp-server"), ("-h", "Usage:"),
                                     ("--help-all", "Usage:"), ("--version", "5250ng"),
                                     ("-v", "5250ng")):
                with self.subTest(option=option, display=display):
                    result = subprocess.run([BINARY, option], env={**self.env, **display},
                                            capture_output=True, text=True, timeout=5)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertIn(expected, result.stdout)

    def test_requires_mcp(self):
        process = subprocess.run(
            [BINARY, "--headless"], env=self.env, capture_output=True, text=True, timeout=5
        )
        self.assertNotEqual(process.returncode, 0)
        self.assertIn("--headless requires --enable-mcp-server", process.stderr)

    def test_session_file_rejects_non_boolean_tls_before_connecting(self):
        profile = self.directory / "session.json"
        with socket.socket() as host:
            host.bind(("127.0.0.1", 0))
            host.listen()
            profile.write_text(json.dumps({
                "hostname": "127.0.0.1", "port": host.getsockname()[1], "useTLS": "true",
            }))
            result = subprocess.run(
                [BINARY, "--headless", "--enable-mcp-server",
                 "--load-session-from-file", str(profile)],
                env=self.env, capture_output=True, text=True, timeout=5,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("useTLS must be a boolean", result.stderr)
            host.setblocking(False)
            with self.assertRaises(BlockingIOError):
                host.accept()

    def test_startup_session_screenshots_and_quit(self):
        listener = socket.socket()
        self.addCleanup(listener.close)
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(8)

        send_second_screen = threading.Event()

        def serve():
            conn, _ = listener.accept()
            with conn:
                # Telnet binary and EOR, TERMINAL-TYPE SEND, then a Write To Display.
                conn.sendall(bytes.fromhex("fffb00fffd00fffb19fffd19fffd18fffa1801fff0"))
                conn.sendall(bytes.fromhex("001512a0000004000003044004110000c8c5d3d3d6ffef"))
                if send_second_screen.wait(timeout=8):
                    conn.sendall(bytes.fromhex("001512a0000004000003044004110000e6d6d9d3c4ffef"))
                conn.settimeout(12)
                try:
                    while conn.recv(4096):
                        pass
                except (TimeoutError, ConnectionResetError):
                    pass

        threading.Thread(target=serve, daemon=True).start()
        host_port = listener.getsockname()[1]
        self.start("--host", "127.0.0.1", "--port", str(host_port))

        registered = []
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline:
            response = self.tool("list_sessions")
            registered = response["_meta"]["5250ng/connections"]
            if registered and registered[0]["state"] == "ready":
                break
            time.sleep(0.05)
        self.assertEqual(len(registered), 1)
        self.assertEqual(registered[0]["state"], "ready")
        args = {"session_id": registered[0]["session_id"]}

        deadline = time.monotonic() + 5
        while True:
            screen = self.tool("read_screen", **args)["content"][0]["text"]
            if "HELLO" in screen or time.monotonic() >= deadline:
                break
            time.sleep(0.05)
        self.assertIn("HELLO", screen)
        login = self.tool("login", username="TEST", **args)
        self.assertTrue(login["isError"])
        self.assertIn("Headless login", login["content"][0]["text"])

        for dimensions, expected in (({}, (1280, 720)), ({"width": 641, "height": 361}, (641, 361))):
            path = self.directory / f"capture-{expected[0]}.png"
            result = self.tool("screenshot", path=str(path), **args, **dimensions)
            self.assertFalse(result.get("isError"), result)
            png = path.read_bytes()
            self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
            self.assertEqual(struct.unpack_from(">II", png, 16), expected)
        refusal = self.tool("screenshot", path=str(path), width=0, **args)
        self.assertTrue(refusal["isError"])

        capture = self.directory / "session.pcap"
        started = self.tool("start_pcap_recording", path=str(capture), **args)
        self.assertFalse(started.get("isError"), started)
        ffmpeg = shutil.which("ffmpeg")
        video = self.directory / "session.mp4"
        if ffmpeg:
            unknown = self.tool("start_video_recording", path=str(video), format="mp4",
                                theme="missing-test-theme", **args)
            self.assertTrue(unknown["isError"])
            self.assertIn("missing-test-theme", unknown["content"][0]["text"])
            self.assertFalse(video.exists())
            video_start = self.tool("start_video_recording", path=str(video), format="mp4",
                                    width=641, height=361, theme="classic_white", **args)
            self.assertFalse(video_start.get("isError"), video_start)
            video_status = self.tool("video_recording_status", **args)
            self.assertEqual(json.loads(video_status["content"][0]["text"])["theme"], "classic_white")
        send_second_screen.set()
        result = self.tool("wait_for_text", text="WORLD", timeout=2500, **args)
        self.assertFalse(result.get("isError"), result)
        self.assertIn("WORLD", self.tool("read_screen", **args)["content"][0]["text"])
        result = self.tool("stop_pcap_recording", **args)
        self.assertFalse(result.get("isError"), result)
        self.assertIn(bytes.fromhex("e6d6d9d3c4"), capture.read_bytes())

        if ffmpeg:
            result = self.tool("stop_video_recording", **args)
            self.assertFalse(result.get("isError"), result)
            decoded = subprocess.run(
                [ffmpeg, "-v", "error", "-i", str(video), "-frames:v", "1",
                 "-f", "rawvideo", "-pix_fmt", "rgba", "pipe:1"],
                capture_output=True, timeout=10,
            )
            self.assertEqual(decoded.returncode, 0, decoded.stderr)
            self.assertEqual(len(decoded.stdout), 641 * 361 * 4)
            offline = self.directory / "offline.mp4"
            invalid = self.tool("render_pcap_to_video", pcap_path=str(capture), path=str(offline),
                                format="mp4", stream=0)
            self.assertTrue(invalid["isError"])
            self.assertFalse(offline.exists())
            rendered = self.tool("render_pcap_to_video", pcap_path=str(capture), path=str(offline),
                                 format="mp4", theme="classic_white", width=320, height=200)
            self.assertFalse(rendered["isError"], rendered)
            info = json.loads(rendered["content"][0]["text"])
            self.assertEqual(info["theme"], "classic_white")
            self.assertGreater(info["records_rendered"], 0)
            self.assertGreater(info["frames"], 0)
            self.assertTrue(offline.is_file())

        # A separate in-flight request is cancelled during shutdown.
        threading.Thread(target=serve, daemon=True).start()
        other = self.tool("create_session", hostname="127.0.0.1", port=host_port,
                          await_ready_seconds=2)
        other_id = other["_meta"]["5250ng/connection"]["session_id"]
        wait_args = {"session_id": other_id}
        def wait_until_shutdown():
            try:
                self.tool("wait_for_text", text="ABSENT", timeout=4000, **wait_args)
            except (ConnectionError, http.client.RemoteDisconnected):
                pass

        wait_thread = threading.Thread(target=wait_until_shutdown, daemon=True)
        wait_thread.start()
        time.sleep(0.1)

        # The quit acknowledgement must survive a later, deferred call in the same batch.
        batch = [
            {"jsonrpc": "2.0", "id": "quit", "method": "tools/call",
             "params": {"name": "quit", "arguments": {}}},
            {"jsonrpc": "2.0", "id": "wait", "method": "tools/call",
             "params": {"name": "wait_for_text", "arguments": dict(args, text="ABSENT", timeout=100)}},
        ]
        responses, _ = self.request(batch)
        self.assertEqual([response["id"] for response in responses], ["quit", "wait"])
        self.assertFalse(responses[0]["result"].get("isError"))
        self.assertEqual(self.process.wait(timeout=5), 0)
        wait_thread.join(timeout=5)
        self.assertFalse(wait_thread.is_alive())


    @unittest.skipUnless(hasattr(os, "mkfifo"), "Requires POSIX named pipes")
    def test_linked_startup_script_falls_back_when_replaced_by_named_pipe(self):
        linked = self.directory / "linked.5250script"
        os.mkfifo(linked)
        self.check_file_profile_runs_startup_script({
            "startupScriptLinked": True,
            "startupScriptPath": str(linked),
        })

    def test_file_profile_runs_startup_script_without_dialogs(self):
        self.check_file_profile_runs_startup_script({})

    def check_file_profile_runs_startup_script(self, script_options):
        listener = socket.socket()
        self.addCleanup(listener.close)
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(8)
        pressed = threading.Event()

        def serve():
            conn, _ = listener.accept()
            with conn:
                conn.sendall(bytes.fromhex("fffb00fffd00fffb19fffd19fffd18fffa1801fff0"))
                conn.settimeout(8)
                stream = bytearray()
                while not pressed.is_set():
                    data = conn.recv(4096)
                    if not data:
                        break
                    stream.extend(data)
                    if bytes.fromhex("000a12a0000004400000ffef") in stream:
                        pressed.set()
                if pressed.is_set():
                    while conn.recv(4096):
                        pass

        threading.Thread(target=serve, daemon=True).start()
        profile = self.directory / "session.json"
        profile.write_text(json.dumps({
            "name": "unattended startup",
            "hostname": "127.0.0.1",
            "port": listener.getsockname()[1],
            "startupScriptSource": "PAUSE\nPRESS ATTN",
            **script_options,
        }), encoding="utf-8")
        self.start("-f", str(profile))
        self.assertTrue(pressed.wait(timeout=6), "The headless startup script did not send Attention")
        self.assertFalse(self.tool("quit").get("isError"))
        self.assertEqual(self.process.wait(timeout=5), 0)

    def test_mcp_catalog_advertises_themed_capture_contracts(self):
        self.start()
        result, _ = self.rpc("tools/list", {})
        tools = {item["name"]: item["inputSchema"] for item in result["tools"]}
        expected = {
            "render_pcap_to_video", "screenshot", "start_video_recording", "list_themes", "get_theme",
            "theme_background_set_image", "theme_background_set_color", "theme_background_remove",
            "theme_crt_set", "theme_crt_remove", "theme_reset_session", "theme_set_from_file",
            "theme_import", "theme_export",
        }
        self.assertTrue(expected.issubset(tools), expected.difference(tools))
        for tool in ("screenshot", "start_video_recording", "render_pcap_to_video"):
            self.assertIn("theme", tools[tool]["properties"])
        for tool in ("theme_background_set_image", "theme_background_set_color", "theme_background_remove",
                     "theme_crt_set", "theme_crt_remove", "theme_reset_session", "theme_set_from_file"):
            self.assertIn("session_id", tools[tool]["required"])
        self.assertEqual(len(tools["theme_export"]["oneOf"]), 2)

    def test_screenshot_theme_is_capture_only(self):
        self.start()
        opened = self.tool("create_session", hostname="127.0.0.1", port=1)
        args = {"session_id": opened["_meta"]["5250ng/connection"]["session_id"], "width": 320, "height": 200}
        path = self.directory / "selected.png"
        invalid = self.tool("screenshot", path=str(path), theme="missing-theme", **args)
        self.assertTrue(invalid["isError"])
        self.assertFalse(path.exists())
        self.assertIn("missing-theme", invalid["content"][0]["text"])
        self.assertFalse(self.tool("screenshot", path=str(path), theme="classic_white", **args)["isError"])
        default_path = self.directory / "default.png"
        self.assertFalse(self.tool("screenshot", path=str(default_path), **args)["isError"])
        self.assertNotEqual(path.read_bytes(), default_path.read_bytes())
        current = self.tool("list_themes", session_id=args["session_id"])
        self.assertEqual(json.loads(current["content"][0]["text"])["session"]["id"], "ibm_infowindow_ii")

    def test_list_themes_reports_default_and_session_appearance(self):
        self.start()
        result = self.tool("list_themes")
        self.assertFalse(result["isError"], result)
        catalog = json.loads(result["content"][0]["text"])
        self.assertEqual(catalog["default_theme_id"], "ibm_infowindow_ii")
        self.assertTrue(any(t["id"] == "ibm_infowindow_ii" and t["builtin"] for t in catalog["themes"]))
        self.assertTrue(self.tool("list_themes", session_id="unknown")["isError"])

        session = self.tool("create_session", hostname="127.0.0.1", port=1)
        session_id = session["_meta"]["5250ng/connection"]["session_id"]
        result = self.tool("list_themes", session_id=session_id)
        self.assertFalse(result["isError"], result)
        current = json.loads(result["content"][0]["text"])["session"]
        self.assertEqual(current["id"], "ibm_infowindow_ii")
        self.assertEqual(current["source"], "profile")
        self.assertIn("hasImage", current["background"])
        self.assertIn("enabled", current["crt"])

    def test_session_background_and_crt_settings(self):
        self.start()
        opened = self.tool("create_session", hostname="127.0.0.1", port=1)
        args = {"session_id": opened["_meta"]["5250ng/connection"]["session_id"]}

        def appearance():
            result = self.tool("list_themes", **args)
            self.assertFalse(result["isError"], result)
            return json.loads(result["content"][0]["text"])["session"]

        picture = self.directory / "background.ppm"
        picture.write_bytes(b"P6\n2 1\n255\n" + bytes([255, 0, 0, 0, 0, 255]))
        invalid = self.tool("theme_background_set_image", path=str(picture), layout="bogus", **args)
        self.assertTrue(invalid["isError"])
        self.assertFalse(appearance()["background"]["hasImage"])
        result = self.tool("theme_background_set_image", path=str(picture), layout="fit",
                           opacity=0.5, screen_opacity=0.25, **args)
        self.assertFalse(result["isError"], result)
        background = appearance()["background"]
        self.assertTrue(background["hasImage"])
        self.assertEqual(background["layout"], "fit")
        self.assertEqual(background["opacity"], 0.5)
        self.assertEqual(background["screen_opacity"], 0.25)
        self.assertTrue(self.tool("theme_background_set_color", color="red", **args)["isError"])
        self.assertFalse(self.tool("theme_background_set_color", color="#3fa040", **args)["isError"])
        self.assertEqual(appearance()["background"]["color"], "#3fa040")
        self.assertTrue(appearance()["background"]["hasImage"])
        self.assertFalse(self.tool("theme_background_remove", **args)["isError"])
        self.assertFalse(appearance()["background"]["hasImage"])
        self.assertEqual(appearance()["background"]["color"], "#3fa040")
        original_crt = appearance()["crt"]
        self.assertTrue(self.tool("theme_crt_set", scanline_intensity=1.1, **args)["isError"])
        self.assertEqual(appearance()["crt"], original_crt)
        self.assertFalse(self.tool("theme_crt_set", scanline_intensity=0.8, **args)["isError"])
        self.assertTrue(appearance()["crt"]["enabled"])
        self.assertEqual(appearance()["crt"]["scanline_intensity"], 0.8)
        self.assertFalse(self.tool("theme_crt_remove", **args)["isError"])
        self.assertFalse(appearance()["crt"]["enabled"])
        reset = self.tool("theme_reset_session", **args)
        self.assertFalse(reset["isError"], reset)
        self.assertEqual(set(json.loads(reset["content"][0]["text"])["cleared"]),
                         {"background_image", "background_color", "crt"})
        self.assertEqual(appearance()["source"], "profile")
        self.assertNotEqual(appearance()["background"]["color"], "#3fa040")
        reset_again = self.tool("theme_reset_session", **args)
        self.assertEqual(json.loads(reset_again["content"][0]["text"])["cleared"], [])

    def test_background_image_detection_preserves_suffix_hints(self):
        self.start()
        opened = self.tool("create_session", hostname="127.0.0.1", port=1)
        args = {"session_id": opened["_meta"]["5250ng/connection"]["session_id"]}

        dib = self.directory / "red.dib"
        # A 1x1 24-bit DIB uses a BITMAPINFOHEADER and a padded BGR pixel.
        dib.write_bytes(struct.pack("<IiiHHIIiiII", 40, 1, 1, 1, 24, 0, 4, 0, 0, 0, 0)
                        + bytes([0, 0, 255, 0]))
        mislabeled_ppm = self.directory / "red.png"
        mislabeled_ppm.write_bytes(b"P6\n1 1\n255\n" + bytes([255, 0, 0]))
        for source in (dib, mislabeled_ppm):
            with self.subTest(source=source):
                result = self.tool("theme_background_set_image", path=str(source), **args)
                self.assertFalse(result["isError"], result)

    @unittest.skipUnless(hasattr(os, "mkfifo"), "requires Unix named pipes")
    def test_background_image_rejects_named_pipes(self):
        self.start()
        opened = self.tool("create_session", hostname="127.0.0.1", port=1)
        args = {"session_id": opened["_meta"]["5250ng/connection"]["session_id"]}

        picture = self.directory / "regular.ppm"
        picture.write_bytes(b"P6\n1 1\n255\n" + bytes([255, 0, 0]))
        picture_link = self.directory / "regular-link.ppm"
        picture_link.symlink_to(picture)
        valid = self.tool("theme_background_set_image", path=str(picture_link), **args)
        self.assertFalse(valid["isError"], valid)

        fifo = self.directory / "blocked.ppm"
        os.mkfifo(fifo)
        fifo_link = self.directory / "blocked-link.ppm"
        fifo_link.symlink_to(fifo)
        for source in (fifo, fifo_link, self.directory):
            with self.subTest(source=source):
                result = self.tool("theme_background_set_image", path=str(source), **args)
                self.assertTrue(result["isError"], result)
                message = result["content"][0]["text"]
                self.assertIn("regular file", message)
                self.assertIn(str(source), message)

        self.rpc("ping", {})
        state = self.tool("list_themes", **args)
        current = json.loads(state["content"][0]["text"])["session"]["background"]
        self.assertTrue(current["hasImage"])
        self.assertEqual(current["path"], str(picture_link))

    def test_theme_file_applies_without_registering_or_persisting(self):
        self.start()
        opened = self.tool("create_session", hostname="127.0.0.1", port=1)
        args = {"session_id": opened["_meta"]["5250ng/connection"]["session_id"]}
        path = self.directory / "session.5250theme"
        path.write_text(json.dumps({"id": "test-in-memory-theme", "displayName": "Test",
                                    "parentThemeId": "classic_white",
                                    "background": {"color": "#223344"}}), encoding="utf-8")
        result = self.tool("theme_set_from_file", path=str(path), **args)
        self.assertFalse(result["isError"], result)
        self.assertEqual(json.loads(result["content"][0]["text"])["id"], "test-in-memory-theme")
        state = self.tool("list_themes", **args)
        active = json.loads(state["content"][0]["text"])["session"]
        self.assertEqual(active["source"], "file")
        self.assertEqual(active["background"]["color"], "#223344")
        self.assertTrue(self.tool("get_theme", id="test-in-memory-theme")["isError"])
        reset = self.tool("theme_reset_session", **args)
        self.assertEqual(json.loads(reset["content"][0]["text"])["id"], "ibm_infowindow_ii")

    @unittest.skipUnless(sys.platform.startswith("linux"), "uses isolated XDG theme storage")
    def test_theme_import_is_immediately_visible_and_renames_collisions(self):
        self.start()
        path = self.directory / "library.json"
        path.write_text(json.dumps({"id": "classic_white", "displayName": "User theme",
                                    "colors": {"green": "#112233"}}), encoding="utf-8")
        result = self.tool("theme_import", path=str(path))
        self.assertFalse(result["isError"], result)
        imported = json.loads(result["content"][0]["text"])
        self.assertTrue(imported["renamed"])
        self.assertEqual(imported["original_id"], "classic_white")
        lookup = self.tool("get_theme", id=imported["id"])
        theme = json.loads(lookup["content"][0]["text"])
        self.assertFalse(theme["builtin"])
        self.assertEqual(theme["colors"]["green"], "#112233")

    def test_theme_export_preserves_session_overrides_and_embeds_image(self):
        self.start()
        opened = self.tool("create_session", hostname="127.0.0.1", port=1)
        args = {"session_id": opened["_meta"]["5250ng/connection"]["session_id"]}
        picture = self.directory / "pattern.ppm"
        picture.write_bytes(b"P6\n1 1\n255\n" + bytes([255, 0, 0]))
        self.assertFalse(self.tool("theme_background_set_image", path=str(picture), **args)["isError"])
        self.assertFalse(self.tool("theme_background_set_color", color="#122334", **args)["isError"])
        path = self.directory / "export.5250theme"
        path.write_text("previous contents", encoding="utf-8")
        invalid = self.tool("theme_export", id="classic_white", path=str(path), **args)
        self.assertTrue(invalid["isError"])
        self.assertEqual(path.read_text(encoding="utf-8"), "previous contents")
        export = self.tool("theme_export", path=str(path), **args)
        self.assertFalse(export["isError"], export)
        self.assertTrue(json.loads(export["content"][0]["text"])["image_embedded"])
        saved = json.loads(path.read_text(encoding="utf-8"))
        self.assertEqual(saved["background"]["color"], "#122334")
        self.assertIn("imageData", saved["background"])
        self.assertNotIn("imagePath", saved["background"])
        reload = self.tool("theme_set_from_file", path=str(path), **args)
        self.assertFalse(reload["isError"], reload)

    @unittest.skipUnless(os.name == "posix", "uses Unix directory permissions")
    def test_list_files_reports_unreadable_directory(self):
        self.start()
        folder = self.directory / "listing"
        folder.mkdir()

        empty = self.tool("list_files", path=str(folder))
        self.assertFalse(empty["isError"], empty)
        self.assertEqual(empty["content"][0]["text"], "(empty directory)")

        (folder / "present.txt").write_text("contents", encoding="utf-8")
        readable = self.tool("list_files", path=str(folder))
        self.assertFalse(readable["isError"], readable)
        self.assertIn("present.txt", readable["content"][0]["text"])

        self.addCleanup(folder.chmod, 0o700)
        folder.chmod(0)
        try:
            os.listdir(folder)
        except PermissionError:
            pass
        else:
            self.skipTest("directory permissions do not prevent enumeration for this user")

        unreadable = self.tool("list_files", path=str(folder))
        self.assertTrue(unreadable["isError"], unreadable)
        message = unreadable["content"][0]["text"]
        self.assertIn("Could not read directory", message)
        self.assertIn(str(folder), message)

    def test_get_theme_returns_resolved_theme_json(self):
        self.start()
        result = self.tool("get_theme", id="ibm_infowindow_ii")
        self.assertFalse(result["isError"], result)
        theme = json.loads(result["content"][0]["text"])
        self.assertEqual(theme["id"], "ibm_infowindow_ii")
        self.assertTrue(theme["builtin"])
        self.assertIn("green", theme["colors"])
        self.assertFalse(theme["background"]["hasImage"])
        self.assertNotIn("imageData", theme["background"])
        invalid = self.tool("get_theme", id="unknown-test-theme")
        self.assertTrue(invalid["isError"])
        self.assertIn("unknown-test-theme", invalid["content"][0]["text"])
        self.assertIn("list_themes", invalid["content"][0]["text"])

    def test_supplied_token(self):
        self.start(token="x" * 36)
        self.assertFalse(self.tool("quit").get("isError"))
        self.assertEqual(self.process.wait(timeout=5), 0)


if __name__ == "__main__":
    unittest.main()
