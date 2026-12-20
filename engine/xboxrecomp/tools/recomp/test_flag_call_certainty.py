# SPDX-License-Identifier: MIT
"""Flags handed across calls only where it is certain; the old reading everywhere else.

Each case is x86 code, lifted, compiled with the runtime header and run against a model of what
the x86 code computes (review of the call hand-over, 2026-12-20):

- a callee whose ret has no flag state, or one that keeps the caller's flags (`nop; ret`), must
  leave the caller's own compare (the old lift was right there), never a stale hand-over;
- a callee that hands CF over computes it (`add eax, 1; ret` before a `jb`);
- a hand-over by falling into the next body after a join declares what it uses;
- a callee that leaves by a tail jump hands over from the body that returns;
- a jcc that leaves for an entry reading the flags hands them over (`je Alias`);
- every flag read after the call counts (`setz dl; jb`), and a leading adc reads the carry in;
- a cycle no path enters (`L: je L`) is not lifted;
- `adc ax, -1` carries at bit 16, not bit 32.
"""
import os
import shutil
import subprocess
import tempfile

from tools.recomp import config
from tools.recomp.translator import FunctionTranslator

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HEADER_DIR = os.path.join(ROOT, "templates", "runtime")
BASE = 0x10000


def _rel(op, at, target):
    return bytes([op]) + ((target - (at + 5)) & 0xFFFFFFFF).to_bytes(4, "little")


