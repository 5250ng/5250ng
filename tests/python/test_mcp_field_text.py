import unittest
from unittest.mock import patch

from tools.mcp_client import Client5250


class McpFieldTextTest(unittest.TestCase):
    def test_field_text_is_preserved_verbatim(self):
        client = Client5250()
        for value in ("Last, First", '"YES"', 'x, text: "y"', ""):
            with self.subTest(value=value):
                response = (
                    'startRow: 0, startCol: 2, length: 20, protected: false, '
                    f'modified: true, text: "{value}"'
                )
                with patch.object(client, "_call_tool", return_value=response):
                    self.assertEqual(client.get_field_at("test", 0, 2), {
                        "startRow": 0, "startCol": 2, "length": 20,
                        "protected": False, "modified": True, "text": value,
                    })
