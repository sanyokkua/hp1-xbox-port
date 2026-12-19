"""A join of different flag setters branches like the x86 code, run for real.

test_flag_join.py checks the text the lifter emits for such a join. This
compiles it against the runtime header and runs it: two paths (`ecx != 0`
takes the first) each set the flags with a different instruction, and the
join reads them with a SETcc into bl. Every result is checked against a model
of the x86 flags over values chosen at the sign, carry and OF edges.

Skips itself if no C compiler is on PATH.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.recomp import config  # noqa: E402
from tools.recomp.translator import FunctionTranslator  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
HEADER_DIR = os.path.join(ROOT, "templates", "runtime")
BASE = 0x10000

# x86 flags of one setter: (dest width, function of the four registers).
def _sub(w, a, b):
    m = (1 << w) - 1
    a, b = a & m, b & m
    r = (a - b) & m
    return dict(C=int(a < b), Z=int(r == 0), S=r >> (w - 1),
                O=(((a ^ b) & (a ^ r)) >> (w - 1)) & 1)

def _add(w, a, b):
    m = (1 << w) - 1
    a, b = a & m, b & m
    r = (a + b) & m
    return dict(C=int(a + b > m), Z=int(r == 0), S=r >> (w - 1),
                O=(((a ^ r) & (b ^ r)) >> (w - 1)) & 1)

def _logic(w, r):
    r &= (1 << w) - 1
    return dict(C=0, O=0, Z=int(r == 0), S=r >> (w - 1))

SETTERS = {
    # name: (bytes, flags from (eax, ecx, edx, ebx))
    "sub al,cl": ("28c8", lambda a, c, d, b: _sub(8, a, c)),
    "sub eax,ecx": ("29c8", lambda a, c, d, b: _sub(32, a, c)),
    "cmp eax,edx": ("39d0", lambda a, c, d, b: _sub(32, a, d)),
    "cmp al,5": ("3c05", lambda a, c, d, b: _sub(8, a, 5)),
    "add al,cl": ("00c8", lambda a, c, d, b: _add(8, a, c)),
    "add eax,ebx": ("01d8", lambda a, c, d, b: _add(32, a, b)),
    "test eax,ebx": ("85d8", lambda a, c, d, b: _logic(32, a & b)),
    # inc keeps the carry of the cmp before it.
    "cmp eax,edx; inc ecx": ("39d041", lambda a, c, d, b: dict(
        _logic(32, c + 1), C=_sub(32, a, d)["C"], O=int(c == 0x7FFFFFFF))),
    "shl eax,1": ("d1e0", lambda a, c, d, b: dict(
        _logic(32, a << 1), C=a >> 31, O=((a >> 31) ^ (a >> 30)) & 1)),
}

CONDS = {   # setcc opcode byte, x86 condition
    "sete": (0x94, lambda f: f["Z"]),
    "setne": (0x95, lambda f: 1 - f["Z"]),
    "setb": (0x92, lambda f: f["C"]),
    "setae": (0x93, lambda f: 1 - f["C"]),
    "setbe": (0x96, lambda f: f["C"] | f["Z"]),
    "seta": (0x97, lambda f: int(not (f["C"] or f["Z"]))),
    "sets": (0x98, lambda f: f["S"]),
    "setns": (0x99, lambda f: 1 - f["S"]),
    "setl": (0x9C, lambda f: int(f["S"] != f["O"])),
    "setge": (0x9D, lambda f: int(f["S"] == f["O"])),
    "setle": (0x9E, lambda f: int(f["Z"] or f["S"] != f["O"])),
    "setg": (0x9F, lambda f: int(not f["Z"] and f["S"] == f["O"])),
}

PAIRS = [
    ("sub al,cl", "cmp eax,edx", ["setl", "sets", "setne", "setb", "setle", "setg"]),
    ("add al,cl", "cmp eax,edx", ["setl", "setb", "setbe", "seta", "setge"]),
    ("sub eax,ecx", "cmp al,5", ["sets", "setns", "setl", "setg", "sete"]),
    ("test eax,ebx", "cmp al,5", ["sete", "setl", "sets", "seta"]),
    ("cmp eax,edx; inc ecx", "add eax,ebx", ["setb", "setae", "setbe", "sete", "setl"]),
    ("shl eax,1", "cmp eax,edx", ["setb", "seta", "setl", "sets"]),
]

EDGE = [0, 1, 4, 5, 6, 0x7F, 0x80, 0x81, 0xFF, 0x7FFF, 0x8000, 0xFFFF,
        0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFE, 0xFFFFFFFF, 0x12345680]


def _inputs():
    out = []
    for i, a in enumerate(EDGE):
        for j, x in enumerate(EDGE):
            out.append((a, x, EDGE[(i + j) % len(EDGE)], EDGE[(i * 7 + j) % len(EDGE)]))
    return out


def _translate(path_a, path_b, setcc_byte, name):
    a, b = bytes.fromhex(path_a), bytes.fromhex(path_b)
    # test ecx,ecx; jz B; A; jmp J; B: <b>; J: setcc bl; ret
    image = (bytes.fromhex("85c9") + bytes([0x74, len(a) + 2]) + a
             + bytes([0xEB, len(b)]) + b + bytes([0x0F, setcc_byte, 0xC3, 0xC3]))
    config._install([config.Section(".text", BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin="flag-join-runtime")
    db = {BASE: {"start": hex(BASE), "end": BASE + len(image), "name": name,
                 "_addr": BASE, "size": len(image)}}
    return FunctionTranslator(image, db).translate_function(BASE, db[BASE])


def test_joins_branch_like_the_x86_code():
    cc = shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
    if not cc:
        print("skipped: no C compiler")
        return
    saved = {k: os.environ.get(k) for k in ("RECOMP_LEAF_LOCALS", "RECOMP_REG_LOCALS")}
    os.environ.update(RECOMP_LEAF_LOCALS="0", RECOMP_REG_LOCALS="0")
    cases = []
    try:
        for pa, pb, conds in PAIRS:
            for cname in conds:
                name = f"case_{len(cases)}"
                code = _translate(SETTERS[pa][0], SETTERS[pb][0], CONDS[cname][0], name)
                assert not re.search(r"_flags /\* set", code), code
                cases.append((name, pa, pb, cname, code))
    finally:
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
    inputs = _inputs()
    src = ["#include \"recomp_types.h\"", "#include <stdio.h>",
           "RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi;",
           "volatile int g_gil_contended; void recomp_preempt(void) {}"]
    src += [c[4] for c in cases]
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
    for name, pa, pb, cname, _ in cases:
        for a, c, d, b in inputs:
            setter = pa if c != 0 else pb
            want = CONDS[cname][1](SETTERS[setter][1](a, c, d, b))
            assert got[k] == str(want), (cname, setter, hex(a), hex(c), hex(d), hex(b),
                                         got[k], want)
            k += 1
    assert k == len(got)


if __name__ == "__main__":
    test_joins_branch_like_the_x86_code()
    print("ok")
