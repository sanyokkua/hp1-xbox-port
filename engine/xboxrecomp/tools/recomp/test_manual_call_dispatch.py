# SPDX-License-Identifier: MIT
"""Tests for calls to functions replaced through manual dispatch."""

import tempfile

import pytest

from tools.recomp.disasm import BasicBlock, Instruction, Operand
from tools.recomp.lifter import Lifter, lift_basic_block
from tools.recomp.translator import BatchTranslator, _fixup_icall_esp_save


TARGET = 0x001E9100


def _direct_call(target=TARGET):
    insn = Instruction(0x00120000, 5, "call", f"0x{target:x}", "e800000000")
    insn.call_target = target
    return insn


def _tail_jump(target=TARGET):
    insn = Instruction(0x00120000, 5, "jmp", f"0x{target:x}", "e900000000")
    insn.jump_target = target
    return insn


def test_selected_direct_call_uses_manual_lookup():
    lifted = Lifter(manual_functions={TARGET}).lift_instruction(_direct_call())
    generated = "\n".join(lifted)

    assert "PUSH32(esp, 0x00120005u);" in generated
    assert "RECOMP_ICALL_SAFE(0x001E9100u, _icall_esp)" in generated
    assert "sub_001E9100();" not in generated


def test_unselected_direct_call_remains_direct():
    lifted = Lifter().lift_instruction(_direct_call())
    generated = "\n".join(lifted)

    # A direct call goes through RECOMP_ABI_CALL, which expands to a plain
    # (fn)() unless -DRECOMP_ABI_CHECK is set. What matters here is that it
    # names the function rather than routing through the manual lookup.
    assert "sub_001E9100" in generated
    assert "RECOMP_ICALL_SAFE" not in generated
    assert "RECOMP_ICALL_SAFE" not in generated


def test_selected_tail_jump_uses_manual_lookup():
    lifter = Lifter(manual_functions={TARGET})
    lifter.func_start = 0x00120000
    lifter.func_end = 0x00120100

    generated = "\n".join(lifter.lift_instruction(_tail_jump()))

    assert "RECOMP_ITAIL(0x001E9100u)" in generated
    assert "sub_001E9100();" not in generated


def test_selected_tail_jump_keeps_exit_trace():
    lifter = Lifter(manual_functions={TARGET})
    lifter.func_start = 0x00120000
    lifter.func_end = 0x00120100
    lifter.trace_exit_name = "sub_00120000"

    generated = "\n".join(lifter.lift_instruction(_tail_jump()))

    assert 'RECOMP_TRACE_ESP("sub_00120000", "tail 0x001E9100")' in generated


def test_selected_conditional_tail_uses_manual_lookup():
    compare = Instruction(0x00120000, 2, "cmp", "eax, ecx", "39c8")
    compare.operands = [
        Operand(type="reg", reg="eax"),
        Operand(type="reg", reg="ecx"),
    ]
    jump = Instruction(
        0x00120002, 6, "je", f"0x{TARGET:x}", "0f8400000000")
    jump.jump_target = TARGET
    lifter = Lifter(manual_functions={TARGET})
    lifter.func_start = 0x00120000
    lifter.func_end = 0x00120100

    generated, _ = lift_basic_block(
        lifter, BasicBlock(start=0x00120000, instructions=[compare, jump]))
    output = "\n".join(generated)

    assert "RECOMP_ITAIL(0x001E9100u)" in output
    assert "sub_001E9100();" not in output


def test_direct_manual_call_saves_esp_before_argument_pushes():
    lines = [
        "    PUSH32(esp, ecx);",
        "    PUSH32(esp, 0x00120005u); "
        "RECOMP_ICALL_SAFE(0x001E9100u, _icall_esp); "
        "/* manual call 0x001E9100 */",
    ]

    fixed = _fixup_icall_esp_save(lines)
    save = next(i for i, line in enumerate(fixed) if "_icall_esp = g_esp" in line)
    argument = next(i for i, line in enumerate(fixed) if line.strip() == "PUSH32(esp, ecx);")

    assert save < argument


def test_split_translation_passes_manual_set_to_lifter():
    class FakeTranslator:
        def __init__(self):
            self.owned_function_starts = set()
            self.lifter = Lifter()
            self.seen_manual = None

        def translate_function(self, addr, func_info):
            self.seen_manual = self.lifter.manual_functions
            return f"void {func_info['name']}(void) {{}}"

    batch = BatchTranslator.__new__(BatchTranslator)
    batch.translator = FakeTranslator()
    functions = [
        (0x00120000, {"name": "sub_00120000"}),
        (TARGET, {"name": "sub_001E9100"}),
    ]

    with tempfile.TemporaryDirectory() as output_dir:
        batch.translate_batch_split(
            functions, output_dir, manual={TARGET})

    assert batch.translator.seen_manual == {TARGET}


# A project entry: the project defines sub_00034A60 itself, around the
# generated body that func_db names sub_00034A60_gen.
ENTRY = 0x00034A60
CALLER_START, CALLER_END = 0x00031000, 0x00031200


