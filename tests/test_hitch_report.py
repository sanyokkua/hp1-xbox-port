# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Unit tests for tools/hitch_report.py's file parser on a synthetic file (no game data).
python3 -IB tests/test_hitch_report.py"""
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "tools"))
import hitch_report as R  # noqa: E402

FILE = """B 0x100000000
S orphan 1 2
H 120 66.7 3
S game 1007fc8a0 1007fc8d4
S com.apple.audio.IOThread.client 19a2c94fc0
S AudioSession - RootQueue 1a7863c2c 1a7863c30
H 300 150.1 1

S t4 abc
"""


class Parse(unittest.TestCase):
    def test_file(self):
        base, hs = R.parse(FILE.splitlines())
        self.assertEqual(base, "0x100000000")
        self.assertEqual([(h["flip"], h["ms"]) for h in hs], [(120, 66.7), (300, 150.1)])
        st = hs[0]["stacks"]
        self.assertEqual(st[0], ("game", [0x1007fc8a0, 0x1007fc8d4]))
        self.assertEqual(st[1][0], "com.apple.audio.IOThread.client")
        self.assertEqual(st[2], ("AudioSession_-_RootQueue", [0x1a7863c2c, 0x1a7863c30]))   # spaces in a name
        self.assertEqual(hs[1]["stacks"], [("t4", [0xabc])])

    def test_stack_before_any_hitch_is_dropped(self):
        _, hs = R.parse(["S game 10 20", "H 1 50 1", "S game 30"])
        self.assertEqual(hs, [{"flip": 1, "ms": 50.0, "stacks": [("game", [0x30])]}])


if __name__ == "__main__":
    unittest.main()
