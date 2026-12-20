# SPDX-License-Identifier: MIT
"""Blocks no path enters are not lifted, so their flag reads are not left on `_flags`.

A body that runs past its last `ret` into the next function's code (alias entries and overlapping
extents give many: Chamber of Secrets had 131 of its 140 never-set `_flags` conditions there, e.g.
eleven copies of 0x7DA02 in bodies that end at 0x7E000) holds code that cannot run from this entry:
nothing before it falls or jumps into it. Its flags have no source, so each jcc there lifted to the
never-assigned `_flags` and read like a lost branch, while the owner's own body lifts it right.
"""
from tools.recomp import config
from tools.recomp.translator import FunctionTranslator

BASE = 0x10000


def _translate(image):
    config._install([config.Section(".text", BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin="flag-dead-blocks")
    db = {BASE: {"start": hex(BASE), "end": BASE + len(image), "_addr": BASE,
                 "size": len(image)}}
    t = FunctionTranslator(image, db)
    return t, t.translate_function(BASE, db[BASE])


def test_code_after_the_last_ret_is_not_lifted():
    # The shape of 0x61AD3..0x61AF4 inside sub_000619B0 (it belongs to sub_00061AC0):
    # xor eax,eax; ret | dead: sub eax,2; je b; dec eax; jmp j; b: cmp eax,0xC; j: jne t;
    # mov eax,1; t: ret
    image = bytes.fromhex("31c0" "c3" "83e802" "7403" "48" "eb03" "83f80c" "7505"
                          "b801000000" "c3")
    t, code = _translate(image)
    assert "if (_flags" not in code, code
    assert "loc_0001000E" not in code and "eax = 1" not in code, code
    assert "no path enters" in code, code
    assert not t.flag_join_warnings


def test_a_block_entered_by_a_jump_is_still_lifted():
    # test eax,eax; je t; ret; t: dec ecx; jne u; ret; u: inc eax; ret
    image = bytes.fromhex("85c0" "7401" "c3" "49" "7501" "c3" "40" "c3")
    _, code = _translate(image)
    assert "loc_00010005" in code and "loc_00010009" in code, code
    assert "if (_flags" not in code, code
