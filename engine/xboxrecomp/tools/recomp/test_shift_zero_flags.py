"""A shift or rotate by CL whose count masks to 0 leaves every flag as the instruction before left it.

The lift answers a branch after `shl eax, cl` in the shift's own form: ZF from _fa, SF from _fas, CF from _cf. When
CL & 31 is 0 at run time the shift writes none of them, so they still hold the previous setter's snapshot -- which,
after a cmp or a test, is an operand, not a result: `cmp edx, ebx; shl eax, cl; je` read "edx == 0" where x86 reads
"edx == ebx". This compiles `<setter>; <shift> eax, cl; setcc bl / jcc` and runs it over counts 0, 32 and 64 (masked
to 0) and 1, 5, 31, 33, against a model of the x86 flags.

Skips itself if no C compiler is on PATH.
"""
import os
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
M32 = 0xFFFFFFFF


def _sub(w, a, b):
    m = (1 << w) - 1
    a, b = a & m, b & m
    r = (a - b) & m
    return dict(C=int(a < b), Z=int(r == 0), S=r >> (w - 1), O=(((a ^ b) & (a ^ r)) >> (w - 1)) & 1)


def _add(w, a, b):
    m = (1 << w) - 1
    a, b = a & m, b & m
    r = (a + b) & m
    return dict(C=int(a + b > m), Z=int(r == 0), S=r >> (w - 1), O=(((a ^ r) & (b ^ r)) >> (w - 1)) & 1)


def _logic(r):
    r &= M32
    return dict(C=0, O=0, Z=int(r == 0), S=r >> 31)


# The setter before the shift, on edx/ebx (the shift works on eax with cl): bytes, flags of (eax, ecx, edx, ebx).
SETTERS = {
    "cmp edx,ebx": ("39da", lambda a, c, d, b: _sub(32, d, b)),
    "test edx,ebx": ("85da", lambda a, c, d, b: _logic(d & b)),
    "add edx,ebx": ("01da", lambda a, c, d, b: _add(32, d, b)),
    "sub dl,bl": ("28da", lambda a, c, d, b: _sub(8, d, b)),
    "or edx,ebx": ("09da", lambda a, c, d, b: _logic(d | b)),
}


def _shl(a, n):
    r = (a << n) & M32
    return dict(C=(a >> (32 - n)) & 1, Z=int(r == 0), S=r >> 31)


def _shr(a, n):
    r = a >> n
    return dict(C=(a >> (n - 1)) & 1, Z=int(r == 0), S=r >> 31)


def _sar(a, n):
    s = a - (1 << 32) if a >> 31 else a
    r = (s >> n) & M32
    return dict(C=(s >> (n - 1)) & 1, Z=int(r == 0), S=r >> 31)


def _rol(a, n):
    r = ((a << n) | (a >> (32 - n))) & M32
    return dict(C=r & 1)


SHIFTS = {   # bytes, flags it sets for a count 1..31; a rotate leaves ZF and SF alone (only CF is asked of it)
    "shl eax,cl": ("d3e0", _shl),
    "shr eax,cl": ("d3e8", _shr),
    "sar eax,cl": ("d3f8", _sar),
    "rol eax,cl": ("d3c0", _rol),
}

CONDS = {   # setcc opcode byte, x86 condition
    "sete": (0x94, lambda f: f["Z"]),
    "setne": (0x95, lambda f: 1 - f["Z"]),
    "sets": (0x98, lambda f: f["S"]),
    "setns": (0x99, lambda f: 1 - f["S"]),
    "setb": (0x92, lambda f: f["C"]),
    "setae": (0x93, lambda f: 1 - f["C"]),
    "setbe": (0x96, lambda f: f["C"] | f["Z"]),
    "seta": (0x97, lambda f: int(not (f["C"] or f["Z"]))),
}
JCCS = {"jz": (0x74, lambda f: f["Z"]), "jc": (0x72, lambda f: f["C"]), "js": (0x78, lambda f: f["S"])}

COUNTS = [0, 32, 64, 1, 5, 31, 33]
VALUES = [0, 1, 2, 0x7F, 0x80, 0xFF, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFE, 0xFFFFFFFF, 0x12345680]


def _inputs():
    out = []
    for i, a in enumerate(VALUES):
        for j, d in enumerate(VALUES):
            for n in COUNTS:
                out.append((a, n, d, VALUES[(i * 5 + j) % len(VALUES)]))
    return out


