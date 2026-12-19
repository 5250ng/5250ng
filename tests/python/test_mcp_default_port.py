from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import runpy
import sys
import unittest
from unittest.mock import patch

from tools.mcp_client import Client5250, DEFAULT_HTTP_TIMEOUT


class McpDefaultPortTest(unittest.TestCase):
    def test_client_uses_server_default(self):
        with patch("tools.mcp_client.http.client.HTTPConnection") as connection:
            response = connection.return_value.getresponse.return_value
            response.status = 200
            response.read.return_value = b""
            Client5250().ping()
            connection.assert_called_once_with("localhost", 9250, timeout=DEFAULT_HTTP_TIMEOUT)

    def test_demo_uses_server_default_and_honors_override(self):
        for args, port in (([], 9250), (["--mcp-port", "9750"], 9750)):
            with self.subTest(port=port):
                with patch.object(sys, "argv", ["mcp_client.py", "--hostname", "test", *args]):
                    with patch("http.client.HTTPConnection", side_effect=ConnectionError) as connection:
                        with redirect_stdout(StringIO()), redirect_stderr(StringIO()):
                            with self.assertRaises(SystemExit) as exited:
                                runpy.run_path("tools/mcp_client.py", run_name="__main__")
                        self.assertEqual(exited.exception.code, 1)
                        connection.assert_called_once_with("localhost", port, timeout=DEFAULT_HTTP_TIMEOUT)
