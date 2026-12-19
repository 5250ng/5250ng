from contextlib import redirect_stderr, redirect_stdout
import http.server
import io
import json
import os
import runpy
import sys
import threading
import time
import unittest
from unittest.mock import Mock, patch

from tools.mcp_client import Client5250, McpError


def response(status, body=None, session_id=None):
    reply = Mock(status=status, reason="test")
    reply.read.return_value = json.dumps(body).encode() if body is not None else b""
    reply.getheader.return_value = session_id
    return reply


class McpProtocolSessionTest(unittest.TestCase):
    def test_initialize_notification_and_delete_use_the_session_header(self):
        client = Client5250()
        info = {"protocolVersion": "2025-06-18"}
        with patch("tools.mcp_client.http.client.HTTPConnection") as factory:
            connection = factory.return_value
            connection.getresponse.side_effect = [
                response(200, {"result": info}, "mcp-test-session"),
                response(202),
                response(200, {"result": {}}),
                response(202),
            ]
            self.assertEqual(client.initialize(), info)
            client.ping()
            client.close()
            client.close()

            initialize, initialized, ping, terminate = connection.request.call_args_list
            self.assertNotIn("Mcp-Session-Id", initialize.kwargs["headers"])
            self.assertNotIn("MCP-Protocol-Version", initialize.kwargs["headers"])
            self.assertEqual(json.loads(initialize.kwargs["body"])["params"]["protocolVersion"], "2025-03-26")
            self.assertIn("text/event-stream", initialize.kwargs["headers"]["Accept"])
            notification = json.loads(initialized.kwargs["body"])
            self.assertEqual(notification["method"], "notifications/initialized")
            self.assertNotIn("id", notification)
            self.assertEqual(terminate.args, ("DELETE", "/mcp"))
            self.assertIsNone(terminate.kwargs["body"])
            for request in (initialized, ping, terminate):
                self.assertEqual(request.kwargs["headers"]["Mcp-Session-Id"], "mcp-test-session")
                self.assertEqual(request.kwargs["headers"]["MCP-Protocol-Version"], "2025-06-18")

    def test_http_timeout_applies_to_requests_and_cleanup(self):
        client = Client5250(timeout=24)
        with patch("tools.mcp_client.http.client.HTTPConnection") as factory:
            connection = factory.return_value
            connection.getresponse.side_effect = [
                response(200, {"result": {"protocolVersion": "2025-03-26"}}, "timeout-session"),
                response(202),
                TimeoutError(),
                TimeoutError(),
                TimeoutError(),
            ]
            client.initialize()
            with self.assertRaisesRegex(McpError, r"POST timed out after 24 seconds"):
                client.ping()
            with self.assertRaisesRegex(McpError, r"POST timed out after 15 seconds"):
                client.close_session("terminal")
            with self.assertRaisesRegex(McpError, r"DELETE timed out after 2 seconds"):
                client.close()
            self.assertEqual([call.kwargs["timeout"] for call in factory.call_args_list],
                             [24, 24, 24, 15, 2])
            self.assertEqual(connection.close.call_count, 5)

    def test_http_timeout_interrupts_a_trickling_response(self):
        class Peer(http.server.BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_POST(self):
                self.send_response(200)
                self.send_header("Content-Length", "200")
                self.end_headers()
                for _ in range(200):
                    try:
                        self.wfile.write(b"x")
                    except OSError:
                        break
                    time.sleep(0.01)

        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as server:
            listener = threading.Thread(target=server.serve_forever)
            listener.start()
            try:
                client = Client5250("127.0.0.1", server.server_port, timeout=0.25)
                with self.assertRaisesRegex(McpError, r"POST timed out"):
                    client.ping()
            finally:
                server.shutdown()
                listener.join()

    def test_expired_session_is_reported_and_can_be_reinitialized(self):
        client = Client5250()
        with patch("tools.mcp_client.http.client.HTTPConnection") as factory:
            connection = factory.return_value
            connection.getresponse.side_effect = [
                response(200, {"result": {"protocolVersion": "2025-03-26"}}, "first"),
                response(202),
                response(404, {"error": "MCP protocol session not found"}),
                response(200, {"result": {"protocolVersion": "2025-03-26"}}, "second"),
                response(202),
            ]
            client.initialize()
            with self.assertRaises(McpError) as error:
                client.ping()
            self.assertEqual(error.exception.code, 404)
            self.assertEqual(str(error.exception), "MCP protocol session not found")
            client.initialize()

            requests = connection.request.call_args_list
            self.assertNotIn("Mcp-Session-Id", requests[3].kwargs["headers"])
            self.assertNotIn("MCP-Protocol-Version", requests[3].kwargs["headers"])
            self.assertEqual(requests[4].kwargs["headers"]["Mcp-Session-Id"], "second")

    def test_cli_deletes_protocol_session_when_tool_call_fails(self):
        error_result = {"isError": True, "content": [{"text": "Test tool failure"}]}
        with patch("http.client.HTTPConnection") as factory:
            connection = factory.return_value
            connection.getresponse.side_effect = [
                response(200, {"result": {"protocolVersion": "2025-03-26",
                                          "serverInfo": {"name": "5250ng", "version": "test"}}},
                         "cleanup-session"),
                response(202),
                response(200, {"result": error_result}),
                response(202),
            ]
            with patch.object(sys, "argv", ["mcp_client.py", "--profile", "Test"]):
                with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                    with self.assertRaises(SystemExit) as exit_status:
                        runpy.run_path("tools/mcp_client.py", run_name="__main__")
            self.assertEqual(exit_status.exception.code, 1)
            cleanup = connection.request.call_args
            self.assertEqual(cleanup.args, ("DELETE", "/mcp"))
            self.assertEqual(cleanup.kwargs["headers"]["Mcp-Session-Id"], "cleanup-session")

    def test_cli_closes_terminal_before_protocol_session_on_read_failure(self):
        with patch("http.client.HTTPConnection") as factory:
            connection = factory.return_value
            connection.getresponse.side_effect = [
                response(200, {"result": {"protocolVersion": "2025-03-26",
                                          "serverInfo": {"name": "5250ng", "version": "test"}}},
                         "cleanup-session"),
                response(202),
                response(200, {"result": {"isError": False, "content": [
                    {"text": "session_id: fixture-terminal"},
                ]}}),
                response(200, {"result": {"isError": True, "content": [
                    {"text": "Test screen read failure"},
                ]}}),
                response(200, {"result": {"isError": False, "content": []}}),
                response(202),
            ]
            stderr = io.StringIO()
            with patch.object(sys, "argv", ["mcp_client.py", "--profile", "Test"]):
                with redirect_stdout(io.StringIO()), redirect_stderr(stderr):
                    with self.assertRaises(SystemExit) as exit_status:
                        runpy.run_path("tools/mcp_client.py", run_name="__main__")

            self.assertEqual(exit_status.exception.code, 1)
            self.assertIn("Test screen read failure", stderr.getvalue())
            close_terminal, close_protocol = connection.request.call_args_list[-2:]
            self.assertEqual(json.loads(close_terminal.kwargs["body"])["params"], {
                "name": "close_session", "arguments": {"session_id": "fixture-terminal"},
            })
            self.assertEqual(close_protocol.args, ("DELETE", "/mcp"))

    def test_cli_closes_protocol_even_when_terminal_cleanup_response_is_malformed(self):
        malformed_cleanup = response(200)
        malformed_cleanup.read.return_value = b"invalid json"
        with patch("http.client.HTTPConnection") as factory:
            connection = factory.return_value
            connection.getresponse.side_effect = [
                response(200, {"result": {"protocolVersion": "2025-03-26",
                                          "serverInfo": {"name": "5250ng", "version": "test"}}},
                         "cleanup-session"),
                response(202),
                response(200, {"result": {"isError": False, "content": [
                    {"text": "session_id: fixture-terminal"},
                ]}}),
                response(200, {"result": {"isError": True, "content": [
                    {"text": "Test screen read failure"},
                ]}}),
                malformed_cleanup,
                response(202),
            ]
            stderr = io.StringIO()
            with patch.object(sys, "argv", ["mcp_client.py", "--profile", "Test"]):
                with redirect_stdout(io.StringIO()), redirect_stderr(stderr):
                    with self.assertRaises(SystemExit) as exit_status:
                        runpy.run_path("tools/mcp_client.py", run_name="__main__")

            self.assertEqual(exit_status.exception.code, 1)
            self.assertIn("Test screen read failure", stderr.getvalue())
            self.assertIn("Invalid JSON in the MCP response", stderr.getvalue())
            close_terminal, close_protocol = connection.request.call_args_list[-2:]
            self.assertEqual(json.loads(close_terminal.kwargs["body"])["params"], {
                "name": "close_session", "arguments": {"session_id": "fixture-terminal"},
            })
            self.assertEqual(close_protocol.args, ("DELETE", "/mcp"))

    def test_cli_fails_when_requested_login_is_rejected(self):
        with patch("http.client.HTTPConnection") as factory:
            connection = factory.return_value
            connection.getresponse.side_effect = [
                response(200, {"result": {"protocolVersion": "2025-03-26",
                                          "serverInfo": {"name": "5250ng", "version": "test"}}},
                         "login-session"),
                response(202),
                response(200, {"result": {"isError": False, "content": [
                    {"text": "session_id: fixture-terminal"},
                ]}}),
                response(200, {"result": {"isError": True, "content": [
                    {"text": "Host rejected sign-on"},
                ]}}),
                response(200, {"result": {"isError": False, "content": []}}),
                response(202),
            ]
            stdout, stderr = io.StringIO(), io.StringIO()
            with patch.object(sys, "argv", ["mcp_client.py", "--profile", "Test", "--login"]):
                with redirect_stdout(stdout), redirect_stderr(stderr):
                    with self.assertRaises(SystemExit) as exit_status:
                        runpy.run_path("tools/mcp_client.py", run_name="__main__")
            self.assertEqual(exit_status.exception.code, 1)
            self.assertIn("Host rejected sign-on", stderr.getvalue())
            self.assertNotIn("Done.", stdout.getvalue())

    def test_environment_token_is_used_on_every_request(self):
        with patch.dict(os.environ, {"MCP_5250NG_TOKEN": "synthetic-env-token"}):
            client = Client5250()
        with patch("tools.mcp_client.http.client.HTTPConnection") as factory:
            connection = factory.return_value
            connection.getresponse.side_effect = [
                response(200, {"result": {"protocolVersion": "2025-03-26"}}, "mcp-test-session"),
                response(202),
                response(200, {"result": {}}),
                response(202),
            ]
            client.initialize()
            client.ping()
            client.close()
            for request in connection.request.call_args_list:
                self.assertEqual(request.kwargs["headers"]["Authorization"], "Bearer synthetic-env-token")

    def test_incompatible_negotiation_closes_without_sending_initialized(self):
        client = Client5250()
        with patch("tools.mcp_client.http.client.HTTPConnection") as factory:
            connection = factory.return_value
            connection.getresponse.side_effect = [
                response(200, {"result": {"protocolVersion": "unsupported"}}, "incompatible"),
                response(202),
            ]
            with self.assertRaises(McpError):
                client.initialize(protocol_version="2025-06-18")
            initialize, terminate = connection.request.call_args_list
            self.assertEqual(json.loads(initialize.kwargs["body"])["params"]["protocolVersion"], "2025-06-18")
            self.assertEqual(terminate.args, ("DELETE", "/mcp"))
            self.assertNotIn("MCP-Protocol-Version", terminate.kwargs["headers"])

    def test_explicit_token_overrides_environment_and_is_not_reported_on_401(self):
        with patch.dict(os.environ, {"MCP_5250NG_TOKEN": "synthetic-env-token"}):
            client = Client5250(token="synthetic-explicit-token")
        with patch("tools.mcp_client.http.client.HTTPConnection") as factory:
            connection = factory.return_value
            connection.getresponse.return_value = response(401, {"error": "synthetic-explicit-token"})
            with self.assertRaises(McpError) as error:
                client.initialize()
            self.assertEqual(error.exception.code, 401)
            self.assertIn("MCP_5250NG_TOKEN", str(error.exception))
            self.assertNotIn("synthetic-explicit-token", str(error.exception))
            headers = connection.request.call_args.kwargs["headers"]
            self.assertEqual(headers["Authorization"], "Bearer synthetic-explicit-token")
