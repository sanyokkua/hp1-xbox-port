# SPDX-License-Identifier: MIT
"""summary.json records the SHA-1 of the binary it was made from, so a tool that pairs the disasm output with an XBE
(tools/seedcheck.py) can refuse a pair that does not belong together."""
import hashlib
import json
import os
import sys
import tempfile
import unittest
from types import SimpleNamespace

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.disasm.output import OutputWriter  # noqa: E402


class _Counts:
    def summary(self):
        return {"total_functions": 0, "with_prologue": 0, "by_detection_method": {}, "by_section": {}}

    def count_by_type(self):
        return {}

    def count(self):
        return 0

    def get_functions_in_section(self, name):
        return []


class SummaryDigest(unittest.TestCase):
    def test_summary_names_the_binary_by_sha1(self):
        with tempfile.TemporaryDirectory() as d:
            xbe = os.path.join(d, "default.xbe")
            with open(xbe, "wb") as f:
                f.write(b"XBEH some bytes")
            image = SimpleNamespace(filepath=xbe, base_address=0x10000, entry_point=0x11000, kernel_imports=[],
                                    get_code_sections=lambda: [])
            engine = SimpleNamespace(instruction_count=lambda: 0)
            w = OutputWriter(d, engine, _Counts(), _Counts(), _Counts(), image, [])
            w._write_summary()
            with open(os.path.join(d, "summary.json")) as f:
                summary = json.load(f)
            self.assertEqual(summary["binary_sha1"], hashlib.sha1(b"XBEH some bytes").hexdigest())


if __name__ == "__main__":
    unittest.main()
