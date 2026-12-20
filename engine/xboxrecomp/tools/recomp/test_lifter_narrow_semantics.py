"""Compiled checks of four instruction forms against their x86 results (audit 2026-12-20).

Each case lifts one instruction with the lifter, compiles the statement with clang, runs it over a spread of inputs
and compares it with a reference that computes the x86 answer directly:

- `movsx r32, bp` / `movsx r32, sp`: sign-extended like every other 16-bit source. HP1 has `movsx eax, bp` at
  0x4294D (an index into a 16-bit table); it was lifted as a zero-extension.
- one-operand `mul` / `imul` with a byte or word operand: AX = AL * r8, DX:AX = AX * r16; the upper halves of EAX
  and EDX stay. HP1 has `imul dl` at 0x397A7 and 0x40041; it was lifted as EDX:EAX = EAX * DL (full EAX, DL not
  sign-extended, EDX overwritten).
- `shl` / `shr` by CL: the count is masked to 5 bits, so `shl eax, cl` with CL = 32 leaves EAX alone. Unmasked,
  C shifts a 32-bit value by 32 or more, which is undefined (HP1 has 180 shifts by CL).
- `idiv`: the 64-bit dividend EDX:EAX is built without left-shifting a negative signed value (undefined in C).
"""

import os
import shutil
import subprocess
import tempfile
import unittest

from .disasm import Instruction, Operand
from .lifter import Lifter

PRELUDE = r"""
#include <stdint.h>
#include <stdio.h>
#define LO8(r)  ((uint8_t)((r) & 0xFF))
#define HI8(r)  ((uint8_t)(((r) >> 8) & 0xFF))
#define LO16(r) ((uint16_t)((r) & 0xFFFF))
#define SX8(v)  ((uint32_t)(int32_t)(int8_t)(v))
#define SX16(v) ((uint32_t)(int32_t)(int16_t)(v))
#define ZX8(v)  ((uint32_t)(uint8_t)(v))
#define ZX16(v) ((uint32_t)(uint16_t)(v))
#define SET_LO8(r, v)  ((r) = ((r) & 0xFFFFFF00u) | ((uint32_t)(uint8_t)(v)))
#define SET_HI8(r, v)  ((r) = ((r) & 0xFFFF00FFu) | (((uint32_t)(uint8_t)(v)) << 8))
#define SET_LO16(r, v) ((r) = ((r) & 0xFFFF0000u) | ((uint32_t)(uint16_t)(v)))
static uint32_t _fa, _fb;
static int32_t _fas, _fbs;
static int _cf;
static void recomp_div_fault(uint32_t va) { (void)va; }
static const uint32_t VS[] = {0u, 1u, 2u, 3u, 0x7Fu, 0x80u, 0x81u, 0xFFu, 0x100u, 0x7FFFu, 0x8000u, 0x8001u,
                              0xFFFFu, 0x12345678u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFF80u, 0xFFFF8000u,
                              0xFFFFFFFFu, 0xDEADBEEFu};
#define NV (sizeof VS / sizeof VS[0])
"""


def _cc():
    return shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")


def _lift(mnemonic, *operands, needs_cf=False):
    insn = Instruction(0x1000, 2, mnemonic, "", "00")
    insn.operands = list(operands)
    lifter = Lifter()
    lifter.needs_cf = needs_cf
    return "\n".join(lifter.lift_instruction(insn))


def _reg(name):
    return Operand(type="reg", reg=name)


