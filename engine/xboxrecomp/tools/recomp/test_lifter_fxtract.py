# SPDX-License-Identifier: MIT
"""fxtract splits st0 into exponent and significand and PUSHES: st1 = exponent, st0 = significand.

It fell through to the FPU fallback (a comment), so the stack was one short. FlatOut and FlatOut 2 (Xbox) use it in a
fast log2 (`fld x; fxtract; faddp; fld1; fsubp`): without it the result was x plus a stale stack slot, garbage or NaN
(found in FlatOut 2, Xbox, at 0x15AA70). fscale must not cast a NaN or huge exponent to int (undefined).
"""
import unittest

from .disasm import BasicBlock, Instruction
from .lifter import Lifter, lift_basic_block


def _insn(addr, mnemonic):
    insn = Instruction(addr, 2, mnemonic, "", "d9f4")
    insn.operands = []
    return insn


def _lift(*insns):
    lifted, _ = lift_basic_block(Lifter(), BasicBlock(start=0, instructions=list(insns)))
    return "\n".join(lifted)


class FxtractTest(unittest.TestCase):
    def test_fxtract_pushes_significand_over_exponent(self):
        out = _lift(_insn(0, "fxtract"))
        self.assertIn("recomp_fxtract(", out)
        self.assertIn("fp_push(", out)
        self.assertNotIn("FPU: fxtract", out)

    def test_fscale_has_no_bare_int_cast(self):
        out = _lift(_insn(0, "fscale"))
        self.assertIn("recomp_fscale(", out)
        self.assertNotIn("(int)fp_st1()", out)


if __name__ == "__main__":
    unittest.main()
