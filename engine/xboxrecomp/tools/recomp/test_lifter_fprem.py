# SPDX-License-Identifier: MIT
"""fprem / fprem1 must clear C2 ("reduction complete") and set C0/C3/C1 from the quotient.

The C library's fmod loops `fprem; fnstsw ax; sahf; jp again` until C2 is clear. The lift did the
remainder but left the status from the last compare, so after a compare with a NaN (unordered: C2 and
PF set) the loop never ended. Found in FlatOut 2 (Xbox) while chasing its stunt hang (a NaN input).
"""
import os
import shutil
import subprocess
import tempfile
import unittest

from .disasm import BasicBlock, Instruction, Operand
from .lifter import Lifter, lift_basic_block


def _insn(addr, mnemonic, ops=(), op_str=""):
    insn = Instruction(addr, 2, mnemonic, op_str, "d9f8")
    insn.operands = list(ops)
    return insn


def _lift(*insns):
    lifted, _ = lift_basic_block(Lifter(), BasicBlock(start=0, instructions=list(insns)))
    return "\n".join(lifted)


class FpremTest(unittest.TestCase):
    def test_fprem_sets_status_complete(self):
        out = _lift(_insn(0, "fprem"))
        self.assertIn("recomp_fprem(", out)
        self.assertIn("g_fp_cmp = 1;", out)   # sahf after it: PF (C2) clear, so `jp` falls through

    def test_fprem1_rounds_to_nearest(self):
        out = _lift(_insn(0, "fprem1"))
        self.assertIn("recomp_fprem(", out)
        self.assertIn(", 1)", out)

    def test_loop_after_unordered_compare_ends(self):
        # fucompp (NaN -> g_fp_cmp = 2), then fmod's fprem loop: jp must test the fprem's status.
        out = _lift(_insn(0, "fucompp"), _insn(2, "fprem"), _insn(4, "fnstsw", [Operand(type="reg", reg="ax")], "ax"),
                    _insn(6, "sahf"))
        self.assertLess(out.index("g_fp_cmp = 2") if "g_fp_cmp = 2" in out else -1, out.index("g_fp_cmp = 1;"))


HEADER_DIR = os.path.join(os.path.dirname(__file__), "..", "..", "templates", "runtime")

# (dividend, divisor, nearest) -> quotient's low three bits as the x87 reports them (C0 = Q2, C3 = Q1, C1 = Q0).
# The quotient is taken exactly from the operands, so a huge quotient keeps its low bits and never overflows.
QUOTIENT_CASES = [
    (7.0, 2.0, 0, 3), (7.0, 2.0, 1, 4), (-7.0, 2.0, 0, 3), (4.0, 1.0, 0, 4), (5.5, 1.0, 1, 6),
    (2.0 ** 54, 0.75, 0, 5), (2.0 ** 54, 0.75, 1, 5), (2.0 ** 1023, 0.25, 0, 0), (1.0, 3.0, 0, 0),
]


class FpremRuntimeTest(unittest.TestCase):
    def test_quotient_bits_match_the_exact_quotient(self):
        cc = shutil.which("clang") or shutil.which("cc")
        if not cc:
            self.skipTest("no C compiler")
        rows = ",".join("{%r, %r, %d}" % (a, b, n) for a, b, n, _ in QUOTIENT_CASES)
        src = ('#include "recomp_types.h"\n#include <stdio.h>\n'
               "static const struct { double a, b; int n; } t[] = {" + rows + "};\n"
               "int main(void) { for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {"
               " double x = t[i].a; uint16_t c = recomp_fprem(&x, t[i].b, t[i].n);"
               " printf(\"%d\\n\", ((c & 0x100) ? 4 : 0) | ((c & 0x4000) ? 2 : 0) | ((c & 0x200) ? 1 : 0)); }"
               " return 0; }\n")
        with tempfile.TemporaryDirectory() as tmp:
            c_path, exe = os.path.join(tmp, "t.c"), os.path.join(tmp, "t")
            with open(c_path, "w") as fh:
                fh.write(src)
            subprocess.run([cc, "-O2", "-w", "-fsanitize=undefined", "-fno-sanitize-recover=all",
                            "-DRECOMP_GENERATED_CODE", "-I", HEADER_DIR, c_path, "-o", exe], check=True)
            got = subprocess.run([exe], check=True, capture_output=True, text=True).stdout.split()
        self.assertEqual([int(g) for g in got], [q for *_, q in QUOTIENT_CASES])


if __name__ == "__main__":
    unittest.main()
