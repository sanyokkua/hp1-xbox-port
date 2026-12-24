# SPDX-License-Identifier: MIT
"""The guest registers are one thread-local block (templates/runtime/recomp_cpu.h).

- every g_* name is a macro for a field of g_recomp_cpu, and the lifter's restore after a function
  that keeps registers in locals is the header's definition, word for word;
- a lifted caller and callee with their registers in locals, compiled with the real header, give the
  x86 results, and C after them in the same file reaches the block again;
- two threads running the same lifted code each have their own registers;
- on macOS a lifted function takes the block's address once (one TLV access), not once per register.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

import pytest

from tools.recomp import config
from tools.recomp.translator import FunctionTranslator, _unmacro_localized

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HEADER_DIR = os.path.join(ROOT, "templates", "runtime")
CPU_H = os.path.join(HEADER_DIR, "recomp_cpu.h")
BASE = 0x10000


def _header_defs():
    text = open(CPU_H, encoding="utf-8").read()
    return dict(re.findall(r"^#define (g_\w+)\s+(\(g_recomp_cpu\.r_\w+\))$", text, re.M)), text


def test_every_register_name_is_a_field_of_the_block():
    defs, text = _header_defs()
    struct = re.search(r"typedef struct RecompCpu \{(.*?)\} RecompCpu;", text, re.S).group(1)
    fields = set(re.findall(r"\br_\w+", struct))
    assert len(defs) == 41, sorted(defs)   # 39 + g_mxcsr, g_sse_fz
    for name, body in defs.items():
        assert body == f"(g_recomp_cpu.r_{name[2:]})", (name, body)
        assert f"r_{name[2:]}" in fields, name
    assert len(fields) == len(defs), sorted(fields - {b[14:-1] for b in defs.values()})


def test_restore_matches_the_header():
    defs, _ = _header_defs()
    names = ["eax", "ecx", "edx", "ebx", "esi", "edi", "esp"]
    lines = ["void f(void)", "{", "    RECOMP_PREEMPT();",
             "    " + " ".join(f"uint32_t g_{r} = recomp_leaf_ld_{r}();" for r in names),
             "    double *const g_fp_stack = recomp_fp_base(); int g_fp_top = recomp_fp_top_ld();",
             "    RecompMmx g_mm3 = recomp_leaf_ld_mm3(); /* leaf: register in a local */",
             "    eax = 1;"]
    out, restore = _unmacro_localized(lines)
    want = [f"g_{r}" for r in names] + ["g_fp_stack", "g_fp_top", "g_mm3"]
    assert out[3:3 + len(want)] == [f"#undef {n}" for n in want], out
    assert out[3 + len(want):] == lines[3:]
    for line in restore:
        _, name, body = line.split(" ", 2)
        assert defs[name] == body, line
    assert [l.split()[1] for l in restore] == want
    # A function with nothing in locals is left alone.
    plain = ["void g(void)", "{", "    RECOMP_PREEMPT();", "    g_eax = 1;"]
    assert _unmacro_localized(plain) == (plain, [])


def _rel(op, at, target):
    return bytes([op]) + ((target - (at + 5)) & 0xFFFFFFFF).to_bytes(4, "little")


def _lift(funcs):
    """funcs: {offset: bytes}, lifted with the register passes on (the default)."""
    size = max(o + len(b) for o, b in funcs.items()) + 0x10
    img = bytearray(b"\xcc" * size)
    for o, b in funcs.items():
        img[o:o + len(b)] = b
    config._install([config.Section(".text", BASE, size, 0, size, True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin="cpu-block")
    db = {BASE + o: {"start": hex(BASE + o), "end": BASE + o + len(b), "_addr": BASE + o,
                     "size": len(b), "name": f"sub_{BASE + o:08X}"}
          for o, b in funcs.items()}
    t = FunctionTranslator(bytes(img), db)
    saved = {k: os.environ.pop(k, None) for k in ("RECOMP_LEAF_LOCALS", "RECOMP_REG_LOCALS",
                                                  "RECOMP_X87_LOCALS")}
    try:
        return {s: t.translate_function(s, db[s]) for s in sorted(db)}
    finally:
        for k, v in saved.items():
            if v is not None:
                os.environ[k] = v


# F (0x40): lea eax, [eax+ecx*2]; add edx, eax; ret
# A (0):    mov esi, eax; call F; add eax, esi; imul ecx, edx, 3; ret
F_CODE = bytes.fromhex("8d0448" "01c2" "c3")
A_CODE = bytes.fromhex("89c6") + _rel(0xE8, BASE + 2, BASE + 0x40) + bytes.fromhex("01f0" "6bca03" "c3")


def _model(a, c, d):
    m = 0xFFFFFFFF
    fa = (a + 2 * c) & m
    d = (d + fa) & m
    return (fa + a) & m, (d * 3) & m


PRELUDE = ["#include \"recomp_types.h\"", "#include <stdio.h>", "#include <pthread.h>",
           "RECOMP_TLS RecompCpu g_recomp_cpu = { .r_fp_control_word = 0x037Fu, .r_fp_cc = 0x4000 };",
           "volatile int g_gil_contended; void recomp_preempt(void) {}",
           "void recomp_unimpl(const char *t, uint32_t va) { (void)t; fprintf(stderr, \"unimpl %08x\\n\", va); }",
           "static uint8_t mem[0x4000]; ptrdiff_t g_xbox_mem_offset;",
           "void sub_00010000(void); void sub_00010040(void);"]


def _cc():
    return shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")


def test_localized_code_with_the_block_runs_like_x86_and_per_thread():
    cc = _cc()
    if not cc:
        pytest.skip("no C compiler")
    bodies = _lift({0: A_CODE, 0x40: F_CODE})
    for b in bodies.values():
        assert "registers in locals" in b, b
        assert "#undef g_eax" in b and "#define g_eax (g_recomp_cpu.r_eax)" in b, b
    inputs = [(1, 2, 3), (0xFFFFFFFF, 7, 0x80000000), (12345, 0x7FFFFFFF, 9)]
    src = list(PRELUDE) + list(bodies.values())
    # C after the lifted bodies: g_eax and the rest name the block again.
    src.append("""
