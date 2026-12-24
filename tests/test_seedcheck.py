# SPDX-License-Identifier: MIT
"""Tests of tools/seedcheck.py: a candidate seed is a problem when it is outside executable code, has no decode,
starts with padding or zero fill, sits inside an instruction of the lifted function it falls in (decoded from that
function's start, as the lifter does), splits that function in mid-flow (not after a ret, jmp or padding), is an alias
entry into another body's shared tail, lies in a known string run (strings.json: XBE sections flagged executable can
hold data), or is a free address with no plausible prologue that no run observed. The disasm output must belong to
the XBE (summary.json binary_sha1).
Run: python3 -IB -m unittest discover -s tests -p 'test_seedcheck.py'   (needs capstone)
"""
import contextlib
import hashlib
import io
import json
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import seedcheck  # noqa: E402

CODE = bytes.fromhex(
    "55" "8bec" "5d" "c3" "cccccc"            # 0x1000 f1: push ebp; mov ebp, esp; pop ebp; ret; padding
    "55" "8bec" "b878563412" "5d" "c3"        # 0x1008 f2: push ebp; mov ebp, esp; mov eax, imm; pop ebp; ret
    "cccc"                                     # 0x1012
    "8bc1" "c3"                                # 0x1014 free code: mov eax, ecx; ret (no prologue)
    "0000" "ffffffff"                          # 0x1017 zero fill, 0x1019 no decode
    "56" "8bf1" "5e" "c3")                     # 0x101D free code: push esi; mov esi, ecx; pop esi; ret
TEXT = b"Hello, world\0"
SECS = [("TEXT", 0x1000, len(CODE), CODE, True), ("DATA", 0x2000, 16, bytes(16), False),
        ("RDATA", 0x3000, len(TEXT), TEXT, True)]          # an XBE data section flagged executable
FUNCS = [(0x1000, 0x1008), (0x1008, 0x1012), (0x1010, 0x1012, "tail_jump_alias")]
STRINGS = [(0x3000, len(TEXT))]


def problems(va, observed=False, data_runs=STRINGS):
    return seedcheck.check(SECS, FUNCS, va, data_runs=data_runs, observed=observed)[1]


class SeedCheck(unittest.TestCase):
    def test_function_start_and_free_code_with_a_prologue_are_fine(self):
        self.assertEqual(problems(0x1000), [])
        self.assertEqual(problems(0x1008), [])
        self.assertEqual(problems(0x101D), [])

    def test_free_code_without_a_prologue_needs_a_runtime_observation(self):
        self.assertEqual(problems(0x1014), ["free code with no plausible prologue (mov eax, ecx), not observed"])
        self.assertEqual(problems(0x1014, observed=True), [])

    def test_inside_an_instruction(self):
        self.assertEqual(problems(0x100C), ["inside the instruction at 0x0000100B (mov eax, 0x12345678)"])

    def test_splitting_a_function_in_mid_flow(self):
        self.assertEqual(problems(0x1009), ["splits 0x00001008-0x00001012 after push ebp (not after ret/jmp/padding)"])

    def test_an_existing_tail_alias_is_a_shared_epilogue_not_a_start(self):
        self.assertEqual(problems(0x1010, observed=True),
                         ["an alias entry into the shared tail of 0x00001008-0x00001012"])

    def test_padding_zero_fill_and_no_decode(self):
        self.assertEqual(problems(0x1005), ["starts with padding or zero fill"])
        self.assertEqual(problems(0x1017), ["starts with padding or zero fill"])
        self.assertEqual(problems(0x1019), ["no instruction decodes here"])

    def test_outside_code(self):
        self.assertEqual(problems(0x2004), ["outside executable code (DATA)"])
        self.assertEqual(problems(0x5000), ["outside executable code"])

    def test_string_run_in_an_executable_section(self):
        self.assertEqual(problems(0x3002, observed=True), ["inside the string at 0x00003000 (13 bytes)"])
        # Without a data map an observed target is kept; an unobserved one still needs a prologue.
        self.assertEqual(problems(0x3002, observed=True, data_runs=()), [])
        self.assertEqual(len(problems(0x3002, data_runs=())), 1)

    def test_run_prints_problems_and_exits_1(self):
        out = []
        self.assertEqual(seedcheck.run(SECS, FUNCS, [0x1000, 0x100C], out.append, data_runs=STRINGS), 1)
        self.assertEqual(out[2], "PROBLEM 0x0000100C: inside the instruction at 0x0000100B (mov eax, 0x12345678)")
        out.clear()
        self.assertEqual(seedcheck.run(SECS, FUNCS, [0x1000], out.append), 0)
        self.assertEqual(len(out), 1)
        self.assertTrue(out[0].startswith("0x1000: prev="), out[0])