def _lift(funcs, manual=(), leaf=False):
    """funcs: {offset: bytes}. Returns (translator, {start: C body})."""
    size = max(o + len(b) for o, b in funcs.items()) + 0x10
    img = bytearray(b"\xcc" * size)
    for o, b in funcs.items():
        img[o:o + len(b)] = b
    config._install([config.Section(".text", BASE, size, 0, size, True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin="flag-call-certainty")
    db = {BASE + o: {"start": hex(BASE + o), "end": BASE + o + len(b), "_addr": BASE + o,
                     "size": len(b), "name": f"sub_{BASE + o:08X}"}
          for o, b in funcs.items()}
    t = FunctionTranslator(bytes(img), db)
    t.lifter.manual_functions = set(manual)
    saved = {k: os.environ.get(k) for k in ("RECOMP_LEAF_LOCALS", "RECOMP_REG_LOCALS")}
    if leaf:
        os.environ.pop("RECOMP_LEAF_LOCALS", None)
        os.environ.pop("RECOMP_REG_LOCALS", None)
    else:
        os.environ.update(RECOMP_LEAF_LOCALS="0", RECOMP_REG_LOCALS="0")
    try:
        bodies = {s: t.translate_function(s, db[s]) for s in sorted(db) if s not in manual}
    finally:
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
    return t, bodies


def _run(bodies, calls, extra_c=""):
    """calls: [(start, eax, ecx, edx[, esp])]. Returns [(eax, ecx)] or None without a compiler."""
    cc = shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
    if not cc:
        print("skipped: no C compiler")
        return None
    src = ["#include \"recomp_types.h\"", "#include <stdio.h>",
           "RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_seh_ebp;",
           "RECOMP_TLS int g_call_zf, g_call_cf, g_call_sf, g_call_of, g_call_pf;",
           "RECOMP_TLS uint32_t g_call_sp, g_call_in_sp;",
           "volatile int g_gil_contended; void recomp_preempt(void) {}",
           "void recomp_unimpl(const char *t, uint32_t va) { (void)t; fprintf(stderr, \"unimpl %08x\\n\", va); }",
           "static uint8_t mem[0x2000]; ptrdiff_t g_xbox_mem_offset;", extra_c]
    src += [f"void sub_{s:08X}(void);" for s in sorted(bodies)]
    src += list(bodies.values())
    src.append("static void run(void (*fn)(void), uint32_t a, uint32_t c, uint32_t d, uint32_t sp) {"
               " g_eax = a; g_ecx = c; g_edx = d;"
               " g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)mem; g_esp = sp; fn();"
               " printf(\"%u %u\\n\", g_eax, g_ecx); }")
    src.append("int main(void) {")
    for s, a, c, d, *sp in calls:
        src.append(f" run(sub_{s:08X}, {a}u, {c}u, {d}u, {sp[0] if sp else 0x1F00}u);")
    src.append(" return 0; }")
    with tempfile.TemporaryDirectory() as tmp:
        c_path, exe = os.path.join(tmp, "t.c"), os.path.join(tmp, "t")
        with open(c_path, "w") as fh:
            fh.write("\n".join(src))
        r = subprocess.run([cc, "-O1", "-w", "-DRECOMP_GENERATED_CODE", "-I", HEADER_DIR,
                            c_path, "-o", exe], capture_output=True, text=True)
        assert r.returncode == 0, r.stderr[-3000:]
        r = subprocess.run([exe], check=True, capture_output=True, text=True)
    _run.stderr = r.stderr
    out = r.stdout.split()
    return [(int(out[i]), int(out[i + 1])) for i in range(0, len(out), 2)]


# cmp eax,1; call F; je t; xor eax,eax; ret; t: mov eax,1; ret
def _caller_cmp1(at_f):
    return (bytes.fromhex("83f801") + _rel(0xE8, BASE + 3, at_f)
            + bytes.fromhex("7403" "31c0" "c3" "b801000000" "c3"))


def test_flag_preserving_callee_keeps_the_callers_compare():
    # F = nop; ret: x86 leaves the caller's ZF. F does not set its flags, so it
    # hands nothing over (a warning) and the caller keeps its own compare.
    t, bodies = _lift({0: _caller_cmp1(BASE + 0x40), 0x40: bytes.fromhex("90c3")})
    assert all("if (_flags" not in b for b in bodies.values()), bodies
    assert "g_call" not in bodies[BASE], bodies[BASE]
    assert any("does not set all its flags itself" in w for w in t.flag_join_warnings), t.flag_join_warnings
    got = _run(bodies, [(BASE, a, 0, 0) for a in (0, 1, 2)])
    if got is not None:
        assert [e for e, _ in got] == [0, 1, 0], got


def test_stale_handover_is_never_read():
    # A: call G (G = cmp eax,5; ret; its flags are read after another call)
    # then cmp eax,1; call F; je. F = nop; ret writes nothing: the je must read
    # A's compare, not what G handed over at the same stack depth.
    g, f, x = BASE + 0x40, BASE + 0x50, BASE + 0x60
    a = (_rel(0xE8, BASE, g) + bytes.fromhex("83f801") + _rel(0xE8, BASE + 8, f)
         + bytes.fromhex("7403" "31c0" "c3" "b801000000" "c3"))
    # X: call G; je u; xor eax,eax; ret; u: mov eax,2; ret  (makes G an exporter)
    xb = _rel(0xE8, x, g) + bytes.fromhex("7403" "31c0" "c3" "b802000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("83f805c3"), 0x50: bytes.fromhex("90c3"),
                       0x60: xb})
    got = _run(bodies, [(BASE, v, 0, 0) for v in (1, 5)] + [(x, v, 0, 0) for v in (4, 5)])
    if got is not None:
        assert [e for e, _ in got] == [1, 0, 0, 2], got


def test_replaced_callee_keeps_the_callers_compare_and_warns():
    t, bodies = _lift({0: _caller_cmp1(BASE + 0x40), 0x40: bytes.fromhex("90c3")},
                      manual={BASE + 0x40})
    assert "g_call" not in bodies[BASE], bodies[BASE]
    assert any("a replaced or wrapped function" in w for w in t.flag_join_warnings), t.flag_join_warnings


def test_carry_handed_over_compiles_and_runs():
    # call F; jb t; xor eax,eax; ret; t: mov eax,1; ret | F: add eax,1; ret
    f = BASE + 0x40
    a = _rel(0xE8, BASE, f) + bytes.fromhex("7203" "31c0" "c3" "b801000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("83c001c3")})
    assert "g_call_cf = (" in bodies[f], bodies[f]
    got = _run(bodies, [(BASE, v, 0, 0) for v in (0, 5, 0xFFFFFFFF)])
    if got is not None:
        assert [e for e, _ in got] == [0, 0, 1], got


# G: push edx; je t; xor eax,eax; pop edx; ret; t: mov eax,1; pop edx; ret
G_READS_ZF = bytes.fromhex("52" "7404" "31c0" "5a" "c3" "b801000000" "5a" "c3")


def test_fall_through_after_a_join_hands_over_and_compiles():
    # F: test eax,eax; je L; dec ecx; jmp M; L: cmp edx,2; M: nop; (falls into G)
    f = bytes.fromhex("85c0" "7403" "49" "eb03" "83fa02" "90")
    t, bodies = _lift({0: f, len(f): G_READS_ZF})
    assert all("if (_flags" not in b for b in bodies.values()), bodies
    cases = [(0, 0, 2), (0, 0, 3), (1, 1, 0), (1, 2, 0)]
    got = _run(bodies, [(BASE, a, c, d) for a, c, d in cases])
    if got is not None:
        want = [int(d == 2) if a == 0 else int(c - 1 == 0) for a, c, d in cases]
        assert [e for e, _ in got] == want, got


def test_tail_jump_hands_nothing_over_and_warns():
    # A: call F; je t; ... | F: jmp G | G: cmp eax,3; ret -- F leaves its body,
    # so its flags are not certain: no hand-over, a warning, the old reading.
    f, g = BASE + 0x40, BASE + 0x50
    a = _rel(0xE8, BASE, f) + bytes.fromhex("7403" "31c0" "c3" "b801000000" "c3")
    t, bodies = _lift({0: a, 0x40: _rel(0xE9, f, g), 0x50: bytes.fromhex("83f803c3")})
    assert "g_call" not in bodies[BASE] and "g_call" not in bodies[g], bodies
    assert any("does not set all its flags itself" in w for w in t.flag_join_warnings), t.flag_join_warnings


def test_tail_jump_out_of_the_lift_warns():
    f = BASE + 0x40
    a = _rel(0xE8, BASE, f) + bytes.fromhex("7403" "31c0" "c3" "b801000000" "c3")
    t, _ = _lift({0: a, 0x40: _rel(0xE9, f, 0x30000)})
    assert any("does not set all its flags itself" in w for w in t.flag_join_warnings), t.flag_join_warnings


def test_jcc_into_an_entry_hands_over():
    # A: cmp eax,4; je E; xor eax,eax; ret | B: cmp eax,6; call E; ret | E reads ZF
    e, b = BASE + 0x40, BASE + 0x20
    a = bytes.fromhex("83f804") + bytes([0x0F, 0x84]) + ((e - (BASE + 9)) & 0xFFFFFFFF).to_bytes(
        4, "little") + bytes.fromhex("31c0" "c3")
    bb = bytes.fromhex("83f806") + _rel(0xE8, b + 3, e) + bytes.fromhex("c3")
    t, bodies = _lift({0: a, 0x20: bb, 0x40: G_READS_ZF})
    assert all("if (_flags" not in x for x in bodies.values()), bodies
    got = _run(bodies, [(BASE, v, 0, 0) for v in (3, 4)] + [(b, v, 0, 0) for v in (5, 6)])
    if got is not None:
        assert [x for x, _ in got] == [0, 1, 0, 1], got


def test_every_read_after_the_call_counts():
    # call F; setz dl; jb t; movzx eax,dl; ret; t: movzx eax,dl; add eax,10; ret
    # F: cmp eax,5; ret
    f = BASE + 0x40
    a = (_rel(0xE8, BASE, f) + bytes.fromhex("0f94c2" "7204" "0fb6c2" "c3"
                                             "0fb6c2" "83c00a" "c3"))
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("83f805c3")})
    assert "g_call_zf = (" in bodies[f] and "g_call_cf = (" in bodies[f], bodies[f]
    got = _run(bodies, [(BASE, v, 0, 0) for v in (4, 5, 6)])
    if got is not None:
        assert [x for x, _ in got] == [10, 1, 0], got


