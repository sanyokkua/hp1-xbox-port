# SPDX-License-Identifier: MIT
"""table_entry_own_body: a data-table alias in a gap ends where its own body ends.

For a title with thousands of static initialisers in one gap that only the CRT's
initialiser table names. Ending each alias at the next detected function start
gives every one of them the whole rest of the gap, which is quadratic in their
number. With the setting the measure used for detected functions stops each at
its ret. Off by default: it changes the lifted C of a title that works without.
"""
import os
import struct
import sys
from types import SimpleNamespace
from unittest.mock import MagicMock

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.disasm import disasm  # noqa: E402
from tools.disasm.cache import AnalysisCache  # noqa: E402
from tools.disasm.engine import DisasmEngine  # noqa: E402
from tools.disasm.functions import Function, FunctionDetector  # noqa: E402
from tools.disasm.labels import LabelManager  # noqa: E402

TEXT = 0x10000
DATA = 0x20000

THUNK = bytes.fromhex("b801000000" "c3")          # mov eax, 1 ; ret   (6 bytes)
PAD = b"\x90" * (0x10 - len(THUNK))


class Image:
    base_address = TEXT
    entry_point = TEXT

    def __init__(self, code, data):
        self.code, self.data = code, data
        self.image_size = DATA + len(data) - TEXT
        self.text = SimpleNamespace(name=".text", virtual_addr=TEXT,
                                    virtual_size=len(code), executable=True)
        self.rdata = SimpleNamespace(name=".data", virtual_addr=DATA,
                                     virtual_size=len(data), executable=False)
        self.sections = [self.text, self.rdata]

    def get_section_at_va(self, addr):
        for s in self.sections:
            if s.virtual_addr <= addr < s.virtual_addr + s.virtual_size:
                return s
        return None

    def get_section_data(self, section):
        return self.code if section is self.text else self.data

    def read_bytes_at_va(self, addr, size):
        s = self.get_section_at_va(addr)
        if s is None:
            return b""
        off = addr - s.virtual_addr
        return self.get_section_data(s)[off:off + size]

    def read_u32_at_va(self, addr):
        b = self.read_bytes_at_va(addr, 4)
        return struct.unpack("<I", b)[0] if len(b) == 4 else None


def _detector(code, data, functions, own_body=True):
    image = Image(code, data)
    engine = DisasmEngine(image)
    engine.linear_sweep(image.text)
    engine.resync_jump_tables()
    det = FunctionDetector.__new__(FunctionDetector)
    det.engine, det.image, det.labels = engine, image, LabelManager()
    det.functions = {a: Function(start=a, end=e, name=f"sub_{a:08X}",
                                 section=".text", confidence=1.0,
                                 detection_method="call_target")
                     for a, e in functions}
    det._alias_entries = {}
    det.table_entry_own_body = own_body
    det._candidates = {}
    return det


def test_each_gap_alias_ends_at_its_own_ret():
    # +0x00 detected function (ret), +0x10 / +0x20 / +0x30 thunks named only by
    # the data table, +0x100 the next detected function.
    code = b"\xc3" + b"\x90" * 15 + (THUNK + PAD) * 3
    code += b"\x90" * (0x100 - len(code)) + b"\xc3" + b"\x90" * 15
    targets = [TEXT + 0x10, TEXT + 0x20, TEXT + 0x30]
    data = b"".join(struct.pack("<I", t) for t in targets)
    det = _detector(code, data, [(TEXT, TEXT + 1), (TEXT + 0x100, TEXT + 0x101)])
    det._pass_data_ptr_targets([det.image.text])
    for t in targets:
        assert det._alias_entries[t] == t + len(THUNK), hex(det._alias_entries[t])


def test_off_an_alias_runs_to_the_next_function_and_a_long_body_is_no_entry():
    code = b"\xc3" + b"\x90" * 15 + THUNK + PAD + b"\x40" * 200 + b"\xc3"
    code += b"\x90" * (0x200 - len(code)) + b"\xc3"
    data = struct.pack("<II", TEXT + 0x10, TEXT + 0x20)
    det = _detector(code, data, [(TEXT, TEXT + 1), (TEXT + 0x200, TEXT + 0x201)],
                    own_body=False)
    det._pass_data_ptr_targets([det.image.text])
    assert det._alias_entries == {TEXT + 0x10: TEXT + 0x200}


@pytest.mark.parametrize("on", [False, True])
def test_the_disassembler_hands_the_setting_to_the_detector(monkeypatch, on):
    class Made(Exception):
        pass

    def detector(*args, table_entry_own_body=False):
        raise Made(table_entry_own_body)

    for name in ("load_image", "LabelManager", "populate_entry_point",
                 "populate_kernel_labels", "extract_strings",
                 "populate_string_labels", "DisasmEngine", "build_xrefs"):
        monkeypatch.setattr(disasm, name, MagicMock())
    monkeypatch.setattr(disasm, "FunctionDetector", detector)
    d = disasm.Disassembler("x.xbe", force=True, table_entry_own_body=on)
    monkeypatch.setattr(d, "_get_target_sections", lambda: [])
    with pytest.raises(Made) as made:
        d.run()
    assert made.value.args == (on,)


def test_the_setting_is_part_of_the_cache_key():
    assert AnalysisCache._opts_key(False) != AnalysisCache._opts_key(
        False, table_entry_own_body=True)


def test_a_gap_alias_keeps_a_body_that_jumps_forward():
    # jz over a block: the body runs to the second ret, not the first.
    body = bytes.fromhex("85c0" "7406" "b801000000" "c3" "31c0" "c3")
    code = b"\xc3" + b"\x90" * 15 + body
    code += b"\x90" * (0x100 - len(code)) + b"\xc3"
    data = struct.pack("<I", TEXT + 0x10)
    det = _detector(code, data, [(TEXT, TEXT + 1), (TEXT + 0x100, TEXT + 0x101)])
    det._pass_data_ptr_targets([det.image.text])
    assert det._alias_entries[TEXT + 0x10] == TEXT + 0x10 + len(body)


def test_a_gap_entry_with_a_long_straight_body_is_found():
    # A virtual named only by a vtable, over 64 instructions before its first
    # ret: 200 x `inc eax` then ret.
    body = b"\x40" * 200 + b"\xc3"
    code = b"\xc3" + b"\x90" * 15 + body
    code += b"\x90" * (0x200 - len(code)) + b"\xc3"
    data = struct.pack("<I", TEXT + 0x10)
    det = _detector(code, data, [(TEXT, TEXT + 1), (TEXT + 0x200, TEXT + 0x201)])
    det._pass_data_ptr_targets([det.image.text])
    assert det._alias_entries.get(TEXT + 0x10) == TEXT + 0x10 + len(body)