class Pairing(unittest.TestCase):
    def _files(self, d, xbe_bytes, summary):
        xbe = os.path.join(d, "default.xbe")
        with open(xbe, "wb") as f:
            f.write(xbe_bytes)
        fjson = os.path.join(d, "functions.json")
        with open(fjson, "w") as f:
            json.dump([], f)
        if summary is not None:
            with open(os.path.join(d, "summary.json"), "w") as f:
                json.dump(summary, f)
        return xbe, fjson

    def test_matching_digest(self):
        with tempfile.TemporaryDirectory() as d:
            xbe, fjson = self._files(d, b"XBEH a", {"binary_sha1": hashlib.sha1(b"XBEH a").hexdigest()})
            self.assertIsNone(seedcheck.pairing_problem(xbe, fjson))

    def test_other_xbe_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            xbe, fjson = self._files(d, b"XBEH a", {"binary_sha1": hashlib.sha1(b"XBEH b").hexdigest()})
            self.assertIn("another XBE", seedcheck.pairing_problem(xbe, fjson))

    def test_no_recorded_digest_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            xbe, fjson = self._files(d, b"XBEH a", {"binary": "default.xbe"})
            self.assertIn("re-run tools.disasm", seedcheck.pairing_problem(xbe, fjson))
            os.remove(os.path.join(d, "summary.json"))
            self.assertIn("re-run tools.disasm", seedcheck.pairing_problem(xbe, fjson))


