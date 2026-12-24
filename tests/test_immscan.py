# SPDX-License-Identifier: MIT
"""Tests of tools/immscan.py's start rule: an immediate's target counts as a missed function start after int3
padding, a `ret`, or a `ret N` (C2 xx xx, a thiscall/stdcall body's end; HP4 GoF's timer callback 0x1EE939 sits right
after a `ret 4` and was missed). Needs capstone (immscan imports sigmatch); skipped without it.
Run: .venv/bin/python3 -IB -m unittest discover -s tests -p 'test_immscan.py'
"""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
try:
    import immscan
except ImportError:          # no capstone
    immscan = None


@unittest.skipIf(immscan is None, "needs capstone")
class StartRule(unittest.TestCase):
    def test_after_int3_or_ret(self):
        self.assertTrue(immscan.follows_end(b"\x90\x90\xcc"))
        self.assertTrue(immscan.follows_end(b"\x8b\xc1\xc3"))
        self.assertTrue(immscan.follows_end(b"\x8b\xc1\x90"))

    def test_after_ret_n(self):
        self.assertTrue(immscan.follows_end(b"\xc2\x04\x00"))
        self.assertTrue(immscan.follows_end(b"\xc2\x08\x00"))

    def test_inside_code_is_not_a_start(self):
        self.assertFalse(immscan.follows_end(b"\x8b\x45\x08"))
        self.assertFalse(immscan.follows_end(b""))
        self.assertFalse(immscan.follows_end(None))

    def test_short_prefix_at_a_section_start(self):
        secs = [("TEXT", 0x1000, 8, b"\xc3\x55\x8b\xec\x5d\xc3\xcc\x55")]
        self.assertEqual(immscan.before(secs, 0x1001), b"\xc3")      # only one byte of the section precedes it
        self.assertEqual(immscan.before(secs, 0x1000), b"")
        self.assertEqual(immscan.before(secs, 0x1007), b"\x5d\xc3\xcc")
        self.assertTrue(immscan.follows_end(immscan.before(secs, 0x1001)))
        self.assertTrue(immscan.follows_end(b"\x90\xcc"))
        self.assertFalse(immscan.follows_end(b"\x04\x00"))         # a cut-off ret N cannot be told


@unittest.skipIf(immscan is None, "needs capstone")
class RetNDecode(unittest.TestCase):
    # 0x1000 f: push ebp; mov eax, 0x0004C200 (b8 00 c2 04 00: c2 04 00 is its tail); ret 4 at 0x1006; then 0x1009
    CODE = bytes.fromhex("55" "b800c20400" "c20400" "55" "c3")
    SECS = [("TEXT", 0x1000, len(CODE), CODE)]
    FUNCS = [(0x1000, 0x100B)]

    def test_ret_n_tail_of_a_longer_instruction_is_skipped(self):
        self.assertFalse(immscan.ret_n_ends_at(self.SECS, self.FUNCS, 0x1006))

    def test_decoded_ret_n_counts(self):
        self.assertTrue(immscan.ret_n_ends_at(self.SECS, self.FUNCS, 0x1009))

    def test_outside_lifted_functions_it_is_a_byte_heuristic(self):
        self.assertTrue(immscan.ret_n_ends_at(self.SECS, [], 0x1006))


def build(parts, size=0x400):
    """One .text section at 0x1000, int3 everywhere else; parts: {offset: bytes}."""
    b = bytearray(b"\xcc" * size)
    for off, data in parts.items():
        b[off:off + len(data)] = data
    return bytes(b)


def le(*values):
    return struct.pack("<%dI" % len(values), *values)


