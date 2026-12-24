# SPDX-License-Identifier: MIT
"""A jcc into the interior of another function becomes an alias entry; both ends must be on the final decode.

The tail-jump pass makes an alias for a jmp that lands inside another body; a jcc there was skipped as "handled
above", so the translator lifted it as a call to a stub that pops the stdcall bytes and returns without running the
shared tail. HP4 GoF (f2c756b): a seed on sub_0008FFD0's loop head split it at 0x8FFF0, and its `je 0x90013` skipped
the epilogue's four pops (esi came back as 1). The alias keeps the body's end (it cannot clamp a body). A jcc is a
branch, so _build_alias_entries keeps such an alias even where the target reads flags first.

engine.instructions also holds obsolete decodes (the sweep's stream where it was out of phase, left in place by
decode_at). The final decode of a body is the stream from its start, one instruction after another (as the translator
decodes it). The jcc must be on its body's final decode (HP1: `loop 0x2EC6E` at 0x2EC01, one byte into the real
`mov al, [0x356BE2]` at 0x2EC00, made a dead alias), on the gap path too, and the target must be an instruction start
of the other body's final decode, not an address inside one of its instructions.
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.disasm.functions import FunctionDetector  # noqa: E402

SEC_LO, SEC_HI = 0x1000, 0x1100


class _Insn:
    def __init__(self, addr, jcc=None, size=4):
        self.address = addr
        self.end_address = addr + size
        self.is_ret = False
        self.is_jump = False
        self.is_cond_jump = jcc is not None
        self.is_branch = jcc is not None
        self.jump_target = jcc


class _Section:
    name = "TEXT"
    virtual_addr = SEC_LO
    virtual_size = SEC_HI - SEC_LO
    executable = True


class _Image:
    def get_section_at_va(self, addr):
        return _Section() if SEC_LO <= addr < SEC_HI else None


class _Engine:
    def __init__(self, insns, returning=(), tails=None):
        self.instructions = {i.address: i for i in insns}
        self._returning = set(returning)
        self._tails = dict(tails or {})

    def probes_as_returning_body(self, addr, max_insns=256):
        return addr in self._returning

    def probes_as_vcall_thunk(self, addr):
        return False

    def block_tail_jump(self, addr):
        return self._tails.get(addr)


def _code(lo, hi, jccs, extra=()):
    return [_Insn(a, jcc=jccs.get(a)) for a in range(lo, hi, 4)] + list(extra)


def _aliases(insns, bodies, returning=(), tails=None):
    det = FunctionDetector.__new__(FunctionDetector)
    det.engine = _Engine(insns, returning, tails)
    det.image = _Image()
    bodies = sorted(bodies)
    det.functions = {b[0]: b for b in bodies}     # stands in for Function objects: only membership is read
    det._candidates = {}
    det._alias_entries = {}
    det._pass_cond_branch_orphans(bodies, [b[0] for b in bodies])
    return det._alias_entries


AB = [(0x1000, 0x1020), (0x1020, 0x1060)]


class CondBranchAliasTest(unittest.TestCase):
    def test_jcc_into_another_body_is_an_alias_to_its_end(self):
        # A = 0x1000..0x1020 branches into B = 0x1020..0x1060 past B's start.
        insns = _code(0x1000, 0x1060, jccs={0x1008: 0x1040})
        self.assertEqual(_aliases(insns, AB), {0x1040: 0x1060})

    def test_jcc_inside_its_own_body_is_not_an_alias(self):
        insns = _code(0x1000, 0x1060, jccs={0x1008: 0x1018})
        self.assertEqual(_aliases(insns, AB), {})

    def test_jcc_to_an_undecoded_address_is_not_an_alias(self):
        insns = _code(0x1000, 0x1060, jccs={0x1008: 0x1042})
        self.assertEqual(_aliases(insns, AB), {})

    def test_jcc_to_another_function_start_is_not_an_alias(self):
        insns = _code(0x1000, 0x1060, jccs={0x1008: 0x1020})
        self.assertEqual(_aliases(insns, AB), {})

    def test_jcc_on_an_obsolete_stream_is_not_an_alias(self):
        # The HP1 0x2EC01 shape: a jcc decoded one byte into A's real instruction at 0x1008.
        insns = _code(0x1000, 0x1060, jccs={}, extra=[_Insn(0x1009, jcc=0x1040, size=2)])
        self.assertEqual(_aliases(insns, AB), {})

    def test_jcc_on_the_final_decode_counts_even_where_an_obsolete_decode_covers_it(self):
        # An obsolete sweep instruction at 0x1006..0x100A overlaps the real jcc at 0x1008: the jcc still counts.
        insns = _code(0x1000, 0x1060, jccs={0x1008: 0x1040}, extra=[_Insn(0x1006, size=4)])
        self.assertEqual(_aliases(insns, AB), {0x1040: 0x1060})

    def test_target_inside_an_instruction_of_the_final_decode_is_not_an_alias(self):
        # 0x1042 was decoded too (an obsolete stream), but B's final decode has 0x1040..0x1044 there.
        insns = _code(0x1000, 0x1060, jccs={0x1008: 0x1042}, extra=[_Insn(0x1042, size=2)])
        self.assertEqual(_aliases(insns, AB), {})

    def test_gap_path_needs_the_jcc_on_the_final_decode(self):
        # A gap 0x1020..0x1040 before B = 0x1040..0x1060 with a returning block at 0x1020.
        bodies = [(0x1000, 0x1020), (0x1040, 0x1060)]
        real = _code(0x1000, 0x1060, jccs={0x1008: 0x1020})
        self.assertEqual(_aliases(real, bodies, returning={0x1020}), {0x1020: 0x1040})
        obsolete = _code(0x1000, 0x1060, jccs={}, extra=[_Insn(0x1009, jcc=0x1020, size=2)])
        self.assertEqual(_aliases(obsolete, bodies, returning={0x1020}), {})


    def test_gap_tail_jmp_target_must_be_on_the_final_decode(self):
        # A gap block at 0x1020 (reached by A's jcc) ends in a jmp into B = 0x1040..0x1060. The landing becomes an
        # alias too, but only where B's final decode has an instruction start.
        bodies = [(0x1000, 0x1020), (0x1040, 0x1060)]
        ok = _code(0x1000, 0x1060, jccs={0x1008: 0x1020})
        self.assertEqual(_aliases(ok, bodies, tails={0x1020: 0x1048}), {0x1020: 0x1040, 0x1048: 0x1060})
        bad = _code(0x1000, 0x1060, jccs={0x1008: 0x1020}, extra=[_Insn(0x104A, size=2)])
        self.assertEqual(_aliases(bad, bodies, tails={0x1020: 0x104A}), {0x1020: 0x1040})


if __name__ == "__main__":
    unittest.main()
