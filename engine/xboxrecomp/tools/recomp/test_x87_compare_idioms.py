# SPDX-License-Identifier: MIT
"""The x87 compare-and-branch idioms a NetImmerse title's outline, ribbon and LOD code uses, lifted from machine code,
compiled with the runtime header and run against a model of the x87.

The model: `fcom`/`fcomp` set C0 (less), C3 (equal), or C3 = C2 = C0 = 1 (unordered, a NaN); greater clears all
three. `fnstsw ax` puts C0, C2, C3 in AH bits 0, 2, 6; `test ah, m` gives ZF = (AH & m) == 0 and PF = even parity of
AH & m. `fld`/`fstp` change only C1, `add esp` only EFLAGS, and `movsx` nothing, so a branch after them still reads
the compare.

The shapes are the ones found in the outline code (each with the instructions the compiler put between the compare and
the branch); the encodings here are written for the test, with operands at small addresses.
"""
import os
import shutil
import struct
import subprocess
import tempfile

import pytest

from tools.recomp import config
from tools.recomp.translator import FunctionTranslator

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HEADER_DIR = os.path.join(ROOT, "templates", "runtime")
BASE = 0x10000

A, B, FILL, WORD = 0x100, 0x104, 0x108, 0x10C   # st0 operand, memory operand, filler value, a 16-bit word


def _m(addr):
    return struct.pack("<I", addr)


FLD_A = b"\xd9\x05" + _m(A)            # fld dword [A]
FLD_F = b"\xd9\x05" + _m(FILL)         # fld dword [FILL]
FCOMP_B = b"\xd8\x1d" + _m(B)          # fcomp dword [B]
FCOM_B = b"\xd8\x15" + _m(B)           # fcom dword [B]
FNSTSW = b"\xdf\xe0"                   # fnstsw ax
FSTP0 = b"\xdd\xd8"                    # fstp st(0)
MOVSX = b"\x0f\xbf\x05" + _m(WORD)     # movsx eax, word [WORD] (overwrites AH after the test)
ADD_ESP = b"\x83\xc4\x0c"              # add esp, 0xC


def _test_ah(mask):
    return b"\xf6\xc4" + bytes([mask])


JCC = {"jp": 0x7A, "jnp": 0x7B, "je": 0x74, "jne": 0x75}
TAIL = b"\xb3\x00\xc3" b"\xb3\x01\xc3"   # mov bl, 0; ret; taken: mov bl, 1; ret

# (name, code before the jcc, mask, jcc), each as it appears in the outline code.
CASES = [
    # ribbon builder facing test (5 sites): the movsx between test and jp clobbers AH
    ("fcomp_fnstsw_fstp_test5_movsx_jp", FLD_F + FLD_A + FCOMP_B + FNSTSW + FSTP0 + _test_ah(5) + MOVSX, 5, "jp"),
    # clip ranges: add esp between fcomp and fnstsw
    ("fcomp_addesp_fnstsw_test5_jnp", FLD_A + FCOMP_B + ADD_ESP + FNSTSW + _test_ah(5), 5, "jnp"),
    ("fcomp_fnstsw_test5_jnp", FLD_A + FCOMP_B + FNSTSW + _test_ah(5), 5, "jnp"),
    ("fcomp_fnstsw_test5_jp", FLD_A + FCOMP_B + FNSTSW + _test_ah(5), 5, "jp"),
    ("fcomp_fnstsw_test41_je", FLD_A + FCOMP_B + FNSTSW + _test_ah(0x41), 0x41, "je"),
    ("fcomp_fnstsw_test41_jne", FLD_A + FCOMP_B + FNSTSW + _test_ah(0x41), 0x41, "jne"),
    # LOD choice: the range's near bound against the distance
    ("fcomp_fnstsw_test41_jp", FLD_A + FCOMP_B + FNSTSW + _test_ah(0x41), 0x41, "jp"),
    ("fcom_fnstsw_test44_jnp", FLD_A + FCOM_B + FNSTSW + _test_ah(0x44), 0x44, "jnp"),
    # pops between the compare, the fnstsw, the test and the branch
    ("fcomp_fstp_fnstsw_fstp_test5_fstp_jp",
     FLD_F + FLD_F + FLD_F + FLD_A + FCOMP_B + FSTP0 + FNSTSW + FSTP0 + _test_ah(5) + FSTP0, 5, "jp"),
    ("fcomp_fstp_fnstsw_fstp_test41_fstp_je",
     FLD_F + FLD_F + FLD_F + FLD_A + FCOMP_B + FSTP0 + FNSTSW + FSTP0 + _test_ah(0x41) + FSTP0, 0x41, "je"),
]

