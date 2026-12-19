"""
Self-check for a switch whose arms run past the dispatching entry's end.

Run: py -3 tools/recomp/test_switch_extent.py

MSVC lays a switch out as: dispatch, arms, shared epilogue, then the dword
table. A function list often cuts that body before its table: a gap-prologue
start after an arm's `ret`, a seed on the shared epilogue, or an end at the
first `ret` when the table was too short to measure. The lifter used to end
the switch at the first arm outside the entry's range and send the remaining
indexes to an indirect tail call. An arm that is a function start of its own
resolved; an arm that is only code inside another piece (it jumps back into a
sibling arm) had no body, and the runtime stopped. Harry Potter and the
Chamber of Secrets lost four arms this way (0xCF474, 0x67B3C, 0x105F42,
0xE1326).

The pass extends the dispatcher over the code reachable from its own table's
arms, up to the table, so every arm is a label of the same body. It must leave
a table in a data section alone (a callback array is not a local switch) and
fail closed when the arms run into bytes it could not decode.
"""

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.recomp import config  # noqa: E402
from tools.recomp.translator import FunctionTranslator  # noqa: E402

BASE = 0x00010000
ARM0 = BASE + 0x10    # ret
ARM1 = BASE + 0x11    # inc eax; MID: inc eax; ret
MID = BASE + 0x12     # the middle of ARM1, the target of ARM3's jump back
SPLIT = BASE + 0x14   # ARM2, a gap-prologue start after ARM1's ret
ARM3 = BASE + 0x16    # jmp MID: no function can start here
EPI = BASE + 0x18     # shared epilogue, seeded as a function of its own
TABLE = BASE + 0x1C   # ARM0, ARM1, SPLIT, ARM3
DATA = BASE + 0x100   # a data section


def _entry(start, end, method):
    return {"start": f"0x{start:08X}", "end": end, "_addr": start,
            "size": end - start, "detection_method": method,
            "section": ".text"}


def _image(table_va, arms3=b"\xEB\xFA", order=(ARM0, ARM1, SPLIT, ARM3)):
    image = bytearray(b"\xCC" * 0x200)

    def put(va, data):
        image[va - BASE:va - BASE + len(data)] = data

    put(BASE, b"\x83\xF8\x03")                                   # cmp eax, 3
    put(BASE + 3, b"\x0F\x87" + (EPI - (BASE + 9)).to_bytes(4, "little"))
    put(BASE + 9, b"\xFF\x24\x85" + table_va.to_bytes(4, "little"))
    put(ARM0, b"\xC3")
    put(ARM1, b"\x40\x40\xC3")
    put(SPLIT, b"\x48\xC3")                                      # dec eax; ret
    put(ARM3, arms3)                                             # jmp MID
    put(EPI, b"\xC3")
    put(table_va, b"".join(t.to_bytes(4, "little")
                           for t in order))
    return bytes(image)


def _translator(image, func_db, data_section=False):
    sections = [config.Section(".text", BASE, 0x100, 0x0000, 0x100, True)]
    if data_section:
        sections.append(
            config.Section(".rdata", DATA, 0x100, 0x100, 0x100, False))
    config._install(sections, entry_point=BASE, kernel_thunk_addr=BASE,
                    origin="switch-extent-test")
    return FunctionTranslator(image, func_db)


def _split_db():
    # The dispatcher ends at the gap prologue, which ends at its own ret; the
    # epilogue is a seed. Nothing covers ARM3.
    return {BASE: _entry(BASE, SPLIT, "call_target"),
            SPLIT: _entry(SPLIT, ARM3, "gap_prologue"),
            EPI: _entry(EPI, EPI + 1, "seed_vtable_thunk")}


def _lift(translator):
    # The production order (Recompiler.__init__).
    translator.discover_cfg_ownership()
    translator.discover_switch_extents()
    translator.discover_jump_table_entries()
    return translator.translate_function(BASE, translator.func_db[BASE])


def test_arms_past_the_end_stay_in_the_switch():
    translator = _translator(_image(TABLE), _split_db())
    code = _lift(translator)
    assert "switch: 4 entries" in code, code
    for arm in (ARM0, ARM1, SPLIT, ARM3, MID):
        assert f"loc_{arm:08X}: ;" in code, (hex(arm), code)
    assert f"goto loc_{MID:08X};" in code, code
    # The other pieces keep their own bodies.
    assert SPLIT in translator.func_db and EPI in translator.func_db
    print("ok  arms_past_the_end_stay_in_the_switch")


def test_first_slot_past_the_end_keeps_the_rest():
    # The table's first slot is past the function's end (it ended at the
    # first ret). Truncating at the first slot outside the range kept no arm,
    # and the jump became a bare indirect tail (Chamber of Secrets 0x67AA0).
    db = {BASE: _entry(BASE, SPLIT, "call_target")}
    translator = _translator(
        _image(TABLE, order=(SPLIT, ARM3, ARM0, ARM1)), db)
    code = _lift(translator)
    assert "switch: 4 entries" in code, code
    assert f"loc_{ARM3:08X}: ;" in code, code
    print("ok  first_slot_past_the_end_keeps_the_rest")


def test_table_in_a_data_section_is_left_alone():
    db = _split_db()
    translator = _translator(_image(DATA), db, data_section=True)
    translator.discover_cfg_ownership()
    assert translator.discover_switch_extents() == set()
    print("ok  table_in_a_data_section_is_left_alone")


