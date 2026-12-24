# SPDX-License-Identifier: MIT
"""SSE/SSE2/MMX forms the GoF port found lifting to RECOMP_UNIMPL or to a silent comment, checked by running the
lifted C against answers taken from the Intel SDM (Vol. 2) definitions.

- cmpps/cmpss: all eight predicates (imm8[2:0]: EQ_OQ, LT_OS, LE_OS, UNORD_Q, NEQ_UQ, NLT_US, NLE_US, ORD_Q), the
  alias spellings capstone prints (cmpnleps, cmpltss, ...) and the raw three-operand form. cmpss writes lane 0 only.
- ldmxcsr/stmxcsr: a per-thread MXCSR word (reset value 0x1F80). For a game lifted with SSE_FZ=1, FZ (with UM masked)
  flushes tiny results of add/sub/mul/div ss/ps (tiny after rounding with an unbounded exponent) to a signed zero, and
  those ops give x86 NaNs; otherwise FZ is stored, not applied, and logged once per process. DAZ is not on the
  Pentium III; rounding control and exceptions are not applied.
- NaNs from sqrt/rsqrt/rcp and the opt-in ops: a NaN source quieted, else the default QNaN 0xFFC00000.
- movdqa/movdqu, paddw/psubw/pmulhuw/psraw on xmm (word lanes), pxor/pand/pandn/por on xmm (were a bare comment).
- sqrtps/rsqrtps/rcpps on all four lanes (the lane-0-only form left lanes 1-3 stale). rsqrtps/rcpps follow the SDM's
  special cases (denormal source as 0.0, +-0 -> +-inf, rcp's tiny results flushed to 0.0); otherwise the exact value is
  used: the Pentium III's 12-bit estimate precision is not modelled.
- MMX pmulhuw.

No answer here comes from running x86 code: each is computed from the SDM's description of the operation.
"""
import math
import os
import shutil
import struct
import subprocess
import tempfile
import unittest

from .disasm import BasicBlock, Instruction, Operand
from .lifter import Lifter, lift_basic_block

HEADER_DIR = os.path.join(os.path.dirname(__file__), "..", "..", "templates", "runtime")
MEMORY_LAYOUT_C = os.path.join(os.path.dirname(__file__), "..", "..", "src", "kernel", "xbox_memory_layout.c")


def _insn(m, ops, address=0x1000):
    insn = Instruction(address, 4, m, "", "")
    insn.operands = list(ops)
    return insn


def _lift(m, *ops):
    return Lifter().lift_instruction(_insn(m, ops))


def _lift_fz(m, *ops):
    """Lifted for a game that opts in to MXCSR.FZ (lift.env SSE_FZ=1, recomp --sse-fz)."""
    lifter = Lifter()
    lifter.sse_fz = True
    return lifter.lift_instruction(_insn(m, ops))


def _reg(name):
    return Operand(type="reg", reg=name)


def _imm(v):
    return Operand(type="imm", imm=v)


def _mem(base="eax", disp=0, size=16):
    return Operand(type="mem", mem_base=base, mem_disp=disp, mem_size=size)