class Reference(unittest.TestCase):
    """A free start with no plausible prologue that no run called, proven by the instruction or data word that holds
    its address (HP4 GoF 0x1CBB0, stored by a mov; 0x2B7385, in a driver table)."""
    CODE = bytes.fromhex(
        "c7442404" "20100000" "c3"               # 0x1000 f: mov dword [esp+4], 0x1020; ret
        "b8ba201000" "c3"                        # 0x1009 g: mov eax, 0x0010_20BA (BA 20 10 00 00 = mov edx, 0x1020)
        "cc" "68" "20100000" "c3"                # 0x100F free: padding, push 0x1020; ret
        "cccccccccccccccccccc"                   # 0x1016
        "8bc1" "c3")                             # 0x1020 free: mov eax, ecx; ret
    TABLE = struct.pack("<3I", 0x1020, 0x1234, 0x1020)
    SECS = [("TEXT", 0x1000, len(CODE), CODE, True), ("DATA", 0x2000, len(TABLE), TABLE, False)]
    FUNCS = [(0x1000, 0x1009), (0x1009, 0x100F)]

    def probs(self, ref, va=0x1020):
        return seedcheck.check(self.SECS, self.FUNCS, va, ref=ref)[1]

    def test_an_instruction_or_a_data_word_proves_it(self):
        for ref in (0x1000, 0x1010, 0x2000, 0x2008):
            self.assertEqual(self.probs(ref), [], hex(ref))
        self.assertIn("referenced by 0x00001000 (mov dword ptr [esp + 4], 0x1020)",
                      seedcheck.check(self.SECS, self.FUNCS, 0x1020, ref=0x1000)[0])

    def test_a_reference_that_does_not_hold_the_address_is_a_problem(self):
        for ref in (0x2004, 0x2002, 0x1008, 0x1004, 0x9000, 0x100A):
            self.assertEqual(self.probs(ref)[-1], "0x%08X does not reference 0x00001020" % ref, hex(ref))
        self.assertEqual(len(self.probs(0x2004)), 2)              # and the start stays unproven

    def test_a_false_mark_is_a_problem_even_on_a_good_start(self):
        self.assertEqual(self.probs(0x2004, va=0x1000), ["0x00002004 does not reference 0x00001000"])

    def test_the_other_checks_still_hold(self):
        self.assertEqual(self.probs(0x2000, va=0x1016), ["starts with padding or zero fill",
                                                        "0x00002000 does not reference 0x00001016"])

    def test_arguments_and_seed_entries(self):
        self.assertEqual(seedcheck.parse_target("0x1020@0x2000"), (0x1020, 0x2000))
        self.assertEqual(seedcheck.parse_target("1020"), (0x1020, None))
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "seed_functions.json")
            with open(path, "w") as f:
                json.dump([{"start": "0x00001020", "ref": "0x00002000"}, {"start": "0x00001000"}, 4096], f)
            self.assertEqual(seedcheck.seed_targets(path), [(0x1020, 0x2000)])

    def test_a_malformed_seeds_file_is_refused(self):
        for text in ('{"start": "0x1000"}', '"0x1000"', '["0x1000"]', '[true]', '[-1]', '[{"note": "no start"}]',
                     '[{"start": 4096}]', '[{"start": "zz"}]', '[{"start": "0x1000", "ref": 8192}]',
                     '[{"start": "0x1000", "ref": ""}]', '[{"start": "0x1000"},',
                     '[{"start": "0x1000@0x2000"}]', '[{"start": "0x1000", "ref": "0x2000@0x3000"}]'):
            with tempfile.TemporaryDirectory() as d, self.subTest(text=text):
                path = os.path.join(d, "seed_functions.json")
                with open(path, "w") as f:
                    f.write(text)
                with self.assertRaises(ValueError):
                    seedcheck.seed_targets(path)
                err = io.StringIO()
                with contextlib.redirect_stderr(err):
                    self.assertEqual(seedcheck.main(["--seeds", path]), 2)
                self.assertIn("seedcheck: ", err.getvalue())

    def test_a_reference_inside_a_string_is_refused(self):
        for runs in ([(0x2000, 12)], [(0x1FFE, 4)]):
            info, probs = seedcheck.check(self.SECS, self.FUNCS, 0x1020, ref=0x2000, data_runs=runs)
            self.assertNotIn("referenced by", info)
            self.assertIn("0x00002000 lies inside the string at 0x%08X" % runs[0][0], probs)
            self.assertEqual(len(probs), 2)                       # and the start stays unproven

    def test_a_malformed_argument_is_an_error(self):
        for text in ("10100@", "@10100", "100000000", "10100@100000000", "-1", "zz"):
            with self.assertRaises(ValueError, msg=text):
                seedcheck.parse_target(text)

    def test_bad_arguments_print_a_message_and_exit_2(self):
        for argv, word in ((["10100@"], "10100@"), (["100000000"], "32 bits"), (["--seeds"], "--seeds needs a file"),
                           (["--seeds", "/no/such/seeds.json"], "/no/such/seeds.json")):
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                self.assertEqual(seedcheck.main(argv), 2, argv)
            self.assertIn(word, err.getvalue())

    def test_run_takes_va_ref_pairs(self):
        out = []
        self.assertEqual(seedcheck.run(self.SECS, self.FUNCS, [(0x1020, 0x2000), 0x1000], out.append), 0)
        self.assertEqual(len(out), 2)


if __name__ == "__main__":
    unittest.main()