def test_leading_adc_reads_the_carry_in():
    # B: cmp eax,ecx; call E; ret | E: adc eax,0; ret
    e = BASE + 0x40
    b = bytes.fromhex("39c8") + _rel(0xE8, BASE + 2, e) + bytes.fromhex("c3")
    t, bodies = _lift({0: b, 0x40: bytes.fromhex("83d000c3")})
    got = _run(bodies, [(BASE, a, 5, 0) for a in (4, 5, 6)])
    if got is not None:
        assert [x for x, _ in got] == [5, 5, 6], got


def test_cycle_no_path_enters_is_not_lifted():
    # jmp R; L: je L; R: ret
    t, bodies = _lift({0: bytes.fromhex("eb02" "74fe" "c3")})
    code = bodies[BASE]
    assert "if (_flags" not in code and "loc_00010002" not in code, code
    assert "no path enters" in code, code


def test_16bit_adc_carries_at_bit_16():
    # cmp ecx,edx; adc ax,-1; setb cl; ret       (cl = CF of the 16-bit add)
    # cmp ecx,edx; adc ax,-1; jo t; xor ecx,ecx; ret; t: mov ecx,1; ret
    f1 = bytes.fromhex("39d1" "6683d0ff" "0f92c1" "c3")
    f2 = bytes.fromhex("39d1" "6683d0ff" "7003" "31c9" "c3" "b901000000" "c3")
    t, bodies = _lift({0: f1, 0x20: f2})
    cases = [(0x0000, 1, 2), (0x0000, 2, 1), (0x0001, 2, 1), (0x8000, 2, 1), (0x8000, 1, 2),
             (0x12340000, 2, 1)]
    calls = [(BASE, a, c, d) for a, c, d in cases] + [(BASE + 0x20, a, c, d) for a, c, d in cases]
    got = _run(bodies, calls)
    if got is None:
        return
    want = []
    for a, c, d in cases:
        cf = int(c < d)
        dd, t16 = a & 0xFFFF, (a & 0xFFFF) + 0xFFFF + cf
        res = t16 & 0xFFFF
        want.append(((a & 0xFFFF0000) | res, (c & ~0xFF) | ((t16 >> 16) & 1)))
    for a, c, d in cases:
        cf = int(c < d)
        dd, res = a & 0xFFFF, ((a & 0xFFFF) + 0xFFFF + cf) & 0xFFFF
        of = ((~(dd ^ 0xFFFF)) & (dd ^ res)) >> 15 & 1
        want.append(((a & 0xFFFF0000) | res, of))
    assert got == want, (got, want)