def test_arm_running_into_the_table_fails_closed():
    # ARM3 is `inc eax` with nothing decodable before the table: falls off.
    image = bytearray(_image(TABLE, arms3=b"\x40\x40"))
    image[EPI - BASE:TABLE - BASE] = b"\x40" * (TABLE - EPI)
    translator = _translator(bytes(image), _split_db())
    translator.discover_cfg_ownership()
    assert translator.discover_switch_extents() == set()
    print("ok  arm_running_into_the_table_fails_closed")


def _blank():
    return bytearray(b"\xCC" * 0x200)


def _put(image, va, data):
    image[va - BASE:va - BASE + len(data)] = data


def _words(*values):
    return b"".join(v.to_bytes(4, "little") for v in values)


def _dispatch(image, default, table):
    """cmp eax, 1; ja default; jmp [eax*4 + table]: ends at BASE + 0x0C."""
    _put(image, BASE, b"\x83\xF8\x01\x77" + bytes([default - (BASE + 5)])
         + b"\xFF\x24\x85" + table.to_bytes(4, "little"))


def test_range_check_bounds_the_table():
    # A 2-entry table followed by a word equal to ARM0 + 1. Read without its
    # bound, the word became a third arm whose decode overlaps ARM0's mov, and
    # case 0 fell through into it.
    arm0, arm1, default, table = BASE + 0x0C, BASE + 0x12, BASE + 0x15, BASE + 0x18
    image = _blank()
    _dispatch(image, default, table)
    _put(image, arm0, bytes.fromhex("b840c39090" "c3"))  # mov eax, 0x9090C340; ret
    _put(image, arm1, bytes.fromhex("31c0c3"))
    _put(image, default, b"\xC3")
    _put(image, table, _words(arm0, arm1, arm0 + 1))
    translator = _translator(bytes(image),
                             {BASE: _entry(BASE, arm0, "call_target")})
    code = _lift(translator)
    assert "switch: 2 entries" in code, code
    assert f"loc_{arm0 + 1:08X}" not in code, code
    print("ok  range_check_bounds_the_table")


def test_nested_switch_through_rdata_keeps_its_arms():
    # ARM1 dispatches again through a table in .rdata; both of its targets
    # are in the recovered tail and need labels there.
    arm0, arm1 = BASE + 0x0C, BASE + 0x0D
    n1, n2, ret, default, table = (BASE + 0x14, BASE + 0x17, BASE + 0x19,
                                   BASE + 0x1A, BASE + 0x1C)
    image = _blank()
    _dispatch(image, default, table)
    _put(image, arm0, b"\xC3")
    _put(image, arm1, b"\xFF\x24\x8D" + DATA.to_bytes(4, "little"))
    _put(image, n1, b"\x40\xEB\x02")                  # inc eax; jmp ret
    _put(image, n2, b"\x48\xC3")
    _put(image, ret, b"\xC3")
    _put(image, default, b"\xC3")
    _put(image, table, _words(arm0, arm1))
    _put(image, DATA, _words(n1, n2))
    translator = _translator(bytes(image),
                             {BASE: _entry(BASE, arm0, "call_target")},
                             data_section=True)
    code = _lift(translator)
    for target in (n1, n2):
        assert f"if (_jt == 0x{target:08X}u) goto loc_{target:08X};" in code, code
        assert f"loc_{target:08X}: ;" in code, code
    print("ok  nested_switch_through_rdata_keeps_its_arms")


def test_reachable_nop_at_the_end_falls_into_its_handler():
    # The range check jumps to a nop that is the body's last instruction; the
    # default handler after it ends in ret 4. Taken for padding, the handler
    # was left out and the nop fell into case 0's plain ret.
    nop, handler, arm0, arm1, table = (BASE + 0x0C, BASE + 0x0D, BASE + 0x10,
                                       BASE + 0x11, BASE + 0x14)
    image = _blank()
    _dispatch(image, nop, table)
    _put(image, nop, b"\x90")
    _put(image, handler, b"\xC2\x04\x00")
    _put(image, arm0, b"\xC3")
    _put(image, arm1, b"\xC3")
    _put(image, table, _words(arm0, arm1))
    translator = _translator(bytes(image),
                             {BASE: _entry(BASE, handler, "call_target")})
    code = _lift(translator)
    assert "/* ret 4 */" in code, code
    assert f"loc_{arm0:08X}: ;" in code, code
    print("ok  reachable_nop_at_the_end_falls_into_its_handler")


def test_arm_with_its_own_entry_is_not_inlined():
    # A manual replacement (protected) or another function's real start keeps
    # its own body: the switch reaches it through the indirect tail, which
    # resolves to the replacement.
    for name, db_extra, protected in (
            ("protected", {}, {SPLIT}),
            ("call target", {SPLIT: _entry(SPLIT, ARM3, "call_target")}, set())):
        db = _split_db()
        db.update(db_extra)
        translator = _translator(_image(TABLE), db)
        translator.protected_function_starts = protected
        code = _lift(translator)
        assert "switch: 3 entries" in code, (name, code)
        assert f"_jt == 0x{SPLIT:08X}u" not in code, (name, code)
        assert f"loc_{ARM3:08X}: ;" in code, (name, code)
    print("ok  arm_with_its_own_entry_is_not_inlined")


if __name__ == "__main__":
    test_arms_past_the_end_stay_in_the_switch()
    test_first_slot_past_the_end_keeps_the_rest()
    test_table_in_a_data_section_is_left_alone()
    test_arm_running_into_the_table_fails_closed()
    test_range_check_bounds_the_table()
    test_nested_switch_through_rdata_keeps_its_arms()
    test_reachable_nop_at_the_end_falls_into_its_handler()
    test_arm_with_its_own_entry_is_not_inlined()
    print("switch_extent: ALL PASS")
