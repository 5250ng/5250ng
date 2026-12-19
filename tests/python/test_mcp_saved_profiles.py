import io
import json
import runpy
import sys
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest.mock import patch

from tools.mcp_client import Client5250


class McpSavedProfileTest(unittest.TestCase):
    def setUp(self):
        self.client = Client5250()

    def test_create_saved_and_explicit_sessions(self):
        with patch.object(self.client, "_call_tool", return_value="session_id: test") as call:
            self.assertEqual(self.client.create_session(profile="Production"), "test")
            call.assert_called_once_with("create_session", {"profile": "Production"})
            call.reset_mock()
            self.assertEqual(self.client.create_session("localhost", 992, True), "test")
            call.assert_called_once_with("create_session", {
                "hostname": "localhost", "port": 992, "useTLS": True,
            })
            with self.assertRaises(ValueError):
                self.client.create_session("localhost", profile="Production")

    def test_create_session_wait_returns_structured_failure(self):
        state = {"session_id": "test", "status": "failed", "error": "Connection refused"}
        response = {"isError": True, "_meta": {"5250ng/connection": state}}
        with patch.object(self.client, "_rpc", return_value=response) as rpc:
            self.assertEqual(self.client.create_session_and_wait(
                profile="Production", await_ready_seconds=2), state)
            rpc.assert_called_once_with("tools/call", {"name": "create_session", "arguments": {
                "profile": "Production", "await_ready_seconds": 2,
            }})
        with self.assertRaises(ValueError):
            self.client.create_session_and_wait("localhost", await_ready_seconds=True)

    def test_login_preserves_absent_and_explicit_passwords(self):
        for arguments, expected in (
            ((), {}),
            (("USER",), {"username": "USER"}),
            (("USER", None), {"username": "USER"}),
            (("USER", ""), {"username": "USER", "password": ""}),
            (("USER", "explicit"), {"username": "USER", "password": "explicit"}),
        ):
            with self.subTest(arguments=arguments):
                with patch.object(self.client, "_call_tool") as call:
                    self.client.login("test", *arguments)
                    call.assert_called_once_with("login", {"session_id": "test", **expected})

    def test_list_saved_profiles(self):
        with patch.object(self.client, "_call_tool", return_value="Production") as call:
            self.assertEqual(self.client.list_saved_sessions(), "Production")
            call.assert_called_once_with("list_saved_sessions")


class McpSavedProfileCliTest(unittest.TestCase):
    def run_demo(self, argv, *, outcome=None, expected_exit=0):
        if outcome is None:
            outcome = {"session_id": "test", "ready": True, "display_ready": True}
        responses = {
            "get_cursor_position": "row: 0, col: 0",
            "list_saved_sessions": "Production",
        }
        requests = []
        output = io.StringIO()

        with patch("http.client.HTTPConnection") as factory:
            connection = factory.return_value

            def request(*args, **kwargs):
                requests.append(json.loads(kwargs["body"]))

            def respond():
                request = requests[-1]
                if request["method"] == "initialize":
                    result = {"protocolVersion": "2025-03-26",
                              "serverInfo": {"name": "5250ng", "version": "test"}}
                elif request["method"] == "notifications/initialized":
                    return b""
                else:
                    name = request["params"]["name"]
                    result = {"content": [{"text": responses.get(name, "")}]}
                    if name == "create_session":
                        result["_meta"] = {"5250ng/connection": outcome}
                        result["isError"] = bool(outcome.get("error"))
                return json.dumps({"result": result}).encode()

            connection.request.side_effect = request
            response = connection.getresponse.return_value
            response.status = 200
            response.getheader.return_value = None
            response.read.side_effect = respond
            with (patch.object(sys, "argv", ["mcp_client.py", *argv]),
                  redirect_stdout(output), redirect_stderr(io.StringIO())):
                exit_code = 0
                try:
                    runpy.run_path("tools/mcp_client.py", run_name="__main__")
                except SystemExit as exc:
                    exit_code = exc.code
                self.assertEqual(exit_code, expected_exit)
        return [r["params"] for r in requests if r["method"] == "tools/call"], output.getvalue()

    def test_saved_profile_login_omits_password(self):
        requests, _ = self.run_demo(["--profile", "Production", "--login"])
        self.assertEqual(requests[:2], [
            {"name": "create_session", "arguments": {
                "profile": "Production", "await_ready_seconds": 15, "await_first_screen": True,
            }},
            {"name": "login", "arguments": {"session_id": "test"}},
        ])

    def test_username_without_password_uses_desktop_prompt(self):
        requests, _ = self.run_demo(["--hostname", "test", "--username", "USER"])
        self.assertEqual(requests[1], {
            "name": "login", "arguments": {"session_id": "test", "username": "USER"},
        })

    def test_timeout_closes_created_terminal_before_exiting(self):
        requests, output = self.run_demo(
            ["--hostname", "test"], expected_exit=1,
            outcome={"session_id": "test", "ready": True, "display_ready": False,
                     "status": "timeout", "error": "Timed out waiting for the host's first display."},
        )
        self.assertEqual([request["name"] for request in requests], ["create_session", "close_session"])
        self.assertEqual(requests[1]["arguments"], {"session_id": "test"})
        self.assertNotIn("Reading screen", output)

    def test_list_does_not_open_a_session(self):
        requests, output = self.run_demo(["--list-saved-sessions"])
        self.assertEqual(requests, [{"name": "list_saved_sessions", "arguments": {}}])
        self.assertIn("Production", output)