def test_callee_ending_on_a_shift_hands_nothing_over_and_warns():
    # A: call F; jo t; xor ecx,ecx; ret; t: mov ecx,1; ret | F: shl eax,1; ret
    # A shift is not a setter of every flag: no hand-over, a warning; it compiles.
    f = BASE + 0x40
    a = _rel(0xE8, BASE, f) + bytes.fromhex("7003" "31c9" "c3" "b901000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("d1e0c3")})
    assert any("does not set all its flags itself" in w for w in t.flag_join_warnings), t.flag_join_warnings
    assert _run(bodies, [(BASE, 1, 7, 0)]) in (None, [(2, 0)])


def test_callers_reading_different_flags_compile_and_run():
    # B1: add eax,1; call F; je t; xor eax,eax; ret; t: mov eax,1; ret
    # B2: call F; jb t; xor eax,eax; ret; t: mov eax,1; ret     F: cmp eax,5; ret
    f, b2 = BASE + 0x40, BASE + 0x20
    b1 = bytes.fromhex("83c001") + _rel(0xE8, BASE + 3, f) + bytes.fromhex(
        "7403" "31c0" "c3" "b801000000" "c3")
    bb2 = _rel(0xE8, b2, f) + bytes.fromhex("7203" "31c0" "c3" "b801000000" "c3")
    t, bodies = _lift({0: b1, 0x20: bb2, 0x40: bytes.fromhex("83f805c3")})
    got = _run(bodies, [(BASE, v, 0, 0) for v in (4, 5, 6)] + [(b2, v, 0, 0) for v in (4, 5, 6)])
    if got is not None:
        assert [x for x, _ in got] == [1, 0, 0, 1, 0, 0], got


def test_entry_never_takes_a_return_hand_over():
    # G (cmp eax,5; ret) hands ZF to X (call G; je); E (reads ZF) is called by
    # B (cmp eax,1; call E). G run at esp S leaves g_call_sp = S+4; E entered at
    # S+4 with no hand-over for it must not read G's flags.
    g, x, e, b = BASE + 0x40, BASE + 0x60, BASE + 0x80, BASE
    xb = _rel(0xE8, x, g) + bytes.fromhex("7403" "31c0" "c3" "b802000000" "c3")
    bb = bytes.fromhex("83f801") + _rel(0xE8, b + 3, e) + bytes.fromhex("c3")
    t, bodies = _lift({0: bb, 0x40: bytes.fromhex("83f805c3"), 0x60: xb, 0x80: G_READS_ZF})
    assert "g_call_in_sp == esp" in bodies[e], bodies[e]
    got = _run(bodies, [(g, 5, 0, 0, 0x1F00), (e, 9, 0, 0, 0x1F04)])
    if got is not None:
        assert got[1][0] == 0, got


def test_preserving_call_keeps_flags_read_behind_a_jump():
    # A: cmp eax,1; call F; jmp L; L: jb t; xor eax,eax; ret; t: mov eax,1; ret
    # X: call F; je u; ...  (makes F a ZF exporter)       F: nop; ret
    f, x = BASE + 0x40, BASE + 0x60
    a = (bytes.fromhex("83f801") + _rel(0xE8, BASE + 3, f)
         + bytes.fromhex("eb00" "7203" "31c0" "c3" "b801000000" "c3"))
    xb = _rel(0xE8, x, f) + bytes.fromhex("7403" "31c0" "c3" "b802000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("90c3"), 0x60: xb})
    assert "if (_flags" not in bodies[BASE], bodies[BASE]
    got = _run(bodies, [(BASE, v, 0, 0) for v in (0, 1, 2)])
    if got is not None:
        assert [x for x, _ in got] == [1, 0, 0], got


# G: push edx; jo t; xor eax,eax; pop edx; ret; t: mov eax,1; pop edx; ret
G_READS_OF = bytes.fromhex("52" "7004" "31c0" "5a" "c3" "b801000000" "5a" "c3")


def test_fall_through_join_of_add_and_sub_hands_over_overflow():
    # F: test eax,eax; je L; add ecx,1; jmp M; L: sub ecx,1; M: nop; (into G)
    f = bytes.fromhex("85c0" "7405" "83c101" "eb03" "83e901" "90")
    t, bodies = _lift({0: f, len(f): G_READS_OF})
    assert all("if (_flags" not in b for b in bodies.values()), bodies
    assert not any("no source" in w for w in t.flag_join_warnings), t.flag_join_warnings
    cases = [(1, 0x7FFFFFFF), (1, 5), (0, 0x80000000), (0, 5)]
    got = _run(bodies, [(BASE, a, c, 0) for a, c in cases])
    if got is not None:
        assert [x for x, _ in got] == [1, 0, 1, 0], got


def test_jecxz_into_an_entry_warns():
    # A: jecxz E; ret | B: cmp eax,1; call E; ret | E reads ZF
    e, b = BASE + 0x40, BASE + 0x20
    a = bytes([0xE3, (e - (BASE + 2)) & 0xFF]) + b"\xc3"
    bb = bytes.fromhex("83f801") + _rel(0xE8, b + 3, e) + bytes.fromhex("c3")
    t, _ = _lift({0: a, 0x20: bb, 0x40: G_READS_ZF})
    assert any("jecxz enters" in w for w in t.flag_join_warnings), t.flag_join_warnings


def test_flag_preserving_tail_target_warns():
    # A: call F; je .. | F: cmp eax,3; jmp G | G: nop; ret -- F leaves its
    # body: nothing is handed over, a warning, never a stale value.
    f, g = BASE + 0x40, BASE + 0x50
    a = _rel(0xE8, BASE, f) + bytes.fromhex("7403" "31c0" "c3" "b801000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("83f803") + _rel(0xE9, f + 3, g),
                       0x50: bytes.fromhex("90c3")})
    assert any("does not set all its flags itself" in w for w in t.flag_join_warnings), t.flag_join_warnings


def test_second_caller_without_a_read_compiles():
    # X: call F; je u ... (makes F an exporter) | B: add eax,1; call F; ret
    f, x = BASE + 0x40, BASE + 0x60
    b = bytes.fromhex("83c001") + _rel(0xE8, BASE + 3, f) + b"\xc3"
    xb = _rel(0xE8, x, f) + bytes.fromhex("7403" "31c0" "c3" "b802000000" "c3")
    t, bodies = _lift({0: b, 0x40: bytes.fromhex("83f805c3"), 0x60: xb})
    got = _run(bodies, [(BASE, 4, 0, 0), (x, 5, 0, 0)])
    if got is not None:
        assert [e for e, _ in got] == [5, 2], got


def test_untaken_branch_leaves_no_entry_hand_over():
    # A: cmp eax,5; jne E; ret | E reads ZF (B: cmp eax,1; call E makes it an
    # entry). A with eax=5 does not branch; E then entered at the same esp with
    # no hand-over must not read A's ZF=1.
    e, b = BASE + 0x40, BASE + 0x20
    a = bytes.fromhex("83f805") + bytes([0x0F, 0x85]) + ((e - (BASE + 9)) & 0xFFFFFFFF).to_bytes(
        4, "little") + b"\xc3"
    bb = bytes.fromhex("83f801") + _rel(0xE8, b + 3, e) + bytes.fromhex("c3")
    t, bodies = _lift({0: a, 0x20: bb, 0x40: G_READS_ZF})
    got = _run(bodies, [(BASE, 5, 0, 0, 0x1F00), (e, 9, 0, 0, 0x1F00)])
    if got is not None:
        assert got[1][0] == 0, got


def test_taken_branch_hands_the_next_entry_the_callees_carry():
    # A: cmp eax,0; call F; je E; mov eax,7; ret | F: add eax,1; ret
    # E: push edx; jb t; xor eax,eax; pop edx; ret; t: mov eax,1; pop edx; ret
    f, e = BASE + 0x40, BASE + 0x60
    a = (bytes.fromhex("83f800") + _rel(0xE8, BASE + 3, f) + bytes([0x0F, 0x84])
         + ((e - (BASE + 14)) & 0xFFFFFFFF).to_bytes(4, "little") + bytes.fromhex("b807000000c3"))
    eb = bytes.fromhex("52" "7204" "31c0" "5a" "c3" "b801000000" "5a" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("83c001c3"), 0x60: eb})
    got = _run(bodies, [(BASE, 0xFFFFFFFF, 0, 0), (BASE, 5, 0, 0)])
    if got is not None:
        assert [x for x, _ in got] == [1, 7], got


