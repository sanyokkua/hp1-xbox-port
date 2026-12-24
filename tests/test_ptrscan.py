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
# h = 0x10C0: a frameless function (push ebx; pop ebx; ret) after int3 padding, only in a handler table at 0x1050 (as
# HP1's ghost destroy handler 0x72340); 0x10F0 is padding itself, pointed to by the plain number at 0x1054.
TEXT[0x050:0x054] = struct.pack("<I", 0x10C0)
TEXT[0x054:0x058] = struct.pack("<I", 0x10F0)
TEXT[0x0C0:0x0C3] = b"\x53\x5b\xc3"
SECS = [(".text", 0x1000, len(TEXT), bytes(TEXT))]
RANGES = [(0x1000, 0x1004)]


@unittest.skipIf(ptrscan is None, "needs capstone")
class Scan(unittest.TestCase):
    def test_a_driver_table_entry_is_reported(self):
        self.assertIn(0x1080, ptrscan.scan(SECS, {0x1000}, RANGES))

    def test_a_frameless_start_after_int3_padding_is_reported(self):
        self.assertIn(0x10C0, ptrscan.scan(SECS, {0x1000}, RANGES))

    def test_a_pointer_into_padding_is_not(self):
        self.assertNotIn(0x10F0, ptrscan.scan(SECS, {0x1000}, RANGES))

    def test_an_int3_start_inside_a_lifted_function_is_not(self):
        # a float constant's 0xCC byte before code inside a function looks the same: the function's range rules it out
        self.assertNotIn(0x10C0, ptrscan.scan(SECS, {0x1000}, RANGES + [(0x10B0, 0x10D0)]))

    def test_a_case_table_after_its_function_is_not(self):
        self.assertNotIn(0x1004, ptrscan.scan(SECS, {0x1000}, RANGES))

    def test_a_known_function_is_not(self):
        self.assertNotIn(0x1080, ptrscan.scan(SECS, {0x1000, 0x1080}, RANGES))


@unittest.skipIf(ptrscan is None, "needs capstone")
class NewStarts(unittest.TestCase):
    """HP4 GoF 0x1717E0: a vtable entry that follows a `jmp rel32`; 0x102800, 0x1CBB0: after a switch's tables."""
    CODE = bytearray(b"\xcc" * 0x100)
    CODE[0x00:0x03] = b"\x31\xc0\xc3"                                      # 0x2000: a lifted function
    CODE[0x10:0x17] = b"\x31\xc0\xe9" + struct.pack("<i", 0x2000 - 0x2017)  # 0x2010: ... jmp 0x2000
    CODE[0x17:0x1A] = b"\x31\xc0\xc3"                                      # 0x2017: after the tail jmp
    CODE[0x20:0x28] = struct.pack("<2I", 0x2000, 0x2002)                   # a jump table
    CODE[0x28:0x2B] = b"\x31\xc0\xc3"                                      # 0x2028: after it
    DATA = struct.pack("<3I", 0x2017, 0x2028, 0x2024)
    SECS = [(".text", 0x2000, len(CODE), bytes(CODE)), (".data", 0x5000, len(DATA), DATA)]

    def test_reasons(self):
        hits = ptrscan.scan(self.SECS, {0x2000}, [(0x2000, 0x2003)])
        self.assertEqual(hits[0x2017], ("jmp", [".data:00005000"]))
        self.assertEqual(hits[0x2028], ("jump table", [".data:00005004"]))
        self.assertNotIn(0x2024, hits)                                     # an entry of the table itself


if __name__ == "__main__":
    unittest.main()