static uint32_t one(uint32_t a, uint32_t c, uint32_t d, uint32_t sp) {
    g_eax = a; g_ecx = c; g_edx = d; g_esp = sp; sub_00010000();
    return g_eax ^ (g_ecx * 0x9E3779B1u);
}
typedef struct { uint32_t a, c, d, sp, out, fpcw; int n; } job;
static void *worker(void *p) {
    job *j = p; j->fpcw = g_fp_control_word;
    for (int i = 0; i < j->n; i++) { uint32_t r = one(j->a + i, j->c, j->d, j->sp); if (i == 0) j->out = r; }
    j->out ^= g_esi;   /* this thread's esi: a + 0 is what A left in it */
    return 0;
}
int main(void) {
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)mem;""")
    for a, c, d in inputs:
        src.append(f"    one({a}u, {c}u, {d}u, 0x1F00u); printf(\"%u %u\\n\", g_eax, g_ecx);")
    src.append("""    job j[2] = {{5, 6, 7, 0x1F00, 0, 0, 200000}, {50, 60, 70, 0x3F00, 0, 0, 200000}};
    pthread_t t[2];
    for (int i = 0; i < 2; i++) pthread_create(&t[i], 0, worker, &j[i]);
    for (int i = 0; i < 2; i++) pthread_join(t[i], 0);
    printf("%u %u %u %u\\n", j[0].out, j[1].out, j[0].fpcw, j[1].fpcw);
    return 0;
}""")
    with tempfile.TemporaryDirectory() as tmp:
        c_path, exe = os.path.join(tmp, "t.c"), os.path.join(tmp, "t")
        with open(c_path, "w") as fh:
            fh.write("\n".join(src))
        r = subprocess.run([cc, "-O2", "-w", "-DRECOMP_GENERATED_CODE", "-I", HEADER_DIR,
                            c_path, "-o", exe, "-lpthread"], capture_output=True, text=True)
        assert r.returncode == 0, r.stderr[-3000:]
        out = subprocess.run([exe], check=True, capture_output=True, text=True).stdout.split("\n")
    for (a, c, d), line in zip(inputs, out):
        assert tuple(int(x) for x in line.split()) == _model(a, c, d), (a, c, d, line)
    m = 0xFFFFFFFF

    def thread_out(a, c, d, n):
        ea, ec = _model(a, c, d)
        return ((ea ^ ((ec * 0x9E3779B1) & m)) ^ ((a + n - 1) & m)) & m
    got = [int(x) for x in out[len(inputs)].split()]
    # Each thread's esi is the a of its own last call, and every thread starts
    # with the block's initial values.
    assert got == [thread_out(5, 6, 7, 200000), thread_out(50, 60, 70, 200000), 0x037F, 0x037F], got


@pytest.mark.skipif(sys.platform != "darwin", reason="Mach-O thread-local access")
def test_one_tlv_access_per_function_on_macos():
    cc = _cc()
    if not cc:
        pytest.skip("no C compiler")
    bodies = _lift({0: A_CODE, 0x40: F_CODE})
    src = PRELUDE + list(bodies.values())
    with tempfile.TemporaryDirectory() as tmp:
        c_path, s_path = os.path.join(tmp, "t.c"), os.path.join(tmp, "t.s")
        with open(c_path, "w") as fh:
            fh.write("\n".join(src))
        r = subprocess.run([cc, "-O2", "-w", "-fno-strict-aliasing", "-fwrapv", "-DRECOMP_GENERATED_CODE",
                            "-I", HEADER_DIR, "-S", c_path, "-o", s_path], capture_output=True, text=True)
        assert r.returncode == 0, r.stderr[-3000:]
        asm = open(s_path).read()
    for name in ("_sub_00010000", "_sub_00010040"):
        body = re.search(rf"^{name}:(.*?)(?:^\s*\.cfi_endproc|^_\w+:)", asm, re.M | re.S).group(1)
        tlv = re.findall(r"@TLVPPAGE\b", body)
        assert len(tlv) == 1, (name, len(tlv))
        assert "_g_recomp_cpu@TLVPPAGE" in body
