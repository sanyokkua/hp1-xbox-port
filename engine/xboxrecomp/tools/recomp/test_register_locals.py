# SPDX-License-Identifier: MIT
"""Register-local passes: where the body boundary is emitted, and how the
locals are loaded after it, written back before calls, runtime services and
returns, reloaded after calls, and written back at the end of the body."""

import re

import pytest

from . import config
from .disasm import Instruction
from .translator import (FunctionTranslator, _cache_int_registers, _cache_mmx_leaf_registers,
                         _cache_x87_top, _sync_around_guest_calls, _INT_SYNC_POINTS)

BASE = 0x00011000
HEAD = ["void sub_00011000(void)", "{", "    RECOMP_PREEMPT();"]
AT = len(HEAD) - 1   # index of the boundary line

_CONFIG_GLOBALS = (
    "_SECTIONS", "SECTIONS", "_configured_from",
    "TEXT_VA_START", "TEXT_VA_END", "RDATA_VA_START", "RDATA_VA_END",
    "DATA_VA_START", "DATA_VA_END", "KERNEL_THUNK_ADDR", "ENTRY_POINT",
)


@pytest.fixture
def translate(monkeypatch):
    saved = {k: getattr(config, k) for k in _CONFIG_GLOBALS}
    for k in ("RECOMP_LEAF_LOCALS", "RECOMP_X87_LOCALS", "RECOMP_REG_LOCALS"):
        monkeypatch.delenv(k, raising=False)

    def run(code_hex):
        image = bytes.fromhex(code_hex)
        config._install(
            [config.Section(".text", BASE, len(image), 0, len(image), True)],
            entry_point=BASE, kernel_thunk_addr=BASE, origin="locals-test")
        db = {BASE: {"start": f"0x{BASE:08X}", "end": BASE + len(image),
                     "_addr": BASE, "size": len(image)}}
        return FunctionTranslator(image, db).translate_function(BASE, db[BASE])

    yield run
    for k, v in saved.items():
        setattr(config, k, v)


# ── pre-emption point ──

def test_preempt_once_after_ebp_and_before_flags(translate):
    # push ebp; mov ebp,esp; cmp eax,ecx; je +0; pop ebp; ret
    c = translate("558bec39c874005dc3")
    assert c.count("    RECOMP_PREEMPT();\n") == 1
    assert c.index("ebp = g_ebp;") < c.index("RECOMP_PREEMPT();")
    assert c.index("RECOMP_PREEMPT();") < c.index("int _flags = 0; /* fallback flag var */")


def test_preempt_is_the_first_body_line_without_ebp(translate):
    c = translate("8b442404c3")
    assert c.split("{\n", 1)[1].startswith("    RECOMP_PREEMPT();\n")


# ── call wrapping helper ──

def test_wrap_puts_spill_before_and_reload_after_the_call():
    line = ("PUSH32(esp, 0x0004C2E5u); RECOMP_ABI_CALL(0x00019D90u, sub_00019D90); "
            "/* call 0x00019D90 */")
    assert _sync_around_guest_calls(line, _INT_SYNC_POINTS, "S", "R") == (
        "PUSH32(esp, 0x0004C2E5u); S RECOMP_ABI_CALL(0x00019D90u, sub_00019D90); R "
        "/* call 0x00019D90 */")


def test_wrap_returns_and_tail_calls():
    line = "    g_seh_ebp = ebp; sub_00012000(); return; /* tail jmp 0x00012000 */"
    assert _sync_around_guest_calls(line, _INT_SYNC_POINTS, "S", "R") == (
        "    g_seh_ebp = ebp; S sub_00012000(); R { S return; } /* tail jmp 0x00012000 */")


def test_wrap_without_spill_leaves_returns():
    assert _sync_around_guest_calls("return;", _INT_SYNC_POINTS, "", "R") == "return;"


def test_wrap_reads_back_before_the_next_write_back_at_a_shared_boundary():
    line = "sub_00012000();sub_00013000();"
    assert _sync_around_guest_calls(line, _INT_SYNC_POINTS, "S", "R") == (
        "S sub_00012000(); RS sub_00013000(); R")


def test_wrap_of_a_call_in_another_call_arguments():
    line = "RECOMP_ICALL_SAFE(0x1u, sub_00012000());"
    assert _sync_around_guest_calls(line, _INT_SYNC_POINTS, "S", "R") == (
        "S RECOMP_ICALL_SAFE(0x1u, S sub_00012000()); R R")


