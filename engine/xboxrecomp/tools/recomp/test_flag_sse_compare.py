# SPDX-License-Identifier: MIT
"""Flags left by the SSE compares (comiss, ucomiss, comisd, ucomisd): a join
of compare paths keeps reading the _fca/_fcb snapshot, lahf builds AH from it,
and each jcc condition gives the x86 answer, NaN included."""

import math

import pytest

from . import config
from .disasm import Operand
from .lifter import _make_condition, _lahf_value
from .translator import FunctionTranslator, _merge_flag_states

BASE = 0x00011000

_CONFIG_GLOBALS = (
    "_SECTIONS", "SECTIONS", "_configured_from",
    "TEXT_VA_START", "TEXT_VA_END", "RDATA_VA_START", "RDATA_VA_END",
    "DATA_VA_START", "DATA_VA_END", "KERNEL_THUNK_ADDR", "ENTRY_POINT",
)


@pytest.fixture
def translate():
    saved = {k: getattr(config, k) for k in _CONFIG_GLOBALS}

    def run(code_hex):
        image = bytes.fromhex(code_hex)
        config._install(
            [config.Section(".text", BASE, len(image), 0, len(image), True)],
            entry_point=BASE, kernel_thunk_addr=BASE, origin="sse-flags-fixture")
        db = {BASE: {"start": f"0x{BASE:08X}", "end": BASE + len(image),
                     "_addr": BASE, "size": len(image)}}
        return FunctionTranslator(image, db).translate_function(BASE, db[BASE])

    yield run
    for k, v in saved.items():
        setattr(config, k, v)


def _xmm(n):
    return Operand(type="reg", reg=f"xmm{n}")


def test_join_of_different_sse_compares_branches_on_the_snapshot(translate):
    # Two paths, one ending in comisd xmm1,xmm3 and one in ucomiss xmm4,xmm1,
    # meet at a ja; the ja must test the snapshot, not the _flags fallback.
    code = ("83fa00" "7506"          # cmp edx, 0; jne +6
            "660f2fcb" "eb03"        # comisd xmm1, xmm3; jmp +3
            "0f2ee1"                 # ucomiss xmm4, xmm1
            "7701" "90" "c3")        # ja +1; nop; ret
    c = translate(code)
    assert "    if ((_fca > _fcb)) goto loc_00011011; /* ja: above (unsigned >)" in c
    assert "_flags /* ja" not in c


def test_merge_rules():
    a = ("comiss", [_xmm(0), _xmm(1)])
    b = ("ucomisd", [_xmm(2), _xmm(0)])
    cmp = ("cmp", [Operand(type="reg", reg="eax"), Operand(type="reg", reg="ecx")])
    assert _merge_flag_states([a, b]) is a
    assert _merge_flag_states([a, b], markers=False) is a
    mixed = _merge_flag_states([a, cmp])
    assert mixed[0] != "comiss"
    assert _merge_flag_states([cmp, a], markers=False)[0] != "cmp"


def test_lahf_after_comisd_writes_ah_from_the_snapshot(translate):
    # comisd xmm2, xmm5; lahf; test ah, 0x41; je +1; nop; ret
    c = translate("660f2fd5" "9f" "f6c441" "7401" "90" "c3")
    unordered = "(_fca != _fca || _fcb != _fcb)"
    assert ("    SET_HI8(eax, (uint8_t)(0x02"
            f" | ((_fca == _fcb || {unordered}) ? 0x40 : 0)"
            f" | ({unordered} ? 0x04 : 0)"
            f" | ((_fca < _fcb || {unordered}) ? 0x01 : 0))); /* lahf */") in c
    assert "lahf - load AH" not in c


# ZF, PF, CF after an SSE compare (Intel SDM, COMISS).
def _flags(a, b):
    if math.isnan(a) or math.isnan(b):
        return 1, 1, 1
    if a < b:
        return 0, 0, 1
    if a == b:
        return 1, 0, 0
    return 0, 0, 0


_JCC = {
    "ja": lambda z, p, c: not c and not z, "jae": lambda z, p, c: not c,
    "jb": lambda z, p, c: c, "jbe": lambda z, p, c: c or z,
    "je": lambda z, p, c: z, "jne": lambda z, p, c: not z,
    "jp": lambda z, p, c: p, "jnp": lambda z, p, c: not p,
}
_PAIRS = [(1.0, 2.0), (2.0, 2.0), (3.0, 2.0), (math.nan, 2.0), (2.0, math.nan)]


def _c_to_py(expr):
    py = expr.split("/*")[0].replace("||", " or ").replace("&&", " and ")
    return py.replace("!=", "<>").replace("!", " not ").replace("<>", "!=")


@pytest.mark.parametrize("jcc", sorted(_JCC))
def test_conditions_match_x86(jcc):
    expr = _make_condition(jcc, "comiss", [_xmm(0), _xmm(1)])[0]
    for a, b in _PAIRS:
        got = bool(eval(_c_to_py(expr), {"_fca": a, "_fcb": b}))
        assert got == bool(_JCC[jcc](*_flags(a, b))), (jcc, a, b, expr)


def test_lahf_byte_matches_x86():
    expr = _lahf_value("ucomiss", [_xmm(0), _xmm(1)])
    py = expr.replace("(uint8_t)", "")
    py = py.replace("||", " or ").replace("!=", "<>").replace("<>", "!=")
    import re
    while "?" in py:
        py = re.sub(r"\(\(([^?]*?)\) \? (0x[0-9A-Fa-f]+) : 0\)",
                    lambda m: f"({m.group(2)} if ({m.group(1)}) else 0)", py, count=1)
        py = re.sub(r"\((\([^?()]*\)) \? (0x[0-9A-Fa-f]+) : 0\)",
                    lambda m: f"({m.group(2)} if {m.group(1)} else 0)", py, count=1)
    for a, b in _PAIRS:
        z, p, c = _flags(a, b)
        want = 0x02 | (0x40 if z else 0) | (0x04 if p else 0) | (0x01 if c else 0)
        assert eval(py, {"_fca": a, "_fcb": b}) == want, (a, b, py)