def test_preserving_call_after_a_join_keeps_overflow():
    # test eax,eax; je L; add ecx,1; jmp M; L: sub ecx,1; M: call F; jo t;
    # xor eax,eax; ret; t: mov eax,1; ret | F: nop; ret
    f = BASE + 0x40
    head = bytes.fromhex("85c0" "7405" "83c101" "eb03" "83e901")
    a = head + _rel(0xE8, BASE + len(head), f) + bytes.fromhex(
        "7003" "31c0" "c3" "b801000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("90c3")})
    assert "if (_flags" not in bodies[BASE], bodies[BASE]
    cases = [(1, 0x7FFFFFFF), (1, 5), (0, 0x80000000), (0, 5)]
    got = _run(bodies, [(BASE, a_, c, 0) for a_, c in cases])
    if got is not None:
        assert [x for x, _ in got] == [1, 0, 1, 0], got


def test_read_after_an_sse_move_counts():
    # cmp eax,1; call F; movss xmm0,xmm0; jmp L; L: je t; xor eax,eax; ret;
    # t: mov eax,1; ret | F: cmp eax,5; ret
    f = BASE + 0x40
    a = (bytes.fromhex("83f801") + _rel(0xE8, BASE + 3, f)
         + bytes.fromhex("f30f10c0" "eb00" "7403" "31c0" "c3" "b801000000" "c3"))
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("83f805c3")})
    assert "g_call_zf = (" in bodies[f], bodies[f]
    got = _run(bodies, [(BASE, v, 0, 0) for v in (1, 5)])
    if got is not None:
        assert [x for x, _ in got] == [0, 1], got