def f2u(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def u2f(u):
    return struct.unpack("<f", struct.pack("<I", u))[0]


def f32(x):
    """Round a double to the nearest single (IEEE, round to nearest even), overflow to infinity."""
    if math.isnan(x) or math.isinf(x):
        return x
    try:
        return struct.unpack("<f", struct.pack("<f", x))[0]
    except OverflowError:
        return math.copysign(math.inf, x)


NAN, SNAN, NNAN = 0x7FC00000, 0x7F800001, 0xFFC00000
INF, NINF = 0x7F800000, 0xFF800000
FLOATS = [0x00000000, 0x80000000, f2u(1.0), f2u(-1.0), f2u(2.5), NAN, SNAN, INF, NINF, 0x00000001, 0x7F7FFFFF,
          f2u(-2.5)]

# SDM Vol. 2, CMPPS, Table 3-1 (imm8[2:0]): the result for (a, b), or for an unordered pair.
PREDICATES = [
    ("eq", lambda a, b: a == b, False), ("lt", lambda a, b: a < b, False), ("le", lambda a, b: a <= b, False),
    ("unord", lambda a, b: False, True), ("neq", lambda a, b: a != b, True), ("nlt", lambda a, b: not a < b, True),
    ("nle", lambda a, b: not a <= b, True), ("ord", lambda a, b: True, False),
]


def cmp_mask(pred, ua, ub):
    _name, ordered, unordered = PREDICATES[pred]
    a, b = u2f(ua), u2f(ub)
    if math.isnan(a) or math.isnan(b):
        return 0xFFFFFFFF if unordered else 0
    return 0xFFFFFFFF if ordered(a, b) else 0


def is_nan_bits(u):
    return (u & 0x7F800000) == 0x7F800000 and (u & 0x007FFFFF) != 0


class _Program:
    """Tables compiled into one C program. Each table is one lifted instruction run over rows of inputs: the row's
    words go into the input lvalues (registers, guest memory), the lifted lines run, the output words are printed."""

    def __init__(self):
        self.blocks, self.expected = [], []

    def table(self, lifted, inputs, outputs, rows, nan_ok=False, pre=()):
        text = "\n".join(lifted)
        assert "RECOMP_UNIMPL" not in text and not text.lstrip().startswith("/*"), text
        data = ", ".join("{" + ", ".join(f"0x{v:08X}u" for v in ins) + "}" for ins, _ in rows)
        sets = " ".join(f"{lv} = t[r][{j}];" for j, lv in enumerate(inputs))
        fmt = " ".join(["%08x"] * len(outputs))
        self.blocks.append(
            f"{{ static const uint32_t t[][{len(inputs)}] = {{{data}}};\n"
            f"for (unsigned r = 0; r < {len(rows)}u; r++) {{ {' '.join(pre)} {sets}\n{text}\n"
            f'printf("{fmt}\\n", ' + ", ".join(f"(unsigned)({o})" for o in outputs) + "); } }")
        for _ins, want in rows:
            self.expected.append((list(want), nan_ok, text))

    def run(self, test, flags=()):
        cc = shutil.which("clang") or shutil.which("cc")
        if not cc:
            test.skipTest("no C compiler")
        src = "\n".join([
            '#include "recomp_types.h"', "#include <stdio.h>",
            "RECOMP_TLS RecompCpu g_recomp_cpu; int g_recomp_mxcsr_fz_warned;",
            "volatile int g_gil_contended; void recomp_preempt(void) {}",
            'void recomp_unimpl(const char *t, uint32_t va) { (void)t; printf("UNIMPL %08x\\n", va); }',
            "static uint8_t mem[0x1000]; ptrdiff_t g_xbox_mem_offset;",
            "int main(void) { g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)mem;",
            *self.blocks, "return 0; }"])
        with tempfile.TemporaryDirectory() as tmp:
            c_path, exe = os.path.join(tmp, "t.c"), os.path.join(tmp, "t")
            with open(c_path, "w") as fh:
                fh.write(src)
            r = subprocess.run([cc, "-O1", "-w", *flags, "-DRECOMP_GENERATED_CODE", "-I", HEADER_DIR, c_path, "-o",
                                exe, "-lm"], capture_output=True, text=True)
            test.assertEqual(r.returncode, 0, r.stderr[-3000:])
            run = subprocess.run([exe], capture_output=True, text=True)
            test.assertEqual(run.returncode, 0, run.stderr[-3000:])
            out = run.stdout.splitlines()
            self.stderr = run.stderr
        test.assertEqual(len(out), len(self.expected))
        for line, (want, nan_ok, text) in zip(out, self.expected):
            got = [int(w, 16) for w in line.split()]
            for i, (g, w) in enumerate(zip(got, want)):
                if nan_ok and is_nan_bits(w):
                    # The NaN's sign and payload are the host's (ARM: default NaN 0x7FC00000; x86: the
                    # indefinite 0xFFC00000). Only "it is a NaN" is checked.
                    test.assertTrue(is_nan_bits(g), f"{text}: word {i}: {g:08x} is not a NaN")
                else:
                    test.assertEqual(g, w, f"{text}: word {i}: got {g:08x}, want {w:08x}")
        return self.stderr


def _lanes(reg):
    return [f"{reg}.u[{i}]" for i in range(4)]


def _mem_words(addr, n=4):
    return [f"MEM32(0x{addr + 4 * i:X}u)" for i in range(n)]


def _words_to_u32(words):
    return [words[2 * i] | (words[2 * i + 1] << 16) for i in range(4)]


def _chunks(pairs, n=4):
    for i in range(0, len(pairs), n):
        chunk = pairs[i:i + n]
        while len(chunk) < n:
            chunk.append((0, 0))
        yield chunk


PAIRS = [(a, b) for a in FLOATS for b in FLOATS]


class ComparePredicateTest(unittest.TestCase):
    def test_packed_alias_and_raw_forms_match_the_sdm_table(self):
        p = _Program()
        for pred, (name, _o, _u) in enumerate(PREDICATES):
            for m, extra in ((f"cmp{name}ps", ()), ("cmpps", (_imm(pred),))):
                for src_mem in (False, True):
                    src = _mem("eax") if src_mem else _reg("xmm1")
                    rows = [([x for x, _ in c] + [y for _, y in c], [cmp_mask(pred, x, y) for x, y in c])
                            for c in _chunks(list(PAIRS))]
                    p.table(_lift(m, _reg("xmm0"), src, *extra),
                            _lanes("xmm0") + (_mem_words(0x100) if src_mem else _lanes("xmm1")),
                            _lanes("xmm0"), rows, pre=["eax = 0x100u;"])
        p.run(self)

    def test_scalar_forms_write_lane_zero_and_keep_lanes_one_to_three(self):
        p = _Program()
        keep = [0x11111111, 0x22222222, 0x33333333]
        for pred, (name, _o, _u) in enumerate(PREDICATES):
            for m, extra in ((f"cmp{name}ss", ()), ("cmpss", (_imm(pred),))):
                for src_mem in (False, True):
                    src = _mem("eax", 4, size=4) if src_mem else _reg("xmm3")
                    srcs = ["MEM32(0x104u)"] if src_mem else ["xmm3.u[0]", "xmm3.u[1]"]
                    rows = [([a] + keep + [b] + ([] if src_mem else [0xDEADBEEF]), [cmp_mask(pred, a, b)] + keep)
                            for a, b in PAIRS]
                    p.table(_lift(m, _reg("xmm2"), src, *extra), _lanes("xmm2") + srcs, _lanes("xmm2"), rows,
                            pre=["eax = 0x100u;"])
        p.run(self)

    def test_reserved_predicate_bits_are_not_guessed(self):
        # imm8[7:3] are reserved for the legacy SSE encoding (capstone prints the raw form only for imm8 > 7).
        for m in ("cmpps", "cmpss"):
            text = " ".join(_lift(m, _reg("xmm1"), _reg("xmm2"), _imm(9)))
            self.assertIn("RECOMP_UNIMPL", text)

    def test_compares_do_not_touch_eflags(self):
        # cmp; cmpnleps; ldmxcsr; movdqa; jne: the jne still answers the cmp.
        insns = [_insn("cmp", [_reg("eax"), _reg("ebx")], 0x1000),
                 _insn("cmpnleps", [_reg("xmm0"), _reg("xmm1")], 0x1002),
                 _insn("ldmxcsr", [_mem("esp", 4, size=4)], 0x1005),
                 _insn("movdqa", [_reg("xmm2"), _reg("xmm0")], 0x1009),
                 _insn("jne", [_imm(0x2000)], 0x100D)]
        insns[-1].jump_target = 0x2000
        out, _ = lift_basic_block(Lifter(), BasicBlock(start=0x1000, instructions=insns))
        text = "\n".join(out)
        self.assertIn("if (CMP_NE(_fa, _fb))", text)
        self.assertNotIn("_flags", text)


class MxcsrTest(unittest.TestCase):
    def test_store_returns_what_was_loaded(self):
        p = _Program()
        rows = [([v], [v]) for v in (0x1F80, 0x9FC0, 0x7F80, 0x0000FFFF)]
        p.table(_lift("ldmxcsr", _mem("esp", 8, size=4)) + _lift("stmxcsr", _mem("esp", 0x10, size=4)),
                ["MEM32(0x208u)"], ["MEM32(0x210u)"], rows, pre=["esp = 0x200u;"])
        p.run(self)

    def test_each_thread_starts_at_the_reset_value(self):
        # SDM Vol. 1 10.2.3.3: MXCSR is 0x1F80 after reset (all exceptions masked, round to nearest, FZ/DAZ off).
        with open(MEMORY_LAYOUT_C, encoding="utf-8") as fh:
            src = fh.read()
        block = src[src.index("RECOMP_TLS RecompCpu g_recomp_cpu = {"):]
        block = block[:block.index("};")]
        self.assertIn(".r_mxcsr = 0x1F80u", block)


# Flush-to-zero. SDM Vol. 1 10.2.3.3: with MXCSR.FZ (bit 15) set and the underflow exception masked (UM, bit 11), a
# tiny (denormal) result is returned as a zero with the sign of the true result; with UM unmasked FZ is ignored.
# DAZ (bit 6): SDM Vol. 1 10.2.3.4 and 11.6.3: introduced with SSE2 on the Pentium 4 / Xeon; on earlier IA-32
# processors bit 6 is reserved (MXCSR_MASK bit 6 clear; setting it raises #GP). The Xbox CPU is a Pentium III-class
# Celeron (SSE only), so a set bit 6 must not change any result here (the #GP itself is not modelled).
FZ_MXCSR = [(0x1F80, False), (0x9F80, True), (0x9780, False), (0x1FC0, False), (0x9FC0, True)]
P2 = lambda e: f2u(2.0 ** e)                                        # noqa: E731
N2 = lambda e: f2u(-(2.0 ** e))                                     # noqa: E731
FZ_CASES = [   # (a, b) pairs; the golden answer below rounds the exact result itself
    (0x00800001, 0x00800000), (0x80800000, 0x80800001), (0x80800001, 0x80800000),  # sub: +-2^-149 (denormal)
    (P2(-70), P2(-70)), (N2(-70), P2(-70)), (P2(-126), f2u(4.0)), (N2(-126), f2u(4.0)),
    (f2u(1.5), f2u(2.0)), (P2(-126), P2(-126)), (0x00000001, P2(100)), (f2u(3.0), f2u(3.0)),
    # Tininess is judged after rounding with an unbounded exponent (SDM Vol. 1 4.9.1.5 and 11.5.2.5: "the magnitude
    # of the rounded result ... with unbounded exponent" below 2^-126). FLT_MIN * (1 - 2^-24) = 2^-126 - 2^-150 is
    # exact in 24 bits, so it is tiny and FZ flushes it, though the bounded rounding gives FLT_MIN (0x00800000).
    (0x00800000, 0x3F7FFFFF), (0x80800000, 0x3F7FFFFF),
    # (1 + 2^-23) * (2^-126 - 2^-149) = 2^-126 (1 - 2^-46): rounds to 2^-126 even with an unbounded exponent: not
    # tiny, kept as FLT_MIN.
    (0x3F800001, 0x007FFFFF),
    (P2(-100), f2u(3.0)),                                       # a quotient that is not exact in any precision
]
FZ_NAN_CASES = [   # only the opt-in helpers promise x86 NaNs
    (INF, INF), (0x00000000, INF), (0x00000000, 0x00000000), (INF, NINF),
    (0x7FC12345, f2u(1.0)), (f2u(1.0), 0xFFC54321), (0x7F812345, f2u(1.0)), (f2u(1.0), 0x7F812345),
    (0x7FC11111, 0x7FC22222), (0x7F811111, 0x7FC22222), (0x7FC11111, 0x7F822222),
]
FZ_OPS = {"add": lambda a, b: a + b, "sub": lambda a, b: a - b, "mul": lambda a, b: a * b, "div": lambda a, b: a / b}


def _round24_unbounded(q):
    """q (a nonzero Fraction) rounded to 24 significant bits, ties to even, with no exponent limit."""
    from fractions import Fraction
    sign, q = (-1 if q < 0 else 1), abs(q)
    e = q.numerator.bit_length() - q.denominator.bit_length()
    if Fraction(2) ** e > q:
        e -= 1                                                   # now 2^e <= q < 2^(e+1)
    unit = Fraction(2) ** (e - 23)
    n = q / unit
    k = n.numerator // n.denominator
    rem = n - k
    if rem > Fraction(1, 2) or (rem == Fraction(1, 2) and k % 2):
        k += 1
    return sign * k * unit


def _fz_golden(op, ua, ub, fz):
    """SSE add/sub/mul/div from the SDM. A denormal source is used as is (no DAZ on the Pentium III)."""
    from fractions import Fraction
    if is_nan_bits(ua) or is_nan_bits(ub):                       # first NaN source, quieted
        return _quiet(ua if is_nan_bits(ua) else ub)
    a, b = u2f(ua), u2f(ub)
    if op == "div" and b == 0:
        if a == 0:
            return INDEFINITE
        return INF if (ua ^ ub) >> 31 == 0 else NINF
    r = FZ_OPS[op](a, b)
    if math.isnan(r):
        return INDEFINITE                                         # inf - inf, 0 * inf, inf / inf
    if math.isinf(a) or math.isinf(b) or r == 0:
        return f2u(f32(r))
    q = FZ_OPS[op](Fraction(a), Fraction(b))
    if fz and abs(_round24_unbounded(q)) < Fraction(2) ** -126:
        return 0x80000000 if q < 0 else 0                          # FZ: a zero with the sign of the true result
    return f2u(f32(float(q)))                                      # IEEE single rounding (bounded exponent)


class FlushToZeroTest(unittest.TestCase):
    def _rows(self, op, mxcsr, fz, nans=True):
        cases = FZ_CASES + (FZ_NAN_CASES if nans else [])
        return [([mxcsr, a, b], [_fz_golden(op, a, b, fz)]) for a, b in cases]

    def test_recomp_and_regen_take_the_option(self):
        import sys
        root = os.path.join(os.path.dirname(__file__), "..", "..")
        r = subprocess.run([sys.executable, "-m", "tools.recomp", "--help"], cwd=root, capture_output=True, text=True)
        self.assertIn("--sse-fz", r.stdout, r.stderr)
        with open(os.path.join(root, "..", "tools", "regen.sh"), encoding="utf-8") as fh:
            regen = fh.read()
        self.assertIn('[ "${SSE_FZ:-0}" = "1" ]', regen)
        self.assertIn("--sse-fz", regen)

    def test_opt_in_lift_text(self):
        self.assertEqual(_lift_fz("mulss", _reg("xmm0"), _reg("xmm1")),
                         ["xmm0.f[0] = recomp_ss_mul(xmm0.f[0], xmm1.f[0]); /* mulss */"])
        self.assertEqual(_lift_fz("addps", _reg("xmm0"), _reg("xmm1")), ["xmm0 = XMM_ADD_FZ(xmm0, xmm1); /* addps */"])

    def test_scalar_forms(self):
        p = _Program()
        ld = _lift_fz("ldmxcsr", _mem("esi", size=4))
        for op in FZ_OPS:
            for mxcsr, fz in FZ_MXCSR:
                p.table(ld + _lift_fz(op + "ss", _reg("xmm1"), _reg("xmm2")), ["MEM32(0x300u)", "xmm1.u[0]",
                        "xmm2.u[0]"], ["xmm1.u[0]"], self._rows(op, mxcsr, fz), pre=["esi = 0x300u;"])
        p.run(self)

    def test_packed_forms_all_lanes(self):
        p = _Program()
        ld = _lift_fz("ldmxcsr", _mem("esi", size=4))
        for op in FZ_OPS:
            for mxcsr, fz in FZ_MXCSR:
                for a, b in FZ_CASES + FZ_NAN_CASES:
                    lanes = [(a, b), (b, a), (a, a), (b, b)]
                    want = [_fz_golden(op, x, y, fz) for x, y in lanes]
                    p.table(ld + _lift_fz(op + "ps", _reg("xmm1"), _reg("xmm2")),
                            ["MEM32(0x300u)"] + _lanes("xmm1") + _lanes("xmm2"), _lanes("xmm1"),
                            [([mxcsr] + [x for x, _ in lanes] + [y for _, y in lanes], want)], pre=["esi = 0x300u;"])
        p.run(self)

    def test_off_by_default_lifts_as_before_and_does_not_flush(self):
        # A game that did not opt in: the scalar ops lift exactly as before FZ existed, the packed ones call the
        # helpers without the FZ branch, and a set FZ changes no result.
        self.assertEqual(_lift("mulss", _reg("xmm0"), _reg("xmm1")), ["xmm0.f[0] = xmm0.f[0] * xmm1.f[0]; /* mulss */"])
        self.assertEqual(_lift("addps", _reg("xmm0"), _reg("xmm1")), ["xmm0 = XMM_ADD(xmm0, xmm1); /* addps */"])
        self.assertNotIn("_FZ", "".join(_lift("divps", _reg("xmm0"), _reg("xmm1"))))
        p = _Program()
        ld = _lift("ldmxcsr", _mem("esi", size=4))
        for op in FZ_OPS:
            p.table(ld + _lift(op + "ss", _reg("xmm1"), _reg("xmm2")), ["MEM32(0x300u)", "xmm1.u[0]", "xmm2.u[0]"],
                    ["xmm1.u[0]"], self._rows(op, 0x9F80, False, nans=False), pre=["esi = 0x300u;"])
            p.table(ld + _lift(op + "ps", _reg("xmm1"), _reg("xmm2")), ["MEM32(0x300u)"] + _lanes("xmm1") +
                    _lanes("xmm2"), _lanes("xmm1"),
                    [([0x9F80, a, a, a, a, b, b, b, b], [_fz_golden(op, a, b, False)] * 4) for a, b in FZ_CASES],
                    pre=["esi = 0x300u;"])
        p.table(ld + _lift("stmxcsr", _mem("esi", 4, size=4)), ["MEM32(0x300u)"], ["MEM32(0x304u)"],
                [([0x9F80], [0x9F80]), ([0x1F80], [0x1F80])], pre=["esi = 0x300u;"])
        p.run(self)

    def test_off_logs_once_when_the_title_sets_fz(self):
        p = _Program()
        ld = _lift("ldmxcsr", _mem("esi", size=4))
        p.table(ld, ["MEM32(0x300u)"], ["MEM32(0x300u)"], [([0x1F80], [0x1F80]), ([0x9F80], [0x9F80]),
                                                            ([0x9F80], [0x9F80])], pre=["esi = 0x300u;"])
        err = p.run(self)
        self.assertEqual(err.count("title sets MXCSR.FZ; lift with SSE_FZ=1 to apply it"), 1, err)
        self.assertEqual(_lift_fz("ldmxcsr", _mem("esi", size=4)), ["recomp_ldmxcsr(MEM32(esi)); /* ldmxcsr */"])

    def test_off_warning_is_once_per_process_not_per_file(self):
        # Two lifted files each run an FZ-setting ldmxcsr: one line in all. The flag lives in the runtime
        # (xbox_memory_layout.c), not in a static of the header inline.
        cc = shutil.which("clang") or shutil.which("cc")
        if not cc:
            self.skipTest("no C compiler")
        ld = "\n".join(_lift("ldmxcsr", _mem("esi", size=4)))
        unit = ('#include "recomp_types.h"\nvoid f@(void) { esi = 0x300u; MEM32(0x300u) = 0x9F80u;\n' + ld + "\n}\n")
        main = ('#include "recomp_types.h"\nRECOMP_TLS RecompCpu g_recomp_cpu; int g_recomp_mxcsr_fz_warned;\n'
                "volatile int g_gil_contended; void recomp_preempt(void) {}\n"
                "void recomp_unimpl(const char *t, uint32_t va) { (void)t; (void)va; }\n"
                "static uint8_t mem[0x1000]; ptrdiff_t g_xbox_mem_offset;\nvoid f1(void); void f2(void);\n"
                "int main(void) { g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)mem; f1(); f2(); f1(); return 0; }\n")
        with tempfile.TemporaryDirectory() as tmp:
            srcs = []
            for name, text in (("a.c", unit.replace("@", "1")), ("b.c", unit.replace("@", "2")), ("m.c", main)):
                srcs.append(os.path.join(tmp, name))
                with open(srcs[-1], "w") as fh:
                    fh.write(text)
            exe = os.path.join(tmp, "t")
            r = subprocess.run([cc, "-O1", "-w", "-DRECOMP_GENERATED_CODE", "-I", HEADER_DIR, *srcs, "-o", exe, "-lm"],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            run = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(run.stderr.count("title sets MXCSR.FZ"), 1, run.stderr)
        with open(MEMORY_LAYOUT_C, encoding="utf-8") as fh:
            self.assertIn("int g_recomp_mxcsr_fz_warned;", fh.read())

    def test_flush_is_per_thread_state_reset_off(self):
        # The cached FZ flag starts clear with the reset MXCSR, and stmxcsr still returns the loaded word.
        with open(MEMORY_LAYOUT_C, encoding="utf-8") as fh:
            src = fh.read()
        block = src[src.index("RECOMP_TLS RecompCpu g_recomp_cpu = {"):]
        self.assertIn(".r_sse_fz = 0u", block[:block.index("};")])
        p = _Program()
        p.table(_lift_fz("ldmxcsr", _mem("esi", size=4)) + _lift_fz("stmxcsr", _mem("esi", 4, size=4)), ["MEM32(0x300u)"],
                ["MEM32(0x304u)", "g_sse_fz"], [([0x9F80], [0x9F80, 1]), ([0x9780], [0x9780, 0]),
                                                 ([0x1FC0], [0x1FC0, 0])], pre=["esi = 0x300u;"])
        p.run(self)


W_A = [0x0000, 0x0001, 0x7FFF, 0x8000, 0xFFFF, 0x1234, 0xFFFE, 0x8001]
W_B = [0x0001, 0xFFFF, 0x0001, 0x8000, 0xFFFF, 0xF00D, 0x0002, 0x7FFF]


def _sar16(v, count):
    s = v - 0x10000 if v & 0x8000 else v
    return (s >> min(count, 15)) & 0xFFFF


class XmmWordOpsTest(unittest.TestCase):
    def _binary(self, p, m, fn):
        rows = [(_words_to_u32(a) + _words_to_u32(b), _words_to_u32([fn(x, y) & 0xFFFF for x, y in zip(a, b)]))
                for a, b in ((W_A, W_B), (W_B, W_A), (W_A, W_A))]
        p.table(_lift(m, _reg("xmm4"), _reg("xmm5")), _lanes("xmm4") + _lanes("xmm5"), _lanes("xmm4"), rows)
        p.table(_lift(m, _reg("xmm4"), _mem("ecx")), _lanes("xmm4") + _mem_words(0x300), _lanes("xmm4"), rows,
                pre=["ecx = 0x300u;"])

    def test_paddw_psubw_wrap_without_saturation(self):
        p = _Program()
        self._binary(p, "paddw", lambda x, y: x + y)
        self._binary(p, "psubw", lambda x, y: x - y)
        p.run(self)

    def test_pmulhuw_is_the_unsigned_high_word(self):
        p = _Program()
        self._binary(p, "pmulhuw", lambda x, y: (x * y) >> 16)
        p.run(self)

    def test_psraw_fills_with_the_sign_for_counts_above_fifteen(self):
        p = _Program()
        for count in (0, 1, 4, 15, 16, 255):
            p.table(_lift("psraw", _reg("xmm1"), _imm(count)), _lanes("xmm1"), _lanes("xmm1"),
                    [(_words_to_u32(W_A), _words_to_u32([_sar16(x, count) for x in W_A]))])
        # The count is the whole low quadword of the source (its high quadword is ignored).
        rows = [(_words_to_u32(W_A) + [lo, hi, 7, 7], _words_to_u32([_sar16(x, lo | (hi << 32)) for x in W_A]))
                for lo, hi in ((3, 0), (15, 0), (16, 0), (0, 1), (5, 0xFFFFFFFF))]
        p.table(_lift("psraw", _reg("xmm1"), _reg("xmm2")), _lanes("xmm1") + _lanes("xmm2"), _lanes("xmm1"), rows)
        p.table(_lift("psraw", _reg("xmm1"), _mem("edx")), _lanes("xmm1") + _mem_words(0x400), _lanes("xmm1"),
                rows, pre=["edx = 0x400u;"])
        p.run(self)


BITS_A = [0xF0F0F0F0, 0x12345678, 0xFFFFFFFF, 0x00000000]
BITS_B = [0xFF00FF00, 0x87654321, 0x0F0F0F0F, 0xFFFFFFFF]


class XmmBitwiseAndMovesTest(unittest.TestCase):
    def test_integer_bitwise_forms(self):
        p = _Program()
        ops = {"pxor": lambda a, b: a ^ b, "pand": lambda a, b: a & b,
               "pandn": lambda a, b: ~a & b & 0xFFFFFFFF, "por": lambda a, b: a | b}
        for m, fn in ops.items():
            rows = [(BITS_A + BITS_B, [fn(a, b) for a, b in zip(BITS_A, BITS_B)])]
            p.table(_lift(m, _reg("xmm6"), _reg("xmm7")), _lanes("xmm6") + _lanes("xmm7"), _lanes("xmm6"), rows)
            p.table(_lift(m, _reg("xmm6"), _mem("esi", 0x10)), _lanes("xmm6") + _mem_words(0x510), _lanes("xmm6"),
                    rows, pre=["esi = 0x500u;"])
        p.table(_lift("pxor", _reg("xmm7"), _reg("xmm7")), _lanes("xmm7"), _lanes("xmm7"), [(BITS_A, [0] * 4)])
        p.run(self)

    def test_movdqa_movdqu_move_sixteen_bytes(self):
        p = _Program()
        for m, addr in (("movdqa", 0x600), ("movdqu", 0x603)):
            p.table(_lift(m, _reg("xmm0"), _reg("xmm1")), _lanes("xmm1") + _lanes("xmm0"), _lanes("xmm0"),
                    [(BITS_A + BITS_B, BITS_A)])
            p.table(_lift(m, _reg("xmm3"), _mem("edi")), _mem_words(addr) + _lanes("xmm3"), _lanes("xmm3"),
                    [(BITS_B + BITS_A, BITS_B)], pre=[f"edi = 0x{addr:X}u;"])
            p.table(_lift(m, _mem("edi", 0x20), _reg("xmm3")), _lanes("xmm3"), _mem_words(addr + 0x20),
                    [(BITS_A, BITS_A)], pre=[f"edi = 0x{addr:X}u;"])
        p.run(self)

    def test_unaligned_packed_accesses_are_defined_c(self):
        # movdqu/movups and every packed m128 operand may be unaligned in the guest. The helpers access it through a
        # type of alignment 1: no misaligned uint32_t dereference (UBSan's alignment check traps one). The harness
        # itself touches memory byte by byte. The guest's own alignment faults
        # (movdqa/movaps on an unaligned address raise #GP on the console) are not modelled.
        def mem_bytes(addr, n):
            return [f"MEM8(0x{addr + i:X}u)" for i in range(n)]

        def split(words):
            return [(w >> (8 * k)) & 0xFF for w in words for k in range(4)]

        p = _Program()
        for addr in (0x601, 0x602, 0x603):
            pre = [f"edi = 0x{addr:X}u;"]
            for m in ("movdqu", "movups", "movdqa"):
                p.table(_lift(m, _reg("xmm3"), _mem("edi")), mem_bytes(addr, 16), _lanes("xmm3"),
                        [(split(BITS_B), BITS_B)], pre=pre)
                p.table(_lift(m, _mem("edi"), _reg("xmm3")), _lanes("xmm3"), mem_bytes(addr, 16),
                        [(BITS_A, split(BITS_A))], pre=pre)
            p.table(_lift("pxor", _reg("xmm6"), _mem("edi")), _lanes("xmm6") + mem_bytes(addr, 16), _lanes("xmm6"),
                    [(BITS_A + split(BITS_B), [a ^ b for a, b in zip(BITS_A, BITS_B)])], pre=pre)
            p.table(_lift("movlps", _reg("xmm2"), _mem("edi", size=8)), _lanes("xmm2") + mem_bytes(addr, 8),
                    _lanes("xmm2"), [(BITS_A + split(BITS_B[:2]), BITS_B[:2] + BITS_A[2:])], pre=pre)
            p.table(_lift("movhps", _mem("edi", size=8), _reg("xmm2")), _lanes("xmm2"), mem_bytes(addr, 8),
                    [(BITS_A, split(BITS_A[2:]))], pre=pre)
        p.run(self, flags=("-fsanitize=alignment", "-fno-sanitize-recover=all"))
        p.run(self, flags=("-DRECOMP_MEM_VOLATILE=", "-fsanitize=alignment", "-fno-sanitize-recover=all"))

    def test_pcmpgtd_on_xmm_is_not_a_silent_comment(self):
        self.assertIn("RECOMP_UNIMPL", " ".join(_lift("pcmpgtd", _reg("xmm0"), _reg("xmm1"))))


ROOT_INPUTS = [f2u(4.0), f2u(2.0), f2u(0.25), 0x00000000, 0x80000000, f2u(-1.0), INF, NINF, NAN, 0x00000001,
               0x7F7FFFFF, f2u(3.0), 0x807FFFFF, f2u(2.0 ** 126), f2u(-(2.0 ** 126)), f2u(1.5 * 2.0 ** 125),
               0x7F812345, 0xFFC54321, f2u(-4.0), 0x80000001]
# NaNs, SDM Vol. 1 4.8.3.5 / Table 4-7 and 11.5.2.1: a NaN source comes back as a QNaN (an SNaN gets bit 22 set,
# payload and sign kept); an invalid operation with no NaN source returns the default QNaN, 0xFFC00000 (the "real
# indefinite"). The host's own default NaN (ARM: 0x7FC00000) must not leak out of these helpers.
INDEFINITE = 0xFFC00000


def _quiet(u):
    return u | 0x00400000


def _is_zero_or_subnormal(u):
    return (u & 0x7F800000) == 0


def _sqrt(u):
    x = u2f(u)
    if is_nan_bits(u):
        return _quiet(u)
    if x < 0:
        return INDEFINITE
    return f2u(f32(math.sqrt(x)))          # -0.0 -> -0.0 (math.sqrt keeps the sign of zero)


def _rcp(u):
    """SDM RCPPS: a denormal source is treated as 0.0 of its sign; 1/+-0 = +-inf; tiny results are flushed to 0.0 of
    the operand's sign (here |x| >= 2^126, which takes in FLT_MAX); otherwise the exact quotient (the console's
    12-bit estimate is not modelled)."""
    x = u2f(u)
    sign = u >> 31
    if is_nan_bits(u):
        return _quiet(u)
    if _is_zero_or_subnormal(u):
        return NINF if sign else INF
    if abs(x) >= 2.0 ** 126:                # also +-inf -> +-0
        return 0x80000000 if sign else 0
    return f2u(f32(1.0 / x))


def _rsqrt(u):
    """SDM RSQRTPS: a denormal source is treated as 0.0 of its sign; +-0 -> +-inf; a negative source -> NaN;
    +inf -> +0; otherwise the exact 1/sqrt (rounded twice, as 1.0f / sqrtf: the estimate is not modelled)."""
    x = u2f(u)
    if is_nan_bits(u):
        return _quiet(u)
    if _is_zero_or_subnormal(u):
        return NINF if u >> 31 else INF
    if x < 0:
        return INDEFINITE
    if math.isinf(x):
        return 0
    return f2u(f32(1.0 / f32(math.sqrt(x))))


class PackedRootTest(unittest.TestCase):
    def test_all_four_lanes(self):
        p = _Program()
        for m, fn in (("sqrtps", _sqrt), ("rsqrtps", _rsqrt), ("rcpps", _rcp)):
            rows = [(ROOT_INPUTS[i:i + 4], [fn(u) for u in ROOT_INPUTS[i:i + 4]])
                    for i in range(0, len(ROOT_INPUTS), 4)]
            p.table(_lift(m, _reg("xmm0"), _reg("xmm1")), _lanes("xmm1"), _lanes("xmm0"), rows, nan_ok=False,
                    pre=["xmm0 = XMM_ZERO();"])
            p.table(_lift(m, _reg("xmm0"), _mem("ebx")), _mem_words(0x700), _lanes("xmm0"), rows, nan_ok=False,
                    pre=["ebx = 0x700u;", "xmm0 = XMM_ZERO();"])
        p.run(self)

    def test_scalar_forms_have_the_same_special_cases(self):
        # rsqrtss/rcpss: lane 0 from the source's low float, lanes 1-3 of the destination kept.
        p = _Program()
        keep = [0x11111111, 0x22222222, 0x33333333]
        for m, fn in (("rsqrtss", _rsqrt), ("rcpss", _rcp)):
            rows = [([u] + keep, [fn(u)] + keep) for u in ROOT_INPUTS]
            p.table(_lift(m, _reg("xmm0"), _reg("xmm1")), ["xmm1.u[0]", "xmm0.u[1]", "xmm0.u[2]", "xmm0.u[3]"],
                    _lanes("xmm0"), rows, nan_ok=False, pre=["xmm0 = XMM_ZERO();"])
            p.table(_lift(m, _reg("xmm0"), _mem("ebx", size=4)), ["MEM32(0x700u)", "xmm0.u[1]", "xmm0.u[2]",
                                                                    "xmm0.u[3]"],
                    _lanes("xmm0"), rows, nan_ok=False, pre=["ebx = 0x700u;", "xmm0 = XMM_ZERO();"])
        p.run(self)


class MmxPmulhuwTest(unittest.TestCase):
    def test_unsigned_high_word(self):
        p = _Program()
        a, b = W_A[:4], W_B[4:]
        want = [(x * y) >> 16 for x, y in zip(a, b)]
        p.table(_lift("pmulhuw", _reg("mm0"), _reg("mm3")), ["mm0.ud[0]", "mm0.ud[1]", "mm3.ud[0]", "mm3.ud[1]"],
                ["mm0.ud[0]", "mm0.ud[1]"],
                [(_words_to_u32(a + [0] * 4)[:2] + _words_to_u32(b + [0] * 4)[:2], _words_to_u32(want + [0] * 4)[:2])])
        p.run(self)


if __name__ == "__main__":
    unittest.main()
