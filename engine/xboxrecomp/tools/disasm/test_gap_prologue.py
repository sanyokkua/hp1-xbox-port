# SPDX-License-Identifier: MIT
"""A function that begins right after a ret, with no padding between.

_pass_cc_boundaries only sees a boundary when the compiler left int3 padding
to the next alignment. When the next function already starts on the boundary
there is no padding, and a clean prologue sits immediately after the previous
function's ret with nothing marking it. It is not a call target if it is only
reached through a vtable, and the prologue pass looks for "push ebp; mov ebp,
esp", which an FPO function like "sub esp, 0x18" does not have.

MSVC parks out-of-line tails after a ret too, and from here they look
identical. The difference is that a tail belongs to the function above it, so
_find_function_end has already covered it -- it is not in a gap. Restricting
to gaps separates the two by construction. Half-Life 2 has 20 of these: 12 in
gaps, 8 tails.
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.disasm.functions import FunctionDetector  # noqa: E402


class _Insn:
    def __init__(self, addr, size, is_ret=False):
        self.address = addr
        self.size = size
        self.end_address = addr + size
        self.is_ret = is_ret


class _CondJump(_Insn):
    """A conditional jump: the detector reads is_cond_jump and jump_target."""

    def __init__(self, addr, size, destination):
        super().__init__(addr, size)
        self.is_cond_jump = True
        self.jump_target = destination


class _Section:
    executable = True


class _Func:
    def __init__(self, start, end):
        self.start = start
        self.end = end


class _Image:
    def get_section_at_va(self, addr):
        return _Section()


class _Engine:
    def __init__(self, insns, prologues):
        self.instructions = {i.address: i for i in insns}
        self.jump_tables = {}
        self._prologues = set(prologues)
        self._stub = False

    def probes_as_prologue(self, addr):
        return addr in self._prologues

    def probes_as_constant_stub(self, addr):
        return self._stub


def _detector(insns, functions, prologues):
    det = FunctionDetector.__new__(FunctionDetector)
    det.engine = _Engine(insns, prologues)
    det.image = _Image()
    det.functions = {f.start: f for f in functions}
    det._candidates = {}
    det.added = []
    det._add_candidate = lambda addr, conf, why: det.added.append((addr, why))
    return det


class GapPrologueTest(unittest.TestCase):
    def test_prologue_in_a_gap_after_a_ret_is_a_function(self):
        # sub_00476EA0 ends with a ret at 0x00476EAF; 0x00476EB0 is unclaimed.
        insns = [_Insn(0x00476EAF, 1, is_ret=True)]
        funcs = [_Func(0x00476EA0, 0x00476EB0), _Func(0x004771C0, 0x004771D0)]
        det = _detector(insns, funcs, prologues={0x00476EB0})
        self.assertTrue(det._pass_gap_prologues([]))
        self.assertIn((0x00476EB0, "gap_prologue"), det.added)

    def test_an_out_of_line_tail_is_not_split(self):
        # Same shape, but the enclosing function's body already covers it.
        insns = [_Insn(0x00476EAF, 1, is_ret=True)]
        funcs = [_Func(0x00476EA0, 0x00476F00)]
        det = _detector(insns, funcs, prologues={0x00476EB0})
        self.assertFalse(det._pass_gap_prologues([]))
        self.assertEqual(det.added, [])

    def test_bytes_that_are_neither_a_prologue_nor_a_stub_are_ignored(self):
        insns = [_Insn(0x00476EAF, 1, is_ret=True)]
        funcs = [_Func(0x00476EA0, 0x00476EB0), _Func(0x004771C0, 0x004771D0)]
        det = _detector(insns, funcs, prologues=set())
        det.engine._stub = False
        self.assertFalse(det._pass_gap_prologues([]))

    def test_a_constant_stub_counts_even_without_a_prologue(self):
        """"mov eax, <imm32>; ret" has no frame to recognise."""
        insns = [_Insn(0x00476EAF, 1, is_ret=True)]
        funcs = [_Func(0x00476EA0, 0x00476EB0), _Func(0x004771C0, 0x004771D0)]
        det = _detector(insns, funcs, prologues=set())
        det.engine._stub = True
        self.assertTrue(det._pass_gap_prologues([]))
        self.assertIn((0x00476EB0, "gap_prologue"), det.added)

    def test_a_constant_stub_inside_a_function_is_still_not_split(self):
        # The same two instructions occur as a return path in larger
        # functions; the gap test is what keeps them intact.
        insns = [_Insn(0x00476EAF, 1, is_ret=True)]
        funcs = [_Func(0x00476EA0, 0x00476F00)]
        det = _detector(insns, funcs, prologues=set())
        det.engine._stub = True
        self.assertFalse(det._pass_gap_prologues([]))

    def test_a_non_ret_instruction_starts_nothing(self):
        insns = [_Insn(0x00476EAF, 1, is_ret=False)]
        funcs = [_Func(0x00476EA0, 0x00476EB0), _Func(0x004771C0, 0x004771D0)]
        det = _detector(insns, funcs, prologues={0x00476EB0})
        self.assertFalse(det._pass_gap_prologues([]))

    def test_an_incoming_conditional_edge_keeps_the_address_a_label(self):
        # Invariant: an address after a ret that a conditional jump enters is
        # still reached from the code before the ret, so it never becomes an
        # entry, even in a gap and even when its bytes probe as a prologue.
        # The same layout without that edge must yield exactly that entry.
        ret, after_ret = 0x00210340, 0x00210341
        funcs = [_Func(0x00210200, 0x00210300), _Func(0x00210400, 0x00210480)]
        layouts = {
            "with the edge": ([_CondJump(0x00210330, 2, after_ret),
                               _Insn(ret, 1, is_ret=True)], set()),
            "without it": ([_Insn(ret, 1, is_ret=True)],
                           {(after_ret, "gap_prologue")}),
        }
        for name, (insns, entries) in layouts.items():
            with self.subTest(name):
                det = _detector(insns, funcs, prologues={after_ret})
                self.assertEqual(det._pass_gap_prologues([]), bool(entries))
                self.assertEqual(set(det.added), entries)


class SehPrologueShapeTest(unittest.TestCase):
    """A function whose frame __SEH_prolog builds has no prologue to find.

        push <frame size>
        push <scope table>
        call __SEH_prolog

    None of the usual shapes match, because the helper does "push ebp; mov
    ebp, esp" on the caller's behalf. Half-Life 2 has one at 0x001F572B
    reached only through a vtable: unresolved, the call was skipped rather
    than made, and the arguments already pushed for it stayed on the stack --
    which shifted the caller's frame so its "pop ebx" restored the wrong slot.
    """
    import os as _os
    import sys as _sys

    def _probe(self, code):
        from capstone import Cs, CS_ARCH_X86, CS_MODE_32
        from tools.disasm.engine import DisasmEngine

        class _Sec:
            virtual_addr = 0x001F5000
            virtual_size = 0x1000
            executable = True

        class _Img:
            def get_section_at_va(self, addr):
                return _Sec()

            def get_section_data(self, sec):
                return bytes([0x90]) * 0x72B + code

        eng = DisasmEngine.__new__(DisasmEngine)
        eng.image = _Img()
        eng._cs = Cs(CS_ARCH_X86, CS_MODE_32)
        eng._cs.detail = True
        return eng.probes_as_prologue(0x001F572B)

    def test_seh_prologue_is_a_prologue(self):
        # push 0x18 ; push 0x00772760 ; call rel32
        code = bytes.fromhex("6a18") + bytes.fromhex("6860277700")              + bytes.fromhex("e800000000")
        self.assertTrue(self._probe(code))

    def test_two_pushes_without_a_call_are_not(self):
        code = bytes.fromhex("6a18") + bytes.fromhex("6860277700")              + bytes.fromhex("90909090")
        self.assertFalse(self._probe(code))

    def test_a_single_immediate_push_is_not(self):
        code = bytes.fromhex("6a18") + bytes.fromhex("c3") + bytes([0x90]) * 8
        self.assertFalse(self._probe(code))



class PushEcxPrologueTest(unittest.TestCase):
    """push ecx (MSVC reserves one local with it) followed by a register save is a prologue.

    FlatOut 2 (Xbox) 0x0008FA40: push ecx; push edi; mov edi, ecx, after switch tables and int3 padding, called at
    0x91110. The sweep decoded the table bytes into it, so the seed landed inside an instruction and was rejected:
    the call stayed a stub.
    """
    _probe = SehPrologueShapeTest._probe

    def test_push_ecx_then_a_register_save_is_a_prologue(self):
        code = bytes.fromhex("51") + bytes.fromhex("57") + bytes.fromhex("8bf9")      # push ecx; push edi; mov edi, ecx
        self.assertTrue(self._probe(code))

    def test_push_ecx_alone_is_not(self):
        code = bytes.fromhex("51") + bytes.fromhex("8b4104") + bytes.fromhex("c3")    # push ecx; mov eax,[ecx+4]; ret
        self.assertFalse(self._probe(code))


class JumpTableAfterRetTest(unittest.TestCase):
    def test_mov_edi_edi_padding_before_a_switch_table_is_not_a_start(self):
        # FlatOut (Xbox) sub_00049B..: "ret" at 0x49CF9, then "mov edi, edi" (8B FF, two bytes of padding) and the
        # function's switch table at 0x49CFC. "mov edi, edi" probes as a hot-patch prologue; taken for a start, the
        # table decoded as code and its pointer bytes read as jumps into the function above (stubs on real code).
        insns = [_Insn(0x00049CF9, 1, is_ret=True)]
        funcs = [_Func(0x00049B00, 0x00049CFA), _Func(0x00049D50, 0x00049E00)]
        det = _detector(insns, funcs, prologues={0x00049CFA})
        det.engine.jump_tables = {0x00049CFC: 0x00049D4C}
        self.assertFalse(det._pass_gap_prologues([]))
        self.assertEqual(det.added, [])

    def test_a_table_further_away_does_not_hide_a_real_start(self):
        insns = [_Insn(0x00049CF9, 1, is_ret=True)]
        funcs = [_Func(0x00049B00, 0x00049CFA), _Func(0x00049D50, 0x00049E00)]
        det = _detector(insns, funcs, prologues={0x00049CFA})
        det.engine.jump_tables = {0x00049D10: 0x00049D20}
        self.assertTrue(det._pass_gap_prologues([]))