def test_wrap_skips_unclosed_calls():
    line = "RECOMP_ABI_CALL(0x1u, sub_00000001; x"
    assert _sync_around_guest_calls(line, _INT_SYNC_POINTS, "S", "R") == line


# ── integer registers ──

def test_int_registers_in_locals():
    body = ["    eax = MEM32(esp + 4);",
            "    PUSH32(esp, 0x00011009u); RECOMP_ABI_CALL(0x00011009u, sub_00011009); /* call */",
            "    esp += 4; return; /* ret */"]
    out = _cache_int_registers(HEAD + body, AT)
    S = "recomp_leaf_st_eax(g_eax); recomp_leaf_st_esp(g_esp);"
    R = "g_eax = recomp_leaf_ld_eax(); g_esp = recomp_leaf_ld_esp();"
    assert out == HEAD + [
        "    uint32_t g_eax = recomp_leaf_ld_eax(); uint32_t g_esp = recomp_leaf_ld_esp();"
        " /* registers in locals */",
        "    eax = MEM32(esp + 4);",
        f"    PUSH32(esp, 0x00011009u); {S} RECOMP_ABI_CALL(0x00011009u, sub_00011009); {R} /* call */",
        f"    esp += 4; {{ {S} return; }} /* ret */",
        f"    {S} /* registers back at the end */"]


def test_int_register_order_is_fixed():
    out = _cache_int_registers(HEAD + ["    esp = edi + ebx + ecx; /* eax */"], AT)
    assert out[3].startswith("    uint32_t g_eax = recomp_leaf_ld_eax(); uint32_t g_ecx")
    assert re.findall(r"uint32_t g_(\w+)", out[3]) == ["eax", "ecx", "ebx", "edi", "esp"]


@pytest.mark.parametrize("body", [
    ["    ebp = g_eax;"],                               # no register word
    ["    eax = 1; setjmp(x);"],
    ["    eax = 1; RECOMP_SEH_TRY();"],
    ["    eax = 1; /* leaf: register in a local */"],
])
def test_int_pass_leaves_unchanged(body):
    assert _cache_int_registers(HEAD + body, AT) == HEAD + body


def test_passes_need_a_body_boundary():
    lines = ["void f(void)", "{", "    eax = 1; fp_pop(); return;"]
    assert _cache_int_registers(lines, None) == lines
    assert _cache_x87_top(lines, None) == lines
    assert _cache_mmx_leaf_registers(lines, None, MMX_INSNS, 0x100, 0x110) == lines


# ── x87 ──

def test_x87_top_in_a_local():
    body = ["    fp_push(1.0);",
            "    PUSH32(esp, 0x1u); RECOMP_ABI_CALL(0x00011009u, sub_00011009); /* call */",
            "    RECOMP_UNIMPL(\"x\", 0x1u);",
            "    return;"]
    out = _cache_x87_top(HEAD + body, AT)
    S, R = "recomp_fp_top_st(g_fp_top);", "g_fp_top = recomp_fp_top_ld();"
    assert out == HEAD + [
        "    double *const g_fp_stack = recomp_fp_base(); int g_fp_top = recomp_fp_top_ld();"
        " /* x87 top in a local */",
        "    fp_push(1.0);",
        f"    PUSH32(esp, 0x1u); {S} RECOMP_ABI_CALL(0x00011009u, sub_00011009); {R} /* call */",
        "    RECOMP_UNIMPL(\"x\", 0x1u);",
        f"    {{ {S} return; }}",
        "    recomp_fp_top_st(g_fp_top); /* x87 top back at the end */"]


@pytest.mark.parametrize("body", [
    ["    eax = 1; return;"],
    ["    g_fp_stackx = 1;"],
    ["    fp_pop(); recomp_fxsave(eax);"],
    ["    fp_pop(); longjmp(b, 1);"],
])
def test_x87_pass_leaves_unchanged(body):
    assert _cache_x87_top(HEAD + body, AT) == HEAD + body