def _translate(image, name):
    config._install([config.Section(".text", BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin="shift-zero-flags")
    db = {BASE: {"start": hex(BASE), "end": BASE + len(image), "name": name, "_addr": BASE, "size": len(image)}}
    t = FunctionTranslator(image, db)
    return t.translate_function(BASE, db[BASE]), t


def _cases():
    cases = []
    for sname, (sbytes, _) in SETTERS.items():
        for hname, (hbytes, _) in SHIFTS.items():
            pre = bytes.fromhex(sbytes) + bytes.fromhex(hbytes)
            conds = ["setb", "setae"] if hname.startswith("rol") else list(CONDS)
            for cname in conds:     # <setter>; <shift>; setcc bl; ret
                cases.append((sname, hname, cname, CONDS[cname][1],
                              pre + bytes([0x0F, CONDS[cname][0], 0xC3])))
            for jname in (["jc"] if hname.startswith("rol") else list(JCCS)):
                # <setter>; <shift>; jcc T; mov bl, 0; ret; T: mov bl, 1; ret
                cases.append((sname, hname, jname, JCCS[jname][1],
                              pre + bytes([JCCS[jname][0], 0x03, 0xB3, 0x00, 0xC3, 0xB3, 0x01, 0xC3])))
    return cases


def _want(sname, hname, cond, a, n, d, b):
    prev = SETTERS[sname][1](a, n, d, b)
    k = n & 31
    if k == 0:
        return cond(prev)
    f = dict(prev)
    f.update(SHIFTS[hname][1](a, k))
    return cond(f)


def _with_env(fn):
    saved = {k: os.environ.get(k) for k in ("RECOMP_LEAF_LOCALS", "RECOMP_REG_LOCALS")}
    os.environ.update(RECOMP_LEAF_LOCALS="0", RECOMP_REG_LOCALS="0")
    try:
        return fn()
    finally:
        for k, v in saved.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v


def test_lift_names_the_kept_flags():
    """The lift keeps the setter's flags behind a zero-count test, and says so in the C."""
    code, t = _with_env(lambda: _translate(bytes.fromhex("39da" "d3e0") + bytes([0x74, 0x01, 0xC3, 0xC3]), "z"))
    assert "a count of 0 keeps the cmp's flags" in code, code
    assert t.shift_zero_kept == 1 and not t.shift_zero_misses


def test_no_reader_no_keep():
    """A shift whose flags nothing reads gets no extra code."""
    code, t = _with_env(lambda: _translate(bytes.fromhex("39da" "d3e0" "85c0") + bytes([0x74, 0x01, 0xC3, 0xC3]),
                                           "n"))
    assert "keeps the" not in code, code
    assert t.shift_zero_kept == 0
    # An inc after the shift owns ZF and SF again; only a CF reader still reads the shift's (or the one before).
    code, t = _with_env(lambda: _translate(bytes.fromhex("39da" "d3e0" "42") + bytes([0x74, 0x01, 0xC3, 0xC3]),
                                           "i"))
    assert "keeps the" not in code and t.shift_zero_kept == 0, code
    code, t = _with_env(lambda: _translate(bytes.fromhex("39da" "d3e0" "42") + bytes([0x72, 0x01, 0xC3, 0xC3]),
                                           "c"))
    assert "a count of 0 keeps the cmp's flags" in code and t.shift_zero_kept == 1, code


def test_zero_count_shift_keeps_the_previous_flags():
    cc = shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
    if not cc:
        print("skipped: no C compiler")
        return
    cases = _cases()
    codes = _with_env(lambda: [_translate(c[4], f"case_{k}")[0] for k, c in enumerate(cases)])
    inputs = _inputs()
    src = ["#include \"recomp_types.h\"", "#include <stdio.h>",
           "RECOMP_TLS RecompCpu g_recomp_cpu;",
           "volatile int g_gil_contended; void recomp_preempt(void) {}"]
    src += codes
    src.append("static const uint32_t in[][4] = {" + ",".join("{%du,%du,%du,%du}" % v for v in inputs) + "};")
    src.append("typedef void (*fn)(void); static const fn f[] = {"
               + ",".join(f"case_{k}" for k in range(len(cases))) + "};")
    src.append("int main(void) { for (unsigned k = 0; k < sizeof f / sizeof *f; k++)"
               " for (unsigned i = 0; i < sizeof in / sizeof *in; i++) {"
               " g_eax = in[i][0]; g_ecx = in[i][1]; g_edx = in[i][2]; g_ebx = in[i][3];"
               " g_esp = 0x1000; f[k](); putchar('0' + (g_ebx & 0xFF)); } return 0; }")
    with tempfile.TemporaryDirectory() as tmp:
        c_path, exe = os.path.join(tmp, "t.c"), os.path.join(tmp, "t")
        with open(c_path, "w") as fh:
            fh.write("\n".join(src))
        subprocess.run([cc, "-O2", "-w", "-DRECOMP_GENERATED_CODE", "-I", HEADER_DIR, c_path, "-o", exe],
                       check=True)
        got = subprocess.run([exe], check=True, capture_output=True, text=True).stdout
    k, bad = 0, []
    for sname, hname, cname, cond, _ in cases:
        for a, n, d, b in inputs:
            want = _want(sname, hname, cond, a, n, d, b)
            if got[k] != str(want) and len(bad) < 12:
                bad.append((sname, hname, cname, hex(a), n, hex(d), hex(b), got[k], want))
            k += 1
    assert k == len(got)
    assert not bad, bad


def test_long_jump_chain():
    """A CL shift followed by 1,100 jumps to the next one and a setcc: the flag walk keeps no Python recursion."""
    chain = b"".join(bytes([0xEB, 0x00]) for _ in range(1100))     # jmp to the next instruction
    code, t = _with_env(lambda: _translate(bytes.fromhex("39da" "d3e0") + chain + bytes.fromhex("0f94c3" "c3"),
                                           "j"))
    assert t.shift_zero_kept == 1, code[:400]


def _run(image, inputs):
    """Lift image as one function, run it for each (eax, ecx, edx, ebx), return BL of each."""
    cc = shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
    if not cc:
        return None
    code = _with_env(lambda: _translate(image, "case_x")[0])
    src = ["#include \"recomp_types.h\"", "#include <stdio.h>", "RECOMP_TLS RecompCpu g_recomp_cpu;",
           "volatile int g_gil_contended; void recomp_preempt(void) {}", "ptrdiff_t g_xbox_mem_offset;", code,
           "static const uint32_t in[][4] = {" + ",".join("{%du,%du,%du,%du}" % v for v in inputs) + "};",
           "int main(void) { for (unsigned i = 0; i < sizeof in / sizeof *in; i++) {"
           " g_eax = in[i][0]; g_ecx = in[i][1]; g_edx = in[i][2]; g_ebx = in[i][3]; g_edi = 0x2000;"
           " g_esp = 0x1000; case_x(); putchar('0' + (g_ebx & 0xFF)); } return 0; }"]
    with tempfile.TemporaryDirectory() as tmp:
        c_path, exe = os.path.join(tmp, "t.c"), os.path.join(tmp, "t")
        with open(c_path, "w") as fh:
            fh.write("\n".join(src))
        subprocess.run([cc, "-O2", "-w", "-DRECOMP_GENERATED_CODE", "-I", HEADER_DIR, c_path, "-o", exe],
                       check=True)
        return subprocess.run([exe], check=True, capture_output=True, text=True).stdout


def test_keep_reads_snapshots_not_registers():
    """Review cases (2026-12-21): a kept CF is the one bt captured, not edx read again after a mov; a ZF that the
    setter has (repe scasb with ECX 0 keeps the cmp's) is kept even when SF is not."""
    # bt edx, 0; mov edx, 0; rol eax, cl; setb bl; ret -- EDX = 1, CL = 0: CF = 1
    got = _run(bytes.fromhex("0fbae200" "ba00000000" "d3c0" "0f92c3" "c3"), [(5, 0, 1, 0), (5, 32, 0, 0)])
    if got is not None:
        assert got == "10", got
    # cmp edx, ebx; repe scasb; shl eax, cl; sete bl; ret -- ECX = 0: no compare, no shift: ZF of the cmp
    got = _run(bytes.fromhex("39da" "f3ae" "d3e0" "0f94c3" "c3"), [(7, 0, 1, 1), (7, 0, 1, 2)])
    if got is not None:
        assert got == "10", got



def test_keep_at_a_join_of_two_widths():
    """Review case (NFSU2, 2026-12-21): `cmp edx, ebx` on one path and `cmp dl, bl` on the other join before
    `shl eax, cl; sets bl`. The join's width marker has no SF; the keep asks for it like a reader does, so the join
    materializes its flags and a count of 0 reads the SF of the compare that ran."""
    # test ch, ch; jz L1; cmp edx, ebx; jmp L2; L1: cmp dl, bl; L2: shl eax, cl; sets bl; ret
    image = bytes.fromhex("84ed" "7404" "39da" "eb02" "38da" "d3e0" "0f98c3" "c3")
    got = _run(image, [(7, 0x000, 1, 2),             # CH 0: cmp dl, bl = 0xFF, SF 1; CL 0
                       (7, 0x100, 1, 2),             # CH 1: cmp edx, ebx = -1, SF 1; CL 0
                       (7, 0x100, 2, 1),             # SF 0
                       (0x40000000, 0x101, 2, 1),    # CL 1: the shift's SF, 1
                       (1, 0x101, 2, 1)])            # 0
    if got is not None:
        assert got == "11010", got

if __name__ == "__main__":
    test_lift_names_the_kept_flags()
    test_no_reader_no_keep()
    test_zero_count_shift_keeps_the_previous_flags()
    test_keep_reads_snapshots_not_registers()
    print("ok")
