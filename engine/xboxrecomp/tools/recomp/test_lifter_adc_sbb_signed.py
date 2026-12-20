# SPDX-License-Identifier: MIT
"""Signed conditions after adc/sbb read the overflow flag the instruction computed.

A 64-bit compare is `sub lo, lo2; sbb hi, hi2` and then jl/jg/jle/jge on the high half: those read
SF and OF of the sbb. The lifter only kept the sbb's result, so it had no OF and the branch lifted to
the never-assigned `_flags` (never taken). Chamber of Secrets' XAPI timer routine 0x12E7A5 has
`sub eax, [esi+0x34]; sbb edx, [esi+0x38]; js; jg` (0x12E936): a due time 2^32 ticks or more in the
future with a zero low half was passed on instead of clamped to 0.

The runtime test compiles the lifted code against the runtime header and checks every condition
against a model of the x86 flags. Skips itself if no C compiler is on PATH.
"""
import os
import re
import shutil
import subprocess
import tempfile

from tools.recomp import config
from tools.recomp.translator import FunctionTranslator

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HEADER_DIR = os.path.join(ROOT, "templates", "runtime")
BASE = 0x10000


def _translate(image, name="f"):
    config._install([config.Section(".text", BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin="adc-sbb-signed")
    db = {BASE: {"start": hex(BASE), "end": BASE + len(image), "name": name,
                 "_addr": BASE, "size": len(image)}}
    return FunctionTranslator(image, db).translate_function(BASE, db[BASE])


def test_jg_after_a_64_bit_subtract_is_not_the_fallback():
    # sub eax,ecx; sbb edx,ebx; js out; jg out; xor eax,eax; out: ret
    image = bytes.fromhex("29c8" "19da" "7804" "7f02" "31c0" "c3")
    code = _translate(image)
    jg = [line for line in code.splitlines() if "/* jg" in line]
    assert jg and "_flags" not in jg[0], code
    assert "_flags" not in code.split("{", 1)[1].replace("int _flags = 0;", ""), code


def _sbb(a, b, cf):
    m = 0xFFFFFFFF
    r = (a - b - cf) & m
    return dict(Z=int(r == 0), S=r >> 31, O=(((a ^ b) & (a ^ r)) >> 31) & 1)


def _adc(a, b, cf):
    m = 0xFFFFFFFF
    r = (a + b + cf) & m
    return dict(Z=int(r == 0), S=r >> 31, O=(((a ^ r) & (b ^ r)) >> 31) & 1)


CONDS = {   # setcc opcode byte, x86 condition
    "setl": (0x9C, lambda f: int(f["S"] != f["O"])),
    "setge": (0x9D, lambda f: int(f["S"] == f["O"])),
    "setle": (0x9E, lambda f: int(f["Z"] or f["S"] != f["O"])),
    "setg": (0x9F, lambda f: int(not f["Z"] and f["S"] == f["O"])),
}

# cmp eax,edx sets CF = (eax < edx); then the op on ecx, ebx; then setcc bl.
OPS = {"sbb ecx,ebx": ("19d9", _sbb), "adc ecx,ebx": ("11d9", _adc)}

EDGE = [0, 1, 2, 0x7F, 0x80, 0x7FFFFFFE, 0x7FFFFFFF, 0x80000000, 0x80000001,
        0xFFFFFFFE, 0xFFFFFFFF, 0x12345678]


def test_adc_sbb_signed_conditions_match_x86():
    cc = shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
    if not cc:
        print("skipped: no C compiler")
        return
    saved = {k: os.environ.get(k) for k in ("RECOMP_LEAF_LOCALS", "RECOMP_REG_LOCALS")}
    os.environ.update(RECOMP_LEAF_LOCALS="0", RECOMP_REG_LOCALS="0")
    cases = []
    try:
        for op, (hexop, _) in OPS.items():
            for cname, (byte, _) in CONDS.items():
                name = f"case_{len(cases)}"
                image = bytes.fromhex("39d0" + hexop) + bytes([0x0F, byte, 0xC3, 0xC3])
                code = _translate(image, name)
                assert not re.search(r"_flags /\* set", code), code
                cases.append((name, op, cname, code))
    finally:
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
    inputs = [(a, c, d, b) for a in (0, 1) for d in (1,) for c in EDGE for b in EDGE]
    src = ["#include \"recomp_types.h\"", "#include <stdio.h>",
           "RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi;",
           "volatile int g_gil_contended; void recomp_preempt(void) {}"]
    src += [c[3] for c in cases]
    src.append("static const uint32_t in[][4] = {"
               + ",".join("{%du,%du,%du,%du}" % v for v in inputs) + "};")
    src.append("typedef void (*fn)(void); static const fn f[] = {"
               + ",".join(c[0] for c in cases) + "};")
    src.append("int main(void) { for (unsigned k = 0; k < sizeof f / sizeof *f; k++)"
               " for (unsigned i = 0; i < sizeof in / sizeof *in; i++) {"
               " g_eax = in[i][0]; g_ecx = in[i][1]; g_edx = in[i][2]; g_ebx = in[i][3];"
               " g_esp = 0x1000; f[k](); putchar('0' + (g_ebx & 0xFF)); } return 0; }")
    with tempfile.TemporaryDirectory() as tmp:
        c_path, exe = os.path.join(tmp, "t.c"), os.path.join(tmp, "t")
        with open(c_path, "w") as fh:
            fh.write("\n".join(src))
        subprocess.run([cc, "-O2", "-w", "-DRECOMP_GENERATED_CODE", "-I", HEADER_DIR,
                        c_path, "-o", exe], check=True)
        got = subprocess.run([exe], check=True, capture_output=True, text=True).stdout
    k = 0
    for name, op, cname, _ in cases:
        for a, c, d, b in inputs:
            cf = int(a < d)
            want = CONDS[cname][1](OPS[op][1](c, b, cf))
            assert got[k] == str(want), (op, cname, hex(c), hex(b), cf, got[k], want)
            k += 1
    assert k == len(got)


def test_narrow_add_sub_carry_reads_the_source_at_its_width():
    """`add ax, -1` / `sub al, -1`: the immediate is 0xFFFF / 0xFF, not 0xFFFFFFFF."""
    from tools.recomp import test_flag_call_certainty as T
    cases = [("6683c0ff", [0, 1, 0x10000], lambda a: int((a & 0xFFFF) + 0xFFFF > 0xFFFF)),
             ("6683e8ff", [0, 0xFFFF], lambda a: int((a & 0xFFFF) < 0xFFFF)),
             ("2cff", [0, 0xFF], lambda a: int((a & 0xFF) < 0xFF))]
    for op, vals, model in cases:
        t, bodies = T._lift({0: bytes.fromhex(op + "7203" "31c0" "c3" "b801000000" "c3")})
        got = T._run(bodies, [(T.BASE, a, 0, 0) for a in vals])
        if got is None:
            return
        assert [x for x, _ in got] == [model(a) for a in vals], (op, got)
