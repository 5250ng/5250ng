import json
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
        info = {"protocolVersion": "2025-03-26"}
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
            self.assertIn("text/event-stream", initialize.kwargs["headers"]["Accept"])
            notification = json.loads(initialized.kwargs["body"])
            self.assertEqual(notification["method"], "notifications/initialized")
            self.assertNotIn("id", notification)
            self.assertEqual(terminate.args, ("DELETE", "/mcp"))
            self.assertIsNone(terminate.kwargs["body"])
            for request in (initialized, ping, terminate):
                self.assertEqual(request.kwargs["headers"]["Mcp-Session-Id"], "mcp-test-session")

    def test_expired_session_is_reported_and_can_be_reinitialized(self):
        client = Client5250()
        with patch("tools.mcp_client.http.client.HTTPConnection") as factory:
            connection = factory.return_value
            connection.getresponse.side_effect = [
                response(200, {"result": {}}, "first"),
                response(202),
                response(404, {"error": "MCP protocol session not found"}),
                response(200, {"result": {}}, "second"),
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
            self.assertEqual(requests[4].kwargs["headers"]["Mcp-Session-Id"], "second")
