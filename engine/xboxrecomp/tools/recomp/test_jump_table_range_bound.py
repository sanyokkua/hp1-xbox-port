# SPDX-License-Identifier: MIT
"""A switch longer than the default 256-slot table read: its own range check gives the length.

A script interpreter's opcode switch (`cmp eax, 0x186; ja; jmp [eax*4 + table]`) has 391 slots. The table readers stopped
at 256, so opcodes 256..390 had no arm: their code was not lifted, and each such opcode was an [ICALL] miss that left the
interpreter's state wrong. Every reader of a table without a census is checked here: the lifter's own, the arm entries of
a split switch, the recovered CFG and the widened body's census.
"""
import struct

from tools.recomp import config
from tools.recomp.translator import FunctionTranslator

BASE = 0x10000
SLOTS = 300


def _image(slots=SLOTS, bounded=True):
    """cmp eax, slots-1 ; ja default (rel32) ; jmp [eax*4 + table] ; an `inc eax ; ret` arm a slot ; default: ret ;
    table. Not bounded: nops instead of the range check."""
    cmp = bytes([0x3D]) + struct.pack('<I', slots - 1)
    arms_at = BASE + len(cmp) + 6 + 7
    default = arms_at + 2 * slots
    table = default + 1
    ja = bytes([0x0F, 0x87]) + struct.pack('<i', default - (BASE + len(cmp) + 6))
    check = cmp + ja if bounded else b"\x90" * (len(cmp) + len(ja))
    jmp = bytes.fromhex("ff2485") + struct.pack('<I', table)
    targets = [arms_at + 2 * i for i in range(slots)]
    image = (check + jmp + bytes.fromhex("40c3") * slots + b"\xc3"
             + struct.pack(f'<{slots}I', *targets) + struct.pack('<I', 0xFFFFFFFF))
    return image, table, targets


def _translator(end=None, **image_args):
    """The dispatcher as one function [BASE, end), default up to its table."""
    image, table, targets = _image(**image_args)
    end = table if end is None else end(targets)
    config._install([config.Section('.text', BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin='jump-table-range-bound-test')
    db = {BASE: {'start': hex(BASE), 'end': end, '_addr': BASE, 'size': end - BASE, 'name': f'sub_{BASE:08X}'}}
    return FunctionTranslator(image, db), db, table, targets


def test_range_check_extends_the_table_past_256_slots():
    tr, db, table, targets = _translator()
    code = tr.translate_function(BASE, db[BASE])
    assert f"switch: {SLOTS} entries, {SLOTS} targets" in code
    assert f"loc_{targets[-1]:08X}:" in code
    assert f"if (_jt == 0x{targets[-1]:08X}u) goto loc_{targets[-1]:08X};" in code


def test_no_range_check_keeps_the_256_slot_read():
    tr, db, table, targets = _translator(bounded=False)
    code = tr.translate_function(BASE, db[BASE])
    assert "switch: 256 entries, 256 targets" in code


def test_flags_set_between_the_cmp_and_the_ja_are_no_range_check():
    # cmp eax, 299 ; test ecx, ecx ; ja: the branch reads the test, the cmp bounds nothing
    image = (bytes.fromhex("3d2b010000") + bytes.fromhex("85c9") + bytes.fromhex("0f8700000000")
             + bytes.fromhex("ff2485") + struct.pack('<I', BASE + 0x100)).ljust(0x200, b"\x90")
    config._install([config.Section('.text', BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin='jump-table-range-bound-test')
    tr = FunctionTranslator(image, {})
    body = tr.disasm.disassemble_function(image[:20], BASE, BASE + 20)
    assert body[-1].mnemonic == "jmp" and tr._switch_bounds(body) == {}
    kept = image[:5] + bytes.fromhex("8bd1") + image[7:]      # mov edx, ecx instead: the check stands
    body = tr.disasm.disassemble_function(kept[:20], BASE, BASE + 20)
    assert tr._switch_bounds(body) == {BASE + 0x100: SLOTS}


def test_the_range_check_says_nothing_about_slots_before_the_table():
    # 280 pointers before the base, 300 after it: the raised limit is for the forward read only
    before = 280
    table = BASE + 0x100 + 4 * before
    image = (b"\x90" * 0x100 + struct.pack(f'<{before + SLOTS}I', *[BASE + 4] * (before + SLOTS))
             + struct.pack('<I', 0xFFFFFFFF))
    config._install([config.Section('.text', BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin='jump-table-range-bound-test')
    tr = FunctionTranslator(image, {})
    assert len(tr._read_local_jump_table(table, BASE, BASE + 0x100, max_entries=SLOTS)) == 256 + SLOTS


def test_an_arm_past_256_slots_and_past_the_function_gets_an_entry():
    tr, db, table, targets = _translator(end=lambda arms: arms[-1])
    # one arm outside the function: the jump dispatches by address, so every arm gets one
    assert tr.discover_jump_table_entries() == set(targets)


def test_recovered_cfg_reads_the_table_to_its_range_check():
    tr, db, table, targets = _translator()
    instructions, tables, _ = tr._recover_cfg(BASE, table + 4 * SLOTS, set(), set())
    assert tables == {table: targets}
    assert targets[-1] in {insn.address for insn in instructions}


def test_widened_body_census_reads_the_table_to_its_range_check():
    tr, db, table, targets = _translator()
    instructions = tr.disasm.disassemble_function(tr._read_func_bytes(BASE, table), BASE, table)
    assert tr._full_census(BASE, table, instructions, {}) == {table: targets}