def test_x87_then_int_nest_their_return_wrappers(translate):
    # push ebp; mov ebp,esp; mov eax,[ebp+8]; fld dword [ebp+8]; pop ebp; ret
    c = translate("558bec8b4508d945085dc3")
    assert ("{ recomp_fp_top_st(g_fp_top); { recomp_leaf_st_eax(g_eax); "
            "recomp_leaf_st_esp(g_esp); return; } } /* ret */") in c
    assert "#undef g_fp_top" in c and "#define g_fp_top (g_recomp_cpu.r_fp_top)" in c


# ── MMX leaf ──

def _insn(addr, mnemonic, op_str="", jump_target=None):
    insn = Instruction(addr, 2, mnemonic, op_str, "90")
    insn.jump_target = jump_target
    return insn


MMX_BODY = ["    ecx = MEM32(esp + 4);", "    mm0 = MMX_MEM(ecx); /* movq */",
            "    esp += 4; return; /* ret */"]
MMX_INSNS = [_insn(0x100, "mov", "ecx, dword ptr [esp + 4]"),
             _insn(0x104, "movq", "mm0, qword ptr [ecx]"),
             _insn(0x108, "ret")]


def test_mmx_leaf_in_locals():
    out = _cache_mmx_leaf_registers(HEAD + MMX_BODY, AT, MMX_INSNS, 0x100, 0x110)
    store = "recomp_leaf_st_ecx(g_ecx); recomp_leaf_st_mm0(g_mm0);"
    assert out == HEAD + [
        "    uint32_t g_ecx = recomp_leaf_ld_ecx(); /* leaf: register in a local */",
        "    RecompMmx g_mm0 = recomp_leaf_ld_mm0(); /* leaf: register in a local */",
        "    ecx = MEM32(esp + 4);", "    mm0 = MMX_MEM(ecx); /* movq */",
        f"    esp += 4; {{ {store} return; }} /* ret */"]
    # The integer pass then leaves the function alone.
    assert _cache_int_registers(out, AT) == out


@pytest.mark.parametrize("insns", [
    MMX_INSNS[:2] + [_insn(0x106, "call", "0x2000"), MMX_INSNS[2]],
    MMX_INSNS + [_insn(0x10A, "jmp", "0x200", jump_target=0x200)],
    MMX_INSNS + [_insn(0x10A, "je", "0x10a", jump_target=None)],
    MMX_INSNS + [_insn(0x10A, "movaps", "xmm0, xmm1")],
    MMX_INSNS + [_insn(0x10A, "mov", "eax, dword ptr fs:[0]")],
    MMX_INSNS + [_insn(0x10A, "imul", "eax, ecx")],
])
def test_mmx_leaf_rejects_instructions(insns):
    assert _cache_mmx_leaf_registers(HEAD + MMX_BODY, AT, insns, 0x100, 0x110) == HEAD + MMX_BODY


def test_mmx_leaf_allows_inner_branches():
    insns = MMX_INSNS + [_insn(0x10A, "jne", "0x104", jump_target=0x104)]
    assert _cache_mmx_leaf_registers(HEAD + MMX_BODY, AT, insns, 0x100, 0x110) != HEAD + MMX_BODY


@pytest.mark.parametrize("body", [
    ["    ecx = 1; return;"],                                     # no mm register
    ["    mm0 = mm1;"],                                           # no return
    ["    mm0 = mm1; sub_00012000(); return;"],
    ["    mm0 = mm1; RECOMP_ICALL(eax); return;"],
])
def test_mmx_leaf_line_rules(body):
    assert _cache_mmx_leaf_registers(HEAD + body, AT, MMX_INSNS, 0x100, 0x110) == HEAD + body


# ── switches ──

@pytest.mark.parametrize("switch, mark", [
    ("RECOMP_REG_LOCALS", "registers in locals"),
    ("RECOMP_X87_LOCALS", "x87 top in a local"),
])
def test_switch_turns_a_pass_off(translate, monkeypatch, switch, mark):
    code = "558bec8b4508d945085dc3"
    assert mark in translate(code)
    monkeypatch.setenv(switch, "0")
    assert mark not in translate(code)


def test_leaf_switch(translate, monkeypatch):
    # mov esi,[esp+4]; movq mm0,[esi]; paddb mm0,mm0; movq [esi],mm0; ret
    code = "8b7424040f6f060ffcc00f7f06c3"
    assert "leaf: register in a local" in translate(code)
    monkeypatch.setenv("RECOMP_LEAF_LOCALS", "0")
    c = translate(code)
    assert "leaf: register in a local" not in c
    assert "registers in locals" in c