def test_callee_ending_on_inc_keeps_the_callers_carry():
    # cmp eax,5; call F; jb t; xor eax,eax; ret; t: mov eax,1; ret | F: inc edx; ret
    # inc keeps CF: F is not a full setter, so nothing is handed over (a
    # warning) and the caller's carry stands, as on x86.
    f = BASE + 0x40
    a = bytes.fromhex("83f805") + _rel(0xE8, BASE + 3, f) + bytes.fromhex(
        "7203" "31c0" "c3" "b801000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("42c3")})
    assert any("does not set all its flags itself" in w for w in t.flag_join_warnings), t.flag_join_warnings
    got = _run(bodies, [(BASE, v, 0, 0) for v in (4, 5)])
    if got is not None:
        assert [x for x, _ in got] == [1, 0], got


def test_certain_hand_over_logs_nothing_with_registers_in_locals():
    # The CRT shape with the register pass on (as in the game): the hand-over
    # is found every time, so the run logs no missing one. The register pass
    # puts spills around the log call; an unbraced `if` logged every time.
    f, x = BASE + 0x40, BASE + 0x60
    a = _rel(0xE8, BASE, f) + bytes.fromhex("7403" "31c0" "c3" "b801000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("83f805c3")}, leaf=True)
    got = _run(bodies, [(BASE, v, 0, 0) for v in (4, 5)])
    if got is not None:
        assert [e for e, _ in got] == [0, 1], got
        assert "unimpl" not in _run.stderr, _run.stderr


def test_carry_read_after_inc_counts():
    # cmp eax,0; call F; inc ecx; jb t; xor eax,eax; ret; t: mov eax,1; ret
    # F: add eax,1; ret -- inc keeps CF, so the jb reads F's carry.
    f = BASE + 0x40
    a = bytes.fromhex("83f800") + _rel(0xE8, BASE + 3, f) + bytes.fromhex(
        "41" "7203" "31c0" "c3" "b801000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("83c001c3")})
    got = _run(bodies, [(BASE, v, 0, 0) for v in (0xFFFFFFFF, 5)])
    if got is not None:
        assert [x for x, _ in got] == [1, 0], got


def test_entry_reading_the_carry_after_inc():
    # B: cmp eax,ecx; call E; ret | E: inc ecx; adc eax,-1; ret
    e = BASE + 0x40
    b = bytes.fromhex("39c8") + _rel(0xE8, BASE + 2, e) + b"\xc3"
    t, bodies = _lift({0: b, 0x40: bytes.fromhex("41" "83d0ff" "c3")})
    got = _run(bodies, [(BASE, a, 5, 0) for a in (4, 5, 9)])
    if got is not None:
        assert [x for x, _ in got] == [(a + 0xFFFFFFFF + int(a < 5)) & 0xFFFFFFFF
                                       for a in (4, 5, 9)], got


def test_call_at_the_end_of_a_split_body_hands_the_callee_flags_on():
    # A: cmp eax,1; call F; (falls into E) | E reads ZF | F: cmp eax,5; ret
    f = BASE + 0x40
    a = bytes.fromhex("83f801") + _rel(0xE8, BASE + 3, f)
    t, bodies = _lift({0: a, len(a): G_READS_ZF, 0x40: bytes.fromhex("83f805c3")})
    got = _run(bodies, [(BASE, v, 0, 0) for v in (1, 5)])
    if got is not None:
        assert [x for x, _ in got] == [0, 1], got


def test_16bit_neg_is_not_a_certain_setter():
    # call F; jo .. | F: neg ax; ret -- the lifter's 16-bit OF is not exact
    f = BASE + 0x40
    a = _rel(0xE8, BASE, f) + bytes.fromhex("7003" "31c9" "c3" "b901000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("66f7d8c3")})
    assert "g_call" not in bodies[f], bodies[f]
    assert any("does not set all its flags" in w for w in t.flag_join_warnings)


def test_int3_path_is_followed_by_certification():
    # F: jecxz L; cmp eax,0; ret; L: int3; inc edx; ret -- the lift steps over
    # int3, so L's ret returns inc's flags (no CF): F is not certain.
    f = BASE + 0x40
    a = _rel(0xE8, BASE, f) + bytes.fromhex("7203" "31c0" "c3" "b801000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("e304" "83f800" "c3" "cc" "42" "c3")})
    assert "g_call" not in bodies[f], bodies[f]
    assert any("does not set all its flags" in w for w in t.flag_join_warnings)


def test_export_needing_an_untracked_carry_writes_nothing():
    # A function that does not track _cf (code the plan did not see) cannot
    # hand over CF from an add: no export (a warning), never an undeclared _cf.
    from tools.recomp.lifter import _call_flag_export
    t, _ = _lift({0: bytes.fromhex("83c001c3")})
    insn = t.disasm.disassemble_function(bytes.fromhex("83c001c3"), BASE, BASE + 4)[0]
    t.lifter.needs_cf = False
    t.lifter.handoff_misses = []
    stmt = _call_flag_export(t.lifter, insn, "add", list(insn.operands), "ZC",
                             "test", "esp")
    assert stmt is None, stmt
    assert t.lifter.handoff_misses, t.lifter.handoff_misses


def test_only_calls_whose_flags_may_be_read_load_them():
    # A: call F; je .. (reads) | B: call F; add esp,4; ret (sets them first)
    f, b = BASE + 0x40, BASE + 0x20
    a = _rel(0xE8, BASE, f) + bytes.fromhex("7403" "31c0" "c3" "b801000000" "c3")
    bb = _rel(0xE8, b, f) + bytes.fromhex("83c404" "c3")
    t, bodies = _lift({0: a, 0x20: bb, 0x40: bytes.fromhex("83f805c3")})
    assert "g_call_zf" in bodies[BASE], bodies[BASE]
    assert "g_call" not in bodies[b], bodies[b]


def test_neg_is_not_a_certain_setter():
    # cmp ecx,0; call F; jge .. | F: neg eax; ret -- the lifter's OF after neg
    # is not exact (0x80000000), so nothing is handed over (a warning).
    f = BASE + 0x40
    a = bytes.fromhex("83f900") + _rel(0xE8, BASE + 3, f) + bytes.fromhex(
        "7d03" "31c9" "c3" "b901000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("f7d8c3")})
    assert "g_call" not in bodies[f], bodies[f]
    assert any("does not set all its flags" in w for w in t.flag_join_warnings)


def test_int_2d_path_is_followed_by_certification():
    # F: jecxz L; cmp eax,0; ret; L: int 0x2d; int3; inc edx; ret
    f = BASE + 0x40
    a = _rel(0xE8, BASE, f) + bytes.fromhex("7203" "31c0" "c3" "b801000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("e304" "83f800" "c3" "cd2d" "cc" "42" "c3")})
    assert "g_call" not in bodies[f], bodies[f]
    assert any("does not set all its flags" in w for w in t.flag_join_warnings)


def test_call_into_an_entry_that_also_hands_back_clears_the_return_slot():
    # A: cmp eax,1; call F; je t ... | F: adc eax,0; cmp eax,3; ret (reads CF
    # on entry, hands all flags back): the call writes g_call_in_sp and clears
    # g_call_sp, so an earlier call's hand-back can never answer it.
    f = BASE + 0x40
    a = bytes.fromhex("83f801") + _rel(0xE8, BASE + 3, f) + bytes.fromhex(
        "7403" "31c0" "c3" "b801000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("83d000" "83f803" "c3")})
    before = bodies[BASE].split("RECOMP_ABI_CALL(0x00010040u")[0].split("sub_00010040")[0]
    assert "g_call_in_sp = esp - 4;" in before and "g_call_sp = 0;" in before, bodies[BASE]
    got = _run(bodies, [(BASE, v, 0, 0) for v in (0, 2, 3)])
    if got is not None:
        # eax + CF(eax < 1) == 3 ?
        assert [x for x, _ in got] == [int(v + (v < 1) == 3) for v in (0, 2, 3)], got


def test_sse_compares_are_not_certain_setters():
    # F: ucomiss xmm0,xmm1; adc eax,0; ret  /  F: ucomisd xmm0,xmm1; ret
    f = BASE + 0x40
    a = bytes.fromhex("83f801") + _rel(0xE8, BASE + 3, f) + bytes.fromhex(
        "7403" "31c0" "c3" "b801000000" "c3")
    for body in ("0f2ec1" "83d000" "c3", "660f2ec1" "c3"):
        t, bodies = _lift({0: a, 0x40: bytes.fromhex(body)})
        assert "g_call" not in bodies[f], (body, bodies[f])
        assert any("does not set all its flags" in w for w in t.flag_join_warnings), body


def test_stale_carry_behind_a_final_test_is_not_certain():
    # F: ucomiss xmm0,xmm1; adc eax,0; test eax,eax; ret -- the lifted adc
    # reads a carry ucomiss never wrote: F hands nothing back (a warning).
    f = BASE + 0x40
    a = bytes.fromhex("83f801") + _rel(0xE8, BASE + 3, f) + bytes.fromhex(
        "7403" "31c0" "c3" "b801000000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("0f2ec1" "83d000" "85c0" "c3")})
    assert "g_call" not in bodies[f], bodies[f]
    assert any("does not set all its flags" in w for w in t.flag_join_warnings)


def test_a_caller_with_inexact_flags_hands_nothing_to_an_entry():
    # A: cmp eax,1; <inexact>; call E | E: jb/je ... -- with ucomiss+inc,
    # ucomisd, or mov ah,0+sahf in A, no flags are handed to E (warned).
    e = BASE + 0x40
    entry = bytes.fromhex("7203" "31c0" "c3" "b801000000" "c3")
    for mid in ("0f2ec1" "42", "660f2ec1", "b400" "9e"):
        pre = bytes.fromhex("83f801" + mid)
        a = pre + _rel(0xE8, BASE + len(pre), e) + b"\xc3"
        t, bodies = _lift({0: a, 0x40: entry})
        assert "g_call_in_sp = esp" not in bodies[BASE], (mid, bodies[BASE])
        assert any("no source for" in w for w in t.flag_join_warnings), (mid, t.flag_join_warnings)


def test_neg_and_variable_shifts_hand_nothing_to_an_entry():
    # A: <neg ax | cmp eax,1; shl eax,cl>; call E | E: jl/je ... -- neg's OF
    # and a shift by a count that may be 0 are not exact: nothing handed (warned).
    e = BASE + 0x40
    for mid, entry in (("66f7d8", "7c03"), ("83f801" "d3e0", "7403")):
        pre = bytes.fromhex(mid)
        a = pre + _rel(0xE8, BASE + len(pre), e) + b"\xc3"
        t, bodies = _lift({0: a, 0x40: bytes.fromhex(entry + "31c0" "c3" "b801000000" "c3")})
        assert "g_call_in_sp = esp" not in bodies[BASE], (mid, bodies[BASE])
        assert any("no source for" in w for w in t.flag_join_warnings), (mid, t.flag_join_warnings)


def test_a_caller_with_inexact_flags_loads_no_hand_back():
    # A: cmp eax,1; call F; ucomiss xmm0,xmm1; adc eax,0; ret | F: test eax,eax; ret
    f = BASE + 0x40
    a = bytes.fromhex("83f801") + _rel(0xE8, BASE + 3, f) + bytes.fromhex("0f2ec1" "83d000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("85c0c3")})
    assert "g_call_zf" not in bodies[BASE], bodies[BASE]
    # with a read of F's flags too (jb before ucomiss): kept, and warned
    a = bytes.fromhex("83f801") + _rel(0xE8, BASE + 3, f) + bytes.fromhex(
        "7204" "0f2ec1" "83d000" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("85c0c3")})
    assert "g_call_zf" not in bodies[BASE], bodies[BASE]
    assert any("does not model" in w for w in t.flag_join_warnings), t.flag_join_warnings


def test_an_entry_with_inexact_flags_takes_none():
    # A: cmp eax,1; call E | E: jb t; ucomiss xmm0,xmm1; ... -- E is no flag_in.
    e = BASE + 0x40
    a = bytes.fromhex("83f801") + _rel(0xE8, BASE + 3, e) + b"\xc3"
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("7203" "0f2ec1" "c3" "b801000000" "c3")})
    assert "g_call_in_sp" not in bodies[BASE], bodies[BASE]
    assert any("no code in the lift hands over" in w for w in t.flag_join_warnings), t.flag_join_warnings


def test_unsure_writers_anywhere_block_entry_hand_overs():
    # A join after a zero-count shift; ror's stale carry: nothing to E (warned)
    e = BASE + 0x40
    entry = bytes.fromhex("7403" "31c0" "c3" "b801000000" "c3")
    # A: test edx,edx; je L; cmp eax,1; shl eax,cl; jmp M; L: xor eax,eax; M: call E; ret
    a = bytes.fromhex("85d2" "7407" "83f801" "d3e0" "eb02" "31c0")
    a += _rel(0xE8, BASE + len(a), e) + b"\xc3"
    for body in (a, bytes.fromhex("83f801" "d1cb" "42") + _rel(0xE8, BASE + 6, e) + b"\xc3"):
        t, bodies = _lift({0: body, 0x40: entry})
        assert "g_call_in_sp = esp" not in bodies[BASE], bodies[BASE]
        assert any("no source for" in w for w in t.flag_join_warnings), t.flag_join_warnings


def test_ror_in_the_caller_blocks_the_hand_back():
    # A: cmp eax,1; call F; jb t; ror ebx,1; adc eax,0 ... | F: test eax,eax; ret
    f = BASE + 0x40
    a = bytes.fromhex("83f801") + _rel(0xE8, BASE + 3, f) + bytes.fromhex(
        "7206" "d1cb" "83d000" "c3" "c3")
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("85c0c3")})
    assert "g_call_zf" not in bodies[BASE], bodies[BASE]
    assert any("does not model" in w for w in t.flag_join_warnings), t.flag_join_warnings


def test_an_overlapping_body_does_not_approve_a_load_for_another():
    # A: cmp eax,1; call F; ucomiss xmm0,xmm1; adc eax,0; ret, and a body B at
    # A's call (call F, running off its end into A's code): B loads F's flags,
    # A, with flags the lift does not model exactly, does not.
    f = BASE + 0x40
    call = _rel(0xE8, BASE + 3, f)
    a = bytes.fromhex("83f801") + call + bytes.fromhex("0f2ec1" "83d000" "c3")
    t, bodies = _lift({0: a, 3: call, 0x40: bytes.fromhex("85c0c3")})
    assert "g_call_zf" in bodies[BASE + 3], bodies[BASE + 3]
    assert "g_call_zf" not in bodies[BASE], bodies[BASE]


def test_inc_in_the_caller_hands_no_carry_to_an_entry():
    # B: cmp eax,1; call M; ret | M: inc edx; call E; ret | E: jae ...
    m, e = BASE + 0x20, BASE + 0x40
    b = bytes.fromhex("83f801") + _rel(0xE8, BASE + 3, m) + b"\xc3"
    mm = b"\x42" + _rel(0xE8, m + 1, e) + b"\xc3"
    t, bodies = _lift({0: b, 0x20: mm, 0x40: bytes.fromhex("7303" "31c0" "c3" "b801000000" "c3")})
    assert "g_call_in_sp = esp" not in bodies[m], bodies[m]
    assert any("no source for" in w for w in t.flag_join_warnings), t.flag_join_warnings


def test_an_entry_running_lahf_takes_no_flags():
    # A: cmp al,1; call E; ret | E: lahf; test ah,0x10; ... -- AF is not handed over
    e = BASE + 0x40
    a = bytes.fromhex("3c01") + _rel(0xE8, BASE + 2, e) + b"\xc3"
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("9f" "f6c410" "7403" "31c0" "c3" "b801000000" "c3")})
    assert "g_call_in_sp" not in bodies[BASE], bodies[BASE]


def test_a_shift_as_wide_as_the_operand_hands_nothing_to_an_entry():
    # A: shl ax,17; call E; ret | E: je ... -- no exact C form: no hand-over
    e = BASE + 0x40
    a = bytes.fromhex("66c1e011") + _rel(0xE8, BASE + 4, e) + b"\xc3"
    t, bodies = _lift({0: a, 0x40: bytes.fromhex("7403" "31c0" "c3" "b801000000" "c3")})
    assert "g_call_in_sp = esp" not in bodies[BASE], bodies[BASE]
    assert any("no source for" in w for w in t.flag_join_warnings), t.flag_join_warnings