def _lifter_with_project_entry(wrapper=True):
    lifter = Lifter(manual_functions={ENTRY},
                    func_db={ENTRY: {"name": "sub_00034A60_gen"}},
                    wrapper_entry_addrs={ENTRY} if wrapper else None)
    lifter.func_start = CALLER_START
    lifter.func_end = CALLER_END
    return lifter


def _call_at(addr):
    insn = Instruction(addr, 5, "call", f"0x{ENTRY:x}", "e800000000")
    insn.call_target = ENTRY
    return insn


def _jump_at(addr):
    insn = Instruction(addr, 5, "jmp", f"0x{ENTRY:x}", "e900000000")
    insn.jump_target = ENTRY
    return insn


def _conditional_tail_at(addr):
    test = Instruction(addr, 2, "test", "edx, edx", "85d2")
    test.operands = [Operand(type="reg", reg="edx"), Operand(type="reg", reg="edx")]
    jump = Instruction(addr + 2, 6, "jne", f"0x{ENTRY:x}", "0f8500000000")
    jump.jump_target = ENTRY
    return BasicBlock(start=addr, instructions=[test, jump])


def _lift(lifter, form):
    if form == "call":
        return lifter.lift_instruction(_call_at(0x00031040))
    if form == "tail":
        return lifter.lift_instruction(_jump_at(0x00031080))
    return lift_basic_block(lifter, _conditional_tail_at(0x000310C0))[0]


# Transfer form -> (statement with the project entry, statement through the
# dispatcher when the same address is only a manual function).
TRANSFERS = {
    "call": ("PUSH32(esp, 0x00031045u); RECOMP_ABI_CALL(0x00034A60u, sub_00034A60);",
             "PUSH32(esp, 0x00031045u); RECOMP_ICALL_SAFE(0x00034A60u, _icall_esp);"),
    "tail": ("g_seh_ebp = ebp; sub_00034A60(); return;",
             "g_seh_ebp = ebp; RECOMP_ITAIL(0x00034A60u); return;"),
    "conditional tail": ("{ g_seh_ebp = ebp; sub_00034A60(); return; }",
                         "{ g_seh_ebp = ebp; RECOMP_ITAIL(0x00034A60u); return; }"),
}


@pytest.mark.parametrize("form", list(TRANSFERS))
def test_project_entry_is_entered_by_its_own_symbol(form):
    direct, routed = TRANSFERS[form]
    statement = "\n".join(_lift(_lifter_with_project_entry(), form))
    assert direct in statement
    assert "sub_00034A60_gen" not in statement
    assert "RECOMP_ICALL_SAFE" not in statement and "RECOMP_ITAIL" not in statement

    routed_statement = "\n".join(_lift(_lifter_with_project_entry(wrapper=False), form))
    assert routed in routed_statement


def test_split_translation_declares_and_dispatches_the_wrapper():
    import os

    class FakeTranslator:
        def __init__(self):
            self.owned_function_starts = set()
            self.lifter = Lifter()
            self.seen = None

        def translate_function(self, addr, func_info):
            self.seen = (set(self.lifter.manual_functions),
                         set(self.lifter.wrapper_entry_addrs))
            # A real lift records each call it names; the batch step uses that
            # table to decide which call targets lack a definition. Recording
            # the project's sub_X here checks that it counts as defined.
            self.lifter.referenced_calls[ENTRY] = "sub_00034A60"
            return f"void {func_info['name']}(void) {{}}\n"

    batch = BatchTranslator.__new__(BatchTranslator)
    batch.translator = FakeTranslator()
    functions = [
        (CALLER_START, {"name": "sub_00031000"}),
        (ENTRY, {"name": "sub_00034A60_gen"}),
    ]

    with tempfile.TemporaryDirectory() as output_dir:
        stats = batch.translate_batch_split(
            functions, output_dir, wrapped={ENTRY})
        with open(os.path.join(output_dir, "recomp_funcs.h")) as f:
            header = f.read()
        with open(os.path.join(output_dir, "recomp_dispatch.c")) as f:
            dispatch = f.read()

    assert batch.translator.seen == ({ENTRY}, {ENTRY})
    assert stats["unresolved_stubs"] == 0
    assert ("\n\n/* Project entry points for generated sub_X_gen bodies */\n"
            "void sub_00034A60(void);  /* 0x00034A60 */\n") in header
    assert "{ 0x00034A60u, (recomp_func_t)sub_00034A60 }," in dispatch
    assert "sub_00034A60_gen }" not in dispatch


def test_a_manual_address_is_not_also_wrapped():
    class FakeTranslator:
        def __init__(self):
            self.owned_function_starts = set()
            self.lifter = Lifter()

        def translate_function(self, addr, func_info):
            return f"void {func_info['name']}(void) {{}}"

    batch = BatchTranslator.__new__(BatchTranslator)
    batch.translator = FakeTranslator()
    with tempfile.TemporaryDirectory() as output_dir:
        batch.translate_batch_split(
            [(ENTRY, {"name": "sub_00034A60"})], output_dir,
            manual={ENTRY}, wrapped={ENTRY})
    assert batch.translator.lifter.wrapper_entry_addrs == set()