@unittest.skipIf(immscan is None, "needs capstone")
class NewStarts(unittest.TestCase):
    """HP4 GoF: 0x1CBB0 follows a jump table, 0x102800 a switch's byte table, 0x117DB0 a `jmp rel32`."""
    TEXT = build({
        0x000: b"\x31\xc0\xc3",                                   # 0x1000: a lifted function
        0x004: le(0x1000, 0x1002),                                # its jump table
        0x00C: b"\x31\xc0\xc3",                                   # 0x100C: after the jump table
        0x020: le(0x1000, 0x1002, 0x1000) + b"\x02\x00\x01\x02",  # jump table, then its byte table
        0x030: b"\x31\xc0\xc3",                                   # 0x1030: after the byte table
        0x040: b"\x31\xc0\xe9" + struct.pack("<i", 0x1000 - 0x1047),   # 0x1040: ... jmp 0x1000
        0x047: b"\x31\xc0\xc3",                                   # 0x1047: after the tail jmp
        0x050: b"\x31\xc0\xeb\x02\x31\xc0\x31\xc0\xc3",           # 0x1050: lifted, `jmp short` inside
        0x060: b"\x31\xc0\xeb\xfc",                               # 0x1060: lifted, ends in `jmp short`
        0x064: b"\x31\xc0\xc3",                                   # 0x1064: right after it
    })
    SECS = [(".text", 0x1000, len(TEXT), TEXT)]
    RANGES = [(0x1000, 0x1003), (0x1050, 0x1059), (0x1060, 0x1064)]

    def reason(self, target):
        code = build({0x000: b"\x68" + le(target) + b"\xc3"})
        secs = self.SECS + [("D3D", 0x8000, len(code), code)]
        hit = immscan.scan(secs, self.RANGES).get(target)
        return hit and hit[0]

    def test_after_a_jump_table(self):
        self.assertEqual(self.reason(0x100C), "jump table")

    def test_after_a_byte_table_behind_a_jump_table(self):
        self.assertEqual(self.reason(0x1030), "jump table")

    def test_a_pointer_into_a_table_is_not_a_start(self):
        for at in (0x1008, 0x1028, 0x102C):
            self.assertIsNone(self.reason(at), hex(at))

    def test_the_end_of_a_byte_table_is_not_a_start(self):
        # its last bytes run into the code after it (HP1 0x50C5D, 0x50C5F before the function at 0x50C60)
        for at in (0x102E, 0x102F):
            self.assertIsNone(self.reason(at), hex(at))

    def test_after_a_tail_jmp_to_a_known_function(self):
        self.assertEqual(self.reason(0x1047), "jmp")

    def test_after_a_lifted_function_that_ends_in_jmp(self):
        self.assertEqual(self.reason(0x1064), "jmp")

    def test_a_branch_block_inside_a_function_is_not_a_start(self):
        self.assertIsNone(self.reason(0x1054))

    def test_padding_reasons(self):
        self.assertEqual(self.reason(0x1040), "int3 padding")

    def test_padding_as_a_target_is_not_listed(self):
        self.assertIsNone(self.reason(0x1070))


@unittest.skipIf(immscan is None, "needs capstone")
class Forms(unittest.TestCase):
    TARGET = build({0x000: b"\xc3", 0x001: b"\x31\xc0\xc3"})      # 0x1001 follows a ret
    FORMS = {"push": b"\x68" + le(0x1001),
             "mov reg": b"\xba" + le(0x1001),                                   # mov edx
             "mov [mem]": b"\xc7\x44\x24\x6c" + le(0x1001),                     # mov [esp+0x6c]
             "mov [mem] abs": b"\xc7\x05" + le(0x43A4BC, 0x1001),
             "mov [mem] disp32": b"\xc7\x80" + le(0x4426C0, 0x1001)}

    def hits(self, code, ranges=()):
        code = build({0x000: code})
        secs = [(".text", 0x1000, len(self.TARGET), self.TARGET), ("D3D", 0x8000, len(code), code)]
        return immscan.scan(secs, list(ranges))

    def test_each_form_is_named_with_its_instruction(self):
        for name, ins in self.FORMS.items():
            self.assertEqual(self.hits(ins + b"\xc3")[0x1001][1], [(0x8000, name.split(" abs")[0].split(" disp")[0])], name)

    def test_every_encoding_is_read(self):
        for code in ("68", "b8", "bf", "c70500010000", "c74010", "c7442404", "c78300010000", "c7842400010000"):
            got = self.hits(bytes.fromhex(code) + le(0x1001) + b"\xc3").get(0x1001)
            self.assertEqual(got and got[1][0][0], 0x8000, code)

    def test_a_start_after_nop_padding_is_listed(self):
        self.TARGET = build({0x000: b"\x90", 0x001: b"\x31\xc0\xc3"})
        self.assertEqual(self.hits(b"\x68" + le(0x1001) + b"\xc3")[0x1001][0], "nop padding")

    def test_a_start_that_begins_with_a_nop_after_a_ret_is_listed(self):
        self.TARGET = build({0x000: b"\xc3\x90\x31\xc0\xc3"})
        self.assertEqual(self.hits(b"\x68" + le(0x1001) + b"\xc3")[0x1001][0], "ret")

    def test_a_target_inside_nop_padding_is_not_listed(self):
        self.TARGET = build({0x000: b"\x90\x90\x90\x31\xc0\xc3"})
        self.assertNotIn(0x1001, self.hits(b"\x68" + le(0x1001) + b"\xc3"))

    def test_a_jump_table_read_as_a_mov_is_no_reference(self):
        # two table words whose bytes read as `mov [eax+eax], 0x1001` from the first one's second byte (HP1 0x4C82D)
        code = build({0x100: le(0x0004C7FF, 0x1001)})
        secs = [(".text", 0x1000, len(self.TARGET), self.TARGET), ("D3D", 0x4C700, len(code), code)]
        self.assertNotIn(0x1001, immscan.scan(secs, []))

    def test_a_new_form_inside_another_instruction_of_a_function_is_skipped(self):
        # mov eax, 0x0010_01BA: its tail bytes BA 01 10 00 00 read as `mov edx, 0x1001`
        code = b"\xb8\xba\x01\x10\x00\x00\xc3"
        self.assertNotIn(0x1001, self.hits(code, [(0x8000, 0x8007)]))
        self.assertIn(0x1001, self.hits(code))                    # no lifted function: a byte heuristic