NAN = float("nan")
VALUES = [0.0, -0.0, 1.0, -1.0, 0.5, 1e-45, -1e-45, 3.4e38, float("inf"), float("-inf"), NAN]


def _x87_ah(a, b):
    if a != a or b != b:
        return 0x45
    return 0x01 if a < b else 0x40 if a == b else 0x00


def _taken(a, b, mask, jcc):
    r = _x87_ah(a, b) & mask
    zf, pf = r == 0, bin(r).count("1") % 2 == 0
    return {"jp": pf, "jnp": not pf, "je": zf, "jne": not zf}[jcc]


def _lift():
    funcs, off = {}, 0
    for name, code, _, jcc in CASES:
        funcs[off] = (name, code + bytes([JCC[jcc], 3]) + TAIL)
        off += 0x80
    size = off + 0x10
    img = bytearray(b"\xcc" * size)
    for o, (_, b) in funcs.items():
        img[o:o + len(b)] = b
    config._install([config.Section(".text", BASE, size, 0, size, True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin="x87-compare-idioms")
    db = {BASE + o: {"start": hex(BASE + o), "end": BASE + o + len(b), "_addr": BASE + o, "size": len(b),
                     "name": n} for o, (n, b) in funcs.items()}
    t = FunctionTranslator(bytes(img), db)
    return [t.translate_function(s, db[s]) for s in sorted(db)]


def test_outline_compare_idioms_branch_like_the_x87():
    cc = shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
    if not cc:
        pytest.skip("no C compiler")
    bodies = _lift()
    pairs = [(a, b) for a in VALUES for b in VALUES]
    src = ["#include \"recomp_types.h\"", "#include <stdio.h>", "#include <string.h>",
           "RECOMP_TLS RecompCpu g_recomp_cpu = { .r_fp_control_word = 0x037Fu, .r_fp_cc = 0x4000 };",
           "volatile int g_gil_contended; void recomp_preempt(void) {}",
           "void recomp_unimpl(const char *t, uint32_t va) { (void)t; fprintf(stderr, \"unimpl %08x\\n\", va); }",
           "static uint8_t mem[0x2000]; ptrdiff_t g_xbox_mem_offset;"]
    src += bodies
    src.append("static const uint32_t in[][2] = {" + ",".join(
        "{0x%08Xu,0x%08Xu}" % (struct.unpack("<I", struct.pack("<f", a))[0],
                               struct.unpack("<I", struct.pack("<f", b))[0]) for a, b in pairs) + "};")
    src.append("typedef void (*fn)(void); static const fn f[] = {" + ",".join(c[0] for c in CASES) + "};")
    src.append("""int main(void) {
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)mem;
    for (unsigned k = 0; k < sizeof f / sizeof *f; k++)
        for (unsigned i = 0; i < sizeof in / sizeof *in; i++) {
            float fill = 7.0f; uint16_t w = 0x8001u;
            memcpy(mem + 0x100, &in[i][0], 4); memcpy(mem + 0x104, &in[i][1], 4);
            memcpy(mem + 0x108, &fill, 4); memcpy(mem + 0x10C, &w, 2);
            g_ebx = 0xFFFFFF55u; g_eax = 0x12345678u; g_esp = 0x1000;
            /* an earlier compare left the opposite status: the branch must read this one */
            g_fp_cmp = 2; g_fp_cc = 0x4500;
            f[k]();
            putchar('0' + (g_ebx & 0xFF));
        }
    return 0;
}""")
    with tempfile.TemporaryDirectory() as tmp:
        c_path, exe = os.path.join(tmp, "t.c"), os.path.join(tmp, "t")
        with open(c_path, "w") as fh:
            fh.write("\n".join(src))
        r = subprocess.run([cc, "-O2", "-w", "-DRECOMP_GENERATED_CODE", "-I", HEADER_DIR, c_path, "-o", exe],
                           capture_output=True, text=True)
        assert r.returncode == 0, r.stderr[-3000:]
        got = subprocess.run([exe], check=True, capture_output=True, text=True).stdout
    k = 0
    bad = []
    for name, _, mask, jcc in CASES:
        for a, b in pairs:
            want = "1" if _taken(a, b, mask, jcc) else "0"
            if got[k] != want:
                bad.append((name, a, b, got[k], want))
            k += 1
    assert k == len(got)
    assert not bad, bad[:20]