class NarrowSemanticsTest(unittest.TestCase):
    def setUp(self):
        if not _cc():
            self.skipTest("no C compiler on PATH")

    def _run(self, body):
        """Compile PRELUDE + body (a main) with UBSan; return (rc, output)."""
        with tempfile.TemporaryDirectory() as tmp:
            src = os.path.join(tmp, "t.c")
            exe = os.path.join(tmp, "t")
            with open(src, "w") as f:
                f.write(PRELUDE + body)
            # No -fwrapv (the lifted statements must be defined C on their own), and no plain fallback: a failed
            # UBSan build fails the test instead of quietly checking less.
            flags = ["-O1", "-w", "-fsanitize=undefined", "-fno-sanitize-recover=undefined"]
            r = subprocess.run([_cc(), *flags, src, "-o", exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, "UBSan build failed:\n" + r.stderr[-2000:] + "\n" + body)
            r = subprocess.run([exe], capture_output=True, text=True)
            return r.returncode, r.stdout + r.stderr

    def _sweep(self, stmt, check):
        """Run stmt for every pair of VS values in (eax, edx, ebx, ebp, esp, ecx); check is a C condition that
        must hold afterwards, with e0/d0/b0/p0/s0/c0 holding the inputs."""
        body = r"""
int main(void) {
    for (unsigned i = 0; i < NV; i++) for (unsigned j = 0; j < NV; j++) {
        uint32_t e0 = VS[i], d0 = VS[j] ^ 0xA5A5A5A5u, b0 = VS[j], p0 = VS[i] ^ 0x5A5A0000u, s0 = VS[j], c0 = VS[j];
        uint32_t eax = e0, edx = d0, ebx = b0, ebp = p0, esp = s0, ecx = c0;
        (void)ebx; (void)ebp; (void)esp; (void)ecx;
        STMT
        if (!(CHECK)) {
            printf("FAIL e0=%08X d0=%08X b0=%08X p0=%08X c0=%08X -> eax=%08X edx=%08X ebx=%08X _cf=%d\n",
                   e0, d0, b0, p0, c0, eax, edx, ebx, _cf);
            return 1;
        }
    }
    printf("OK\n");
    return 0;
}
"""
        rc, out = self._run(body.replace("STMT", stmt).replace("CHECK", check))
        self.assertEqual(rc, 0, f"{out}\n  stmt: {stmt}")
        self.assertIn("OK", out)

    # ---- movsx from bp / sp ----

    def test_movsx_bp_and_sp_sign_extend(self):
        for src, val in (("bp", "p0"), ("sp", "s0"), ("si", "b0")):
            with self.subTest(src=src):
                reg = {"bp": "ebp", "sp": "esp", "si": "esi"}[src]
                stmt = _lift("movsx", _reg("eax"), _reg(src)).replace(reg, "ebx" if src == "si" else reg)
                self._sweep(stmt, f"eax == (uint32_t)(int32_t)(int16_t)({val})")

    def test_movsx_bp_is_not_a_zero_extension(self):
        self.assertIn("SX16", _lift("movsx", _reg("eax"), _reg("bp")))
        self.assertIn("SX16", _lift("movsx", _reg("ecx"), _reg("sp")))

    # ---- one-operand mul / imul at byte and word width ----

    def test_imul_byte_register(self):
        stmt = _lift("imul", _reg("dl"))
        self._sweep(stmt, "eax == ((e0 & 0xFFFF0000u) | (uint16_t)((int)(int8_t)e0 * (int)(int8_t)d0))"
                          " && edx == d0")

    def test_mul_byte_register(self):
        stmt = _lift("mul", _reg("bl"))
        self._sweep(stmt, "eax == ((e0 & 0xFFFF0000u) | (uint16_t)((unsigned)(uint8_t)e0 * (uint8_t)b0))"
                          " && edx == d0")

    def test_imul_word_register(self):
        stmt = _lift("imul", _reg("bx"))
        self._sweep(stmt, "eax == ((e0 & 0xFFFF0000u) | (uint16_t)((int32_t)(int16_t)e0 * (int16_t)b0))"
                          " && edx == ((d0 & 0xFFFF0000u) | (uint16_t)((uint32_t)((int32_t)(int16_t)e0"
                          " * (int16_t)b0) >> 16))")

    def test_mul_word_register(self):
        stmt = _lift("mul", _reg("bx"))
        self._sweep(stmt, "eax == ((e0 & 0xFFFF0000u) | (uint16_t)((uint32_t)(uint16_t)e0 * (uint16_t)b0))"
                          " && edx == ((d0 & 0xFFFF0000u) | (uint16_t)(((uint32_t)(uint16_t)e0"
                          " * (uint16_t)b0) >> 16))")

    def test_dword_mul_and_imul_unchanged(self):
        self._sweep(_lift("mul", _reg("ebx")),
                    "(((uint64_t)edx << 32) | eax) == (uint64_t)e0 * b0")
        self._sweep(_lift("imul", _reg("ebx")),
                    "(int64_t)(((uint64_t)edx << 32) | eax) == (int64_t)(int32_t)e0 * (int32_t)b0")

    # ---- shl / shr by cl: the count is masked to 5 bits ----

    def test_shift_by_cl_masks_the_count(self):
        for m, op in (("shl", "<<"), ("shr", ">>")):
            with self.subTest(m=m, width=32):
                stmt = _lift(m, _reg("eax"), _reg("cl"), needs_cf=True)
                self._sweep(stmt, f"eax == (e0 {op} (c0 & 31u))")
            with self.subTest(m=m, width=8):
                stmt = _lift(m, _reg("al"), _reg("cl"), needs_cf=True)
                self._sweep(stmt, f"eax == ((e0 & 0xFFFFFF00u) | (uint8_t)((uint32_t)(uint8_t)e0 {op} (c0 & 31u)))")
            with self.subTest(m=m, width=16):
                stmt = _lift(m, _reg("ax"), _reg("cl"), needs_cf=True)
                self._sweep(stmt, f"eax == ((e0 & 0xFFFF0000u) | (uint16_t)((uint32_t)(uint16_t)e0 {op} (c0 & 31u)))")

    def test_shift_by_cl_carry(self):
        """CF is the last bit shifted out (count 1..width); a zero count leaves it."""
        self._sweep("_cf = 7;\n" + _lift("shl", _reg("eax"), _reg("cl"), needs_cf=True),
                    "(c0 & 31u) ? _cf == (int)((e0 >> (32 - (c0 & 31u))) & 1) : _cf == 7")
        self._sweep("_cf = 7;\n" + _lift("shr", _reg("eax"), _reg("cl"), needs_cf=True),
                    "(c0 & 31u) ? _cf == (int)((e0 >> ((c0 & 31u) - 1)) & 1) : _cf == 7")
        self._sweep("_cf = 7;\n" + _lift("shl", _reg("al"), _reg("cl"), needs_cf=True),
                    "!(c0 & 31u) ? _cf == 7 : (c0 & 31u) > 8 ? 1"
                    " : _cf == (int)(((uint8_t)e0 >> (8 - (c0 & 31u))) & 1)")

    def test_immediate_shift_counts_are_masked_in_the_lift(self):
        self.assertRegex(_lift("shl", _reg("eax"), Operand(type="imm", imm=33)), r"eax = eax << (0x)?1;")
        self.assertRegex(_lift("shr", _reg("eax"), Operand(type="imm", imm=4)), r"eax = eax >> (0x)?4;")

    # ---- idiv: the dividend without a signed left shift ----

    def test_idiv_dividend(self):
        stmt = _lift("idiv", _reg("ebx"))
        self.assertNotIn("(int64_t)(int32_t)edx << 32", stmt)
        body = r"""
int main(void) {
    static const int64_t N[] = {0, 1, -1, 7, -7, 1000000007LL, -1000000007LL, 0x7FFFFFFFLL, -0x80000000LL,
                                0x123456789LL, -0x123456789LL};
    static const int32_t D[] = {1, -1, 2, -2, 3, 7, -7, 0x10000, 0x7FFFFFFF, -0x7FFFFFFF - 1};
    for (unsigned i = 0; i < sizeof N / sizeof N[0]; i++) for (unsigned j = 0; j < sizeof D / sizeof D[0]; j++) {
        int64_t q = N[i] / D[j], r = N[i] % D[j];
        if (q > INT32_MAX || q < INT32_MIN) continue;        /* #DE on x86 */
        uint32_t eax = (uint32_t)(uint64_t)N[i], edx = (uint32_t)((uint64_t)N[i] >> 32), ebx = (uint32_t)D[j];
        STMT
        if (eax != (uint32_t)q || edx != (uint32_t)r) {
            printf("FAIL n=%lld d=%d eax=%08X edx=%08X\n", (long long)N[i], D[j], eax, edx);
            return 1;
        }
    }
    printf("OK\n");
    return 0;
}
"""
        rc, out = self._run(body.replace("STMT", stmt))
        self.assertEqual(rc, 0, f"{out}\n  stmt: {stmt}")


if __name__ == "__main__":
    unittest.main()
