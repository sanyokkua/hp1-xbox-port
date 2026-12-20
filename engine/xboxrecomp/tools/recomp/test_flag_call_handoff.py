# SPDX-License-Identifier: MIT
"""Flags that cross a call: a callee that returns them, an entry that reads its caller's.

The MSVC CRT's x87 helpers hand ZF across calls. Chamber of Secrets' asin/acos (0x12767C, 0x128268)
is `sub esp, 0xC; fst [esp]; call 0x129278; call 0x127699`: 0x129278 does `and eax, 0x7FF00000;
cmp eax, 0x7FF00000; ret` (ZF = NaN or infinity) and 0x127699 opens with `push edx; wait; fnstcw;
je special`. Its pow-like 0x127070 does `call 0x129235; je` (0x12709F). Each C function starts with
no flags, so the entry's je lifted to the never-set `_flags` (never taken), and the je after the call
read the caller's own compare from before the call (also never taken: it had just failed).

The lifter now hands them over in per-thread globals (g_call_zf ...): the callee writes them at its
ret, the caller writes them before a call into an entry that reads them, and the reader loads them.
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


def _call(at, target):
    return bytes([0xE8]) + ((target - (at + 5)) & 0xFFFFFFFF).to_bytes(4, "little")


def _image():
    """A: call G; call F; ret | G: cmp eax,5; ret | F: push edx; je t; xor eax,eax; pop edx; ret;
    t: mov eax,1; pop edx; ret | H: call G; je u; xor eax,eax; ret; u: mov eax,2; ret |
    K: cmp eax,7; call F; ret"""
    a, g = BASE, BASE + 0x20
    f, h, k = BASE + 0x40, BASE + 0x60, BASE + 0x80
    img = bytearray(b"\xcc" * 0xA0)
    img[0:11] = _call(a, g) + _call(a + 5, f) + b"\xc3"
    img[0x20:0x24] = bytes.fromhex("83f805c3")
    img[0x40:0x4E] = bytes.fromhex("52" "7404" "31c0" "5a" "c3" "b801000000" "5a" "c3")
    img[0x60:0x70] = _call(h, g) + bytes.fromhex("7403" "31c0" "c3" "b802000000" "c3")
    img[0x80:0x89] = bytes.fromhex("83f807") + _call(k + 3, f) + b"\xc3"
    ends = {a: a + 11, g: g + 4, f: f + 14, h: h + 16, k: k + 9}
    return bytes(img), ends


def _translator():
    img, ends = _image()
    config._install([config.Section(".text", BASE, len(img), 0, len(img), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin="flag-call-handoff")
    db = {s: {"start": hex(s), "end": e, "_addr": s, "size": e - s,
              "name": f"sub_{s:08X}"} for s, e in ends.items()}
    return FunctionTranslator(img, db), db


def _lift(t, db, start):
    return t.translate_function(start, db[start])


def test_entry_reads_the_flags_its_caller_hands_over():
    t, db = _translator()
    f = _lift(t, db, BASE + 0x40)
    assert "if (_flags" not in f, f
    assert "_ezf = _hand ? g_call_zf" in f, f


def test_callee_whose_flags_are_read_writes_them_at_its_ret():
    t, db = _translator()
    g = _lift(t, db, BASE + 0x20)
    assert "g_call_zf = (" in g and "g_call_sp = esp + 4;" in g, g


def test_read_after_a_call_loads_the_callee_flags():
    t, db = _translator()
    h = _lift(t, db, BASE + 0x60)
    assert "if (_flags" not in h, h
    assert "_ezf = _hand ? g_call_zf" in h, h
    assert "CMP_EQ" not in h, h


def test_caller_with_its_own_flags_writes_them_before_the_call():
    t, db = _translator()
    k = _lift(t, db, BASE + 0x80)
    before_call = k.split("sub_00010040")[0]
    assert "g_call_zf = (" in before_call and "g_call_in_sp = esp - 4;" in before_call, k


def test_no_warning_when_every_path_is_handed_over():
    t, db = _translator()
    for s in db:
        _lift(t, db, s)
    assert not t.flag_join_warnings, t.flag_join_warnings


def _single(image):
    config._install([config.Section(".text", BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin="flag-call-handoff")
    db = {BASE: {"start": hex(BASE), "end": BASE + len(image), "_addr": BASE,
                 "size": len(image)}}
    t = FunctionTranslator(image, db)
    return t, t.translate_function(BASE, db[BASE])


def test_entry_nobody_calls_warns():
    # push edx; je t; xor eax,eax; t: pop edx; ret -- and no code calls it.
    t, code = _single(bytes.fromhex("52" "7402" "31c0" "5a" "c3"))
    assert "g_call_zf" not in code, code
    assert any("an entry reads flags" in w for w in t.flag_join_warnings), t.flag_join_warnings
    # If a pointer ever enters it, the run's log says so.
    assert 'RECOMP_UNIMPL("flag read on entry' in code, code


def test_read_after_a_call_out_of_the_lift_warns_and_keeps_the_old_compare():
    # cmp eax,1; call <outside>; je t; xor eax,eax; t: ret -- the callee is not
    # lifted from its bytes (an import, a stub): nothing hands its flags over,
    # so the je keeps the caller's compare, as the lift before hand-overs did.
    image = bytes.fromhex("83f801") + _call(BASE + 3, 0x20000) + bytes.fromhex("7402" "31c0" "c3")
    t, code = _single(image)
    assert "g_call" not in code, code
    assert "if (_flags" not in code, code
    assert any("cannot be handed over" in w for w in t.flag_join_warnings), t.flag_join_warnings


def test_handoff_runs_like_the_x86_code():
    cc = shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
    if not cc:
        print("skipped: no C compiler")
        return
    saved = {k: os.environ.get(k) for k in ("RECOMP_LEAF_LOCALS", "RECOMP_REG_LOCALS")}
    os.environ.update(RECOMP_LEAF_LOCALS="0", RECOMP_REG_LOCALS="0")
    try:
        t, db = _translator()
        bodies = [_lift(t, db, s) for s in sorted(db)]
    finally:
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
    src = ["#include \"recomp_types.h\"", "#include <stdio.h>",
           "RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_seh_ebp;",
           "RECOMP_TLS int g_call_zf, g_call_cf, g_call_sf, g_call_of, g_call_pf; RECOMP_TLS uint32_t g_call_sp, g_call_in_sp;",
           "volatile int g_gil_contended; void recomp_preempt(void) {}",
           "void recomp_unimpl(const char *t, uint32_t va) { (void)t; fprintf(stderr, \"unimpl %08x\\n\", va); }",
           "static uint8_t mem[0x2000]; ptrdiff_t g_xbox_mem_offset;"]
    src += [f"void sub_{s:08X}(void);" for s in sorted(db)]
    src += bodies
    src.append("static uint32_t run(void (*fn)(void), uint32_t a) { g_eax = a;"
               " g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)mem; g_esp = 0x1F00; fn(); return g_eax; }")
    src.append("int main(void) { for (uint32_t a = 3; a < 10; a++)"
               " printf(\"%u %u %u\\n\", run(sub_00010000, a), run(sub_00010060, a),"
               " run(sub_00010080, a)); return 0; }")
    with tempfile.TemporaryDirectory() as tmp:
        c_path, exe = os.path.join(tmp, "t.c"), os.path.join(tmp, "t")
        with open(c_path, "w") as fh:
            fh.write("\n".join(src))
        r = subprocess.run([cc, "-O1", "-w", "-DRECOMP_GENERATED_CODE", "-I", HEADER_DIR,
                            c_path, "-o", exe], capture_output=True, text=True)
        assert r.returncode == 0, r.stderr[-3000:]
        got = subprocess.run([exe], check=True, capture_output=True, text=True).stdout.split()
    want = []
    for a in range(3, 10):
        want += [str(int(a == 5)), str(2 if a == 5 else 0), str(int(a == 7))]
    assert got == want, (got, want)
