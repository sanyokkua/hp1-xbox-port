# SPDX-License-Identifier: MIT
"""Tests of tools/ptrscan.py: a driver table before its target is reported, a switch's case table after its function
is not. Needs capstone (run with .venv/bin/python3); skipped without it.
Run: .venv/bin/python3 -IB -m unittest discover -s tests -p 'test_ptrscan.py'
"""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
try:
    import ptrscan
except ImportError:          # no capstone
    ptrscan = None

# .text at 0x1000: f1 = 0x1000 (push ebp; mov ebp,esp; ret), its case code at 0x1004 (xor eax,eax; ret) after the
# ret, then a 4-byte case table at 0x1008 pointing back to 0x1004. g = 0x1080 starts after a ret and is only in a
# driver table at 0x1040, outside every function and ahead of its target (as XPP's USB driver table).
TEXT = bytearray(b"\xcc" * 0x200)
TEXT[0x000:0x004] = b"\x55\x8b\xec\xc3"
TEXT[0x004:0x007] = b"\x31\xc0\xc3"
TEXT[0x008:0x00C] = struct.pack("<I", 0x1004)
TEXT[0x040:0x044] = struct.pack("<I", 0x1080)
TEXT[0x07F:0x080] = b"\xc3"
TEXT[0x080:0x083] = b"\x31\xc0\xc3"
SECS = [(".text", 0x1000, len(TEXT), bytes(TEXT))]
RANGES = [(0x1000, 0x1004)]


@unittest.skipIf(ptrscan is None, "needs capstone")
class Scan(unittest.TestCase):
    def test_a_driver_table_entry_is_reported(self):
        self.assertIn(0x1080, ptrscan.scan(SECS, {0x1000}, RANGES))

    def test_a_case_table_after_its_function_is_not(self):
        self.assertNotIn(0x1004, ptrscan.scan(SECS, {0x1000}, RANGES))

    def test_a_known_function_is_not(self):
        self.assertNotIn(0x1080, ptrscan.scan(SECS, {0x1000, 0x1080}, RANGES))


if __name__ == "__main__":
    unittest.main()
