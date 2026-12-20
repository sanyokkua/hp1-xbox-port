"""No alias entry on a flag test that nothing branches to.

The data-table pass makes an alias entry for every data word that equals an
instruction boundary inside a function. A small constant can equal one by
chance: in Harry Potter and the Chamber of Secrets the word 0x000C0001 sits in
.data many times, and 0xC0001 is the `je` right after `test eax, eax` inside
sub_000BF4E0. The alias became sub_000C0001, whose first statement tests a
flag no code in it had set (always clear in a new C function), so the null
check was lost. No x86 code enters a function on a flag read; a jump into the
middle of a body can (flags set before the jmp), so a branch target keeps its
alias.
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.disasm.functions import Function, FunctionDetector  # noqa: E402
from tools.disasm.labels import LabelManager  # noqa: E402
from tools.disasm.test_returning_body_switch import BASE, _engine  # noqa: E402

# +0: test eax, eax ; +2: je +5 (JE) ; +4: inc eax ; +5: nop ; +6: ret
BODY = bytes.fromhex("85c0" "7401" "40" "90" "c3")
JE = BASE + 2
INC = BASE + 4


def _detector(data, aliases):
    engine, image = _engine(data)
    det = FunctionDetector.__new__(FunctionDetector)
    det.engine = engine
    det.image = image
    det.labels = LabelManager()
    det.functions = {BASE: Function(start=BASE, end=BASE + len(BODY),
                                    name="sub_00010000", section=".text",
                                    confidence=1.0,
                                    detection_method="call_target")}
    det._alias_entries = dict(aliases)
    det._candidates = {}
    return det


def test_flag_test_reached_by_no_branch_gets_no_alias():
    det = _detector(BODY, {JE: BASE + len(BODY)})
    det._build_alias_entries()
    assert JE not in det.functions


def test_ordinary_instruction_keeps_its_alias():
    det = _detector(BODY, {INC: BASE + len(BODY)})
    det._build_alias_entries()
    assert det.functions[INC].detection_method == "tail_jump_alias"


def test_branch_target_keeps_its_alias():
    # +7: jmp JE (eb f9): a real jump into the flag test, flags set before it.
    det = _detector(BODY + bytes.fromhex("ebf9"), {JE: BASE + len(BODY)})
    det._build_alias_entries()
    assert JE in det.functions


def test_carry_in_entry_after_a_ret_keeps_its_alias():
    # A callee reached only through a data pointer may read the carry its
    # caller set: `adc eax, 1; ret 4` right after the previous body's ret.
    data = BODY + bytes.fromhex("83d001" "c20400")
    det = _detector(data, {BASE + len(BODY): BASE + len(data)})
    det._build_alias_entries()
    assert BASE + len(BODY) in det.functions


def test_entry_that_sets_carry_first_keeps_its_alias():
    # clc and stc set the carry: `clc; adc eax, 1` reads only what it set.
    data = BODY + bytes.fromhex("f8" "83d001" "c3")
    det = _detector(data, {BASE + len(BODY): BASE + len(data)})
    assert not det._reads_flags_on_entry(BASE + len(BODY))


def test_flag_test_named_only_by_a_test_immediate_gets_no_alias():
    # A constant an arithmetic or test instruction uses is a number, not a way
    # in (`test ebx, 0x40400` in Chamber of Secrets).
    data = BODY + bytes.fromhex("f7c3") + JE.to_bytes(4, "little") + bytes.fromhex("c3")
    det = _detector(data, {JE: BASE + len(BODY)})
    det._build_alias_entries()
    assert JE not in det.functions


def test_flag_test_named_by_a_mov_or_push_immediate_keeps_its_alias():
    # `mov ecx, JE` / `push JE` / `mov [eax], JE` may store a pointer the code
    # calls through: the alias stays (the translator warns on its flag read).
    for op in ("b9", "68", "c700"):
        data = BODY + bytes.fromhex(op) + JE.to_bytes(4, "little") + bytes.fromhex("c3")
        det = _detector(data, {JE: BASE + len(BODY)})
        det._build_alias_entries()
        assert JE in det.functions, op


def test_seeded_flag_test_keeps_its_alias():
    # A seed is an entry by hand: the filter never drops it.
    data = BODY + bytes.fromhex("c3")
    det = _detector(data, {JE: BASE + len(BODY)})
    det._candidates[JE] = (0.95, "seed_vtable_thunk")
    det._build_alias_entries()
    assert JE in det.functions


def test_flag_test_named_by_a_data_word_keeps_its_alias():
    # A word in a data table may be a pointer the code calls through.
    data = BODY + bytes.fromhex("c3")
    det = _detector(data, {JE: BASE + len(BODY)})
    det._data_ptr_values = {JE}
    det._build_alias_entries()
    assert JE in det.functions


def test_flag_read_inside_another_instruction_gets_no_alias():
    # 0x80072 in Chamber of Secrets: the `74 24` inside `mov esi, [esp+8]`
    # (8b 74 24 08) decodes as a je. Nothing reaches it and no code ends before
    # it (the bytes before are the same instruction), so it is not an entry.
    data = BODY + bytes.fromhex("8b742408" "c3")
    det = _detector(data, {BASE + len(BODY) + 1: BASE + len(data)})
    det.engine.decode_at(BASE + len(BODY) + 1)     # as an overlapping decode would
    assert det._reads_flags_on_entry(BASE + len(BODY) + 1)
    det._build_alias_entries()
    assert BASE + len(BODY) + 1 not in det.functions


if __name__ == "__main__":
    test_flag_test_named_only_by_a_test_immediate_gets_no_alias()
    test_flag_test_named_by_a_mov_or_push_immediate_keeps_its_alias()
    test_seeded_flag_test_keeps_its_alias()
    test_flag_test_named_by_a_data_word_keeps_its_alias()
    test_flag_read_inside_another_instruction_gets_no_alias()
    test_flag_test_reached_by_no_branch_gets_no_alias()
    test_ordinary_instruction_keeps_its_alias()
    test_branch_target_keeps_its_alias()
    test_carry_in_entry_after_a_ret_keeps_its_alias()
    test_entry_that_sets_carry_first_keeps_its_alias()
    print("flag_reading_alias: ALL PASS")