@unittest.skipIf(immscan is None, "needs capstone")
class InstructionStart(unittest.TestCase):
    """The dword's instruction is the real one, not a displacement byte taken for an opcode."""
    TARGET = Forms.TARGET

    def refs(self, code, ranges=(), base=0x8000, target=0x1001, secs=None):
        code = build({0x000: code})
        secs = secs or [(".text", 0x1000, len(self.TARGET), self.TARGET)]
        hit = immscan.scan(secs + [("D3D", base, len(code), code)], list(ranges)).get(target)
        return hit and hit[1]

    def test_a_displacement_byte_is_not_an_opcode(self):
        for disp in (b"\xba", b"\x68", b"\xb8"):
            code = b"\xc7\x44\x24" + disp + le(0x1001) + b"\xc3"
            self.assertEqual(self.refs(code), [(0x8000, "mov [mem]")], disp)
            self.assertEqual(self.refs(code, [(0x8000, 0x8009)]), [(0x8000, "mov [mem]")], disp)

    def test_the_functions_decode_wins_over_a_longer_byte_form(self):
        # mov eax, 0x0040C700 ends in c7 40 00: with the push after it those bytes read as `mov [eax], imm32`
        code = b"\xb8\x00\x00\xc7\x40" + b"\x68" + le(0x1001) + b"\xc3"
        self.assertEqual(self.refs(code, [(0x8000, 0x800B)]), [(0x8005, "push")])

    def test_mov_to_a_register_by_c7(self):
        for modrm in (b"\xc1", b"\xc7"):
            code = b"\xc7" + modrm + le(0x1001) + b"\xc3"
            self.assertEqual(self.refs(code), [(0x8000, "mov reg")], modrm)
            self.assertEqual(self.refs(code, [(0x8000, 0x8007)]), [(0x8000, "mov reg")], modrm)

    def test_targets_from_16_mib_up(self):
        secs = [(".text", 0x01000000, len(self.TARGET), self.TARGET)]
        code = b"\x68" + le(0x01000001) + b"\xc3"
        self.assertEqual(self.refs(code, base=0x02000000, target=0x01000001, secs=secs), [(0x02000000, "push")])


@unittest.skipIf(immscan is None, "needs capstone")
class ExceptionHandlers(unittest.TestCase):
    """An __ehhandler$ stub is `mov eax, FuncInfo; jmp handler`, FuncInfo starts with the 0x1993052x magic and
    names the unwind funclets and catch blocks."""
    TEXT = build({
        0x000: b"\xc3",
        0x001: b"\xb8" + le(0x3000) + b"\xe9" + struct.pack("<i", 0x1100 - 0x100B),   # 0x1001 stub
        0x00B: b"\x31\xc0\xc3",                                           # 0x100B unwind funclet
        0x00E: b"\x31\xc0\xc3",                                           # 0x100E catch block
        0x011: b"\xb8" + le(0x3100) + b"\xe9" + struct.pack("<i", 0x1100 - 0x101B),   # 0x1011: the same shape, no magic
        0x100: b"\xc3",
    })
    RDATA = bytearray(0x200)
    RDATA[0x00:0x1C] = le(0x19930520, 1, 0x3020, 1, 0x3030, 0, 0)
    RDATA[0x20:0x28] = le(0xFFFFFFFF, 0x100B)                     # unwind map: toState, action
    RDATA[0x30:0x44] = le(0, 0, 0, 1, 0x3050)                     # try block: low, high, catchHigh, n, handlers
    RDATA[0x50:0x60] = le(0, 0, 0, 0x100E)                        # handler: adjectives, type, object, address
    SECS = [(".text", 0x1000, len(TEXT), TEXT), (".rdata", 0x3000, len(RDATA), bytes(RDATA))]

    def test_recognised_by_structure(self):
        import startrule
        self.assertEqual(startrule.eh_entries(self.SECS),
                         {0x1001: "ehhandler stub", 0x100B: "unwind funclet", 0x100E: "catch block"})

    def test_a_mov_eax_without_the_jmp_is_no_stub(self):
        import startrule
        text = bytearray(self.TEXT)
        text[0x006] = 0xC3                                        # mov eax, FuncInfo; ret
        self.assertEqual(startrule.eh_entries([(".text", 0x1000, len(text), bytes(text))] + self.SECS[1:]), {})


if __name__ == "__main__":
    unittest.main()
