"""Compiled checks of divide, multiply-flag and shift/rotate forms against their x86 results (review of the 2026-12-20
audit).

- `div`/`idiv` read the divisor once, before EAX/EDX change: `idiv eax` and a divisor addressed through EAX used the
  quotient as the divisor of the remainder. The 8- and 16-bit forms divide AX / DX:AX. A zero divisor or a quotient
  that does not fit (x86 #DE) is reported through recomp_div_fault and gives quotient 0 and remainder = the dividend's
  low part, which is what an arm64 udiv/sdiv gave before (it does not trap), with no undefined C on the way.
- `mul`/`imul` set CF = OF = "the product does not fit the destination" at every width, where a branch reads them.
- shifts and rotates whose count masks to zero leave the destination and the flag snapshot alone; `shld`/`shrd` at
  16 bits take a count of 16 (the result is the source); `rol`/`ror` give CF.
- narrow `shl` does not shift a promoted signed int.

Every program here is built with UBSan and no recovery; if the UBSan build fails the test fails (no silent fallback).
"""

import os
import shutil
import subprocess
import tempfile
import unittest

from .disasm import BasicBlock, Instruction, Operand
from .lifter import Lifter, _make_condition, lift_basic_block

PRELUDE = r"""
#include <stdint.h>
#include <stdio.h>
#define LO8(r)  ((uint8_t)((r) & 0xFF))
#define HI8(r)  ((uint8_t)(((r) >> 8) & 0xFF))
#define LO16(r) ((uint16_t)((r) & 0xFFFF))
#define SET_LO8(r, v)  ((r) = ((r) & 0xFFFFFF00u) | ((uint32_t)(uint8_t)(v)))
#define SET_HI8(r, v)  ((r) = ((r) & 0xFFFF00FFu) | (((uint32_t)(uint8_t)(v)) << 8))
#define SET_LO16(r, v) ((r) = ((r) & 0xFFFF0000u) | ((uint32_t)(uint16_t)(v)))
static _Alignas(8) uint8_t g_mem[64];
#define MEM8(a)  (*(uint8_t *)(g_mem + ((a) & 63)))
#define MEM16(a) (*(uint16_t *)(g_mem + ((a) & 62)))
#define MEM32(a) (*(uint32_t *)(g_mem + ((a) & 60)))
static inline uint8_t ROL8(uint8_t v, unsigned n) { n &= 31; n &= 7; return n ? (uint8_t)((v << n) | (v >> (8 - n))) : v; }
static inline uint8_t ROR8(uint8_t v, unsigned n) { n &= 31; n &= 7; return n ? (uint8_t)((v >> n) | (v << (8 - n))) : v; }
static inline uint16_t ROL16(uint16_t v, unsigned n) { n &= 31; n &= 15; return n ? (uint16_t)((v << n) | (v >> (16 - n))) : v; }
static inline uint16_t ROR16(uint16_t v, unsigned n) { n &= 31; n &= 15; return n ? (uint16_t)((v >> n) | (v << (16 - n))) : v; }
static inline uint32_t ROL32(uint32_t v, unsigned n) { n &= 31; return n ? (v << n) | (v >> (32 - n)) : v; }
static inline uint32_t ROR32(uint32_t v, unsigned n) { n &= 31; return n ? (v >> n) | (v << (32 - n)) : v; }
static int faults;
static void recomp_div_fault(uint32_t va) { (void)va; faults++; }
static uint32_t _fa, _fb;
static int32_t _fas, _fbs;
static int _cf;
static const uint32_t VS[] = {0u, 1u, 2u, 3u, 5u, 7u, 0x7Fu, 0x80u, 0x81u, 0xFFu, 0x100u, 0x7FFFu, 0x8000u, 0x8001u,
                              0xFFFFu, 0x10000u, 0x12345678u, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFF80u, 0xFFFF8000u,
                              0xFFFFFFFEu, 0xFFFFFFFFu, 0xDEADBEEFu};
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


def _imm(v):
    return Operand(type="imm", imm=v)


def _mem(base, size):
    return Operand(type="mem", mem_base=base, mem_size=size)


class DivShiftSemanticsTest(unittest.TestCase):
    def setUp(self):
        if not _cc():
            self.skipTest("no C compiler on PATH")

    def _run(self, body):
        with tempfile.TemporaryDirectory() as tmp:
            src = os.path.join(tmp, "t.c")
            exe = os.path.join(tmp, "t")
            with open(src, "w") as f:
                f.write(PRELUDE + body)
            # No -fwrapv: the lifted statements must be defined C on their own. No fallback without UBSan either.
            flags = ["-O1", "-w", "-fsanitize=undefined", "-fno-sanitize-recover=undefined"]
            r = subprocess.run([_cc(), *flags, src, "-o", exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, "UBSan build failed:\n" + r.stderr[-2000:] + "\n" + body)
            r = subprocess.run([exe], capture_output=True, text=True)
            return r.returncode, r.stdout + r.stderr

    def _sweep(self, stmt, check, pre=""):
        """stmt over every pair of VS values in (eax, edx/ebx/ecx); check must hold after, e0/d0/b0/c0 = inputs."""
        body = r"""
int main(void) {
    for (unsigned i = 0; i < NV; i++) for (unsigned j = 0; j < NV; j++) {
        uint32_t e0 = VS[i], d0 = VS[j] ^ 0xA5A5A5A5u, b0 = VS[j], c0 = VS[j];
        uint32_t eax = e0, edx = d0, ebx = b0, ecx = c0;
        int f0;
        (void)ebx; (void)ecx;
        faults = 0; _cf = 7; _fa = 0x5555u; _fas = 0x5555;
        PRE
        f0 = faults;
        STMT
        if (!(CHECK)) {
            printf("FAIL e0=%08X d0=%08X b0=%08X -> eax=%08X edx=%08X ebx=%08X _cf=%d _fa=%X faults=%d\n",
                   e0, d0, b0, eax, edx, ebx, _cf, _fa, faults);
            return 1;
        }
        (void)f0;
    }
    printf("OK\n");
    return 0;
}
"""
        rc, out = self._run(body.replace("STMT", stmt).replace("CHECK", check).replace("PRE", pre))
        self.assertEqual(rc, 0, f"{out}\n  stmt: {stmt}")
        self.assertIn("OK", out)

    # ---- div / idiv ----

    # Reference: x86 result, or "fault" with quotient 0 and remainder = the dividend's low part.
    DIV_REF = {
        ("div", 4): ("uint64_t n = ((uint64_t)d0 << 32) | e0; uint32_t v = DV;"
                     " int bad = v == 0 || (n >> 32) >= v;"
                     " uint32_t q = v ? (uint32_t)(n / v) : 0, r = v ? (uint32_t)(n % v) : (uint32_t)n;"
                     " uint32_t xe = q, xd = r;"),
        ("idiv", 4): ("int64_t n = (int64_t)(((uint64_t)d0 << 32) | e0); int32_t v = (int32_t)DV;"
                      " int64_t q = v == 0 ? 0 : v == -1 ? (int64_t)(0 - (uint64_t)n) : n / v;"
                      " int64_t r = v == 0 ? n : v == -1 ? 0 : n % v;"
                      " int bad = v == 0 || q > INT32_MAX || q < INT32_MIN;"
                      " uint32_t xe = (uint32_t)q, xd = (uint32_t)r;"),
        ("div", 2): ("uint32_t n = ((d0 & 0xFFFFu) << 16) | (e0 & 0xFFFFu); uint32_t v = (uint16_t)DV;"
                     " uint32_t q = v ? n / v : 0, r = v ? n % v : n; int bad = v == 0 || q > 0xFFFFu;"
                     " uint32_t xe = (e0 & 0xFFFF0000u) | (uint16_t)q, xd = (d0 & 0xFFFF0000u) | (uint16_t)r;"),
        ("idiv", 2): ("int64_t n = (int32_t)(((d0 & 0xFFFFu) << 16) | (e0 & 0xFFFFu)); int64_t v = (int16_t)DV;"
                      " int64_t q = v ? n / v : 0, r = v ? n % v : n; int bad = v == 0 || q > 32767 || q < -32768;"
                      " uint32_t xe = (e0 & 0xFFFF0000u) | (uint16_t)q, xd = (d0 & 0xFFFF0000u) | (uint16_t)r;"),
        ("div", 1): ("uint32_t n = e0 & 0xFFFFu; uint32_t v = (uint8_t)DV;"
                     " uint32_t q = v ? n / v : 0, r = v ? n % v : n; int bad = v == 0 || q > 0xFFu;"
                     " uint32_t xe = (e0 & 0xFFFF0000u) | ((uint32_t)(uint8_t)r << 8) | (uint8_t)q, xd = d0;"),
        ("idiv", 1): ("int32_t n = (int16_t)(e0 & 0xFFFFu); int32_t v = (int8_t)DV;"
                      " int32_t q = v ? n / v : 0, r = v ? n % v : n; int bad = v == 0 || q > 127 || q < -128;"
                      " uint32_t xe = (e0 & 0xFFFF0000u) | ((uint32_t)(uint8_t)r << 8) | (uint8_t)q, xd = d0;"),
    }

    def _div_case(self, m, width, divisor_op, dv_expr):
        stmt = _lift(m, divisor_op)
        ref = self.DIV_REF[(m, width)].replace("DV", dv_expr)
        self._sweep(stmt, "1", pre="")  # compiles and runs under UBSan for every input
        check = "({ %s (eax == xe && edx == xd && (faults - f0) == bad); })" % ref
        self._sweep(stmt, check)

    def test_div_idiv_register_divisor_all_widths(self):
        for m in ("div", "idiv"):
            for width, reg, dv in ((4, "ebx", "b0"), (2, "bx", "b0"), (1, "bl", "b0"), (1, "bh", "(b0 >> 8)")):
                with self.subTest(m=m, width=width, reg=reg):
                    self._div_case(m, width, _reg(reg), dv)

    def test_div_idiv_divisor_is_eax_or_edx(self):
        """The divisor is read before the quotient is written (`idiv eax` used the quotient for the remainder)."""
        for m in ("div", "idiv"):
            for reg, dv in (("eax", "e0"), ("edx", "d0")):
                with self.subTest(m=m, reg=reg):
                    self._div_case(m, 4, _reg(reg), dv)
            with self.subTest(m=m, reg="ax"):
                self._div_case(m, 2, _reg("ax"), "e0")
            with self.subTest(m=m, reg="dx"):
                self._div_case(m, 2, _reg("dx"), "d0")
            with self.subTest(m=m, reg="al"):
                self._div_case(m, 1, _reg("al"), "e0")

    def test_div_divisor_in_memory_through_eax(self):
        """`div dword ptr [eax]`: the divisor's address is taken from EAX before EAX becomes the quotient."""
        stmt = _lift("div", _mem("eax", 4))
        body_pre = "MEM32(e0) = b0 | 1u; MEM32(e0 + 4) = 0xFFFFFFFFu;"
        ref = self.DIV_REF[("div", 4)].replace("DV", "(b0 | 1u)")
        self._sweep(stmt, "({ %s (eax == xe && edx == xd); })" % ref, pre=body_pre)

    # ---- mul / imul flags ----

    def test_mul_imul_carry_at_every_width(self):
        cases = {
            ("mul", "bl"): "(((uint32_t)(uint8_t)e0 * (uint8_t)b0) >> 8) != 0",
            ("mul", "bx"): "(((uint32_t)(uint16_t)e0 * (uint16_t)b0) >> 16) != 0",
            ("mul", "ebx"): "((((uint64_t)e0 * b0) >> 32) != 0)",
            ("imul", "bl"): "({ int32_t p = (int8_t)e0 * (int8_t)b0; p != (int8_t)p; })",
            ("imul", "bx"): "({ int32_t p = (int16_t)e0 * (int16_t)b0; p != (int16_t)p; })",
            ("imul", "ebx"): "({ int64_t p = (int64_t)(int32_t)e0 * (int32_t)b0; p != (int32_t)p; })",
        }
        for (m, reg), fits in cases.items():
            with self.subTest(m=m, reg=reg):
                self._sweep(_lift(m, _reg(reg), needs_cf=True), f"_cf == ({fits})")
        for ops, fits in (((_reg("ecx"), _reg("ebx")),
                           "({ int64_t p = (int64_t)(int32_t)c0 * (int32_t)b0; p != (int32_t)p; })"),
                          ((_reg("ecx"), _reg("ebx"), _imm(0x7FFF)),
                           "({ int64_t p = (int64_t)(int32_t)b0 * 0x7FFF; p != (int32_t)p; })"),
                          ((_reg("cx"), _reg("bx")),
                           "({ int32_t p = (int16_t)c0 * (int16_t)b0; p != (int16_t)p; })")):
            with self.subTest(form=len(ops)):
                self._sweep(_lift("imul", *ops, needs_cf=True), f"_cf == ({fits})")

    def test_mul_imul_carry_and_overflow_conditions(self):
        for m in ("mul", "imul"):
            for jcc, expect in (("jb", "_cf"), ("jnae", "_cf"), ("jae", "!_cf"), ("jnb", "!_cf"),
                                ("jo", "_cf"), ("jno", "!_cf")):
                with self.subTest(m=m, jcc=jcc):
                    cond = _make_condition(jcc, m, [_reg("ebx")])
                    self.assertIsNotNone(cond)
                    self.assertEqual(cond[0], expect)
            self.assertIsNone(_make_condition("je", m, [_reg("ebx")]))   # ZF is undefined after them

    def test_mul_without_live_flags_costs_nothing(self):
        self.assertNotIn("_cf", _lift("mul", _reg("ebx")))
        self.assertNotIn("_cf", _lift("imul", _reg("ecx"), _reg("ebx")))
        # A function that keeps _cf for something else: only the mul/imul whose flags are read computes them.
        for m, ops in (("mul", [_reg("ebx")]), ("imul", [_reg("ecx"), _reg("ebx")]), ("imul", [_reg("bl")])):
            insn = Instruction(0x1000, 2, m, "", "00")
            insn.operands = ops
            lifter = Lifter()
            lifter.needs_cf = True
            lifter.mul_flag_sites = set()
            self.assertNotIn("_cf", "\n".join(lifter.lift_instruction(insn)))
            lifter.mul_flag_sites = {0x1000}
            self.assertIn("_cf", "\n".join(lifter.lift_instruction(insn)))

    def test_branch_from_a_setter_without_kept_cf_reads_no_cf(self):
        # imul here, the jo in another block (a jump over a separate compare block): no _cf was computed or
        # declared, so the branch must not read it (review 2026-12-20).
        for m, ops in (("imul", [_reg("ecx"), _reg("ebx")]), ("mul", [_reg("ebx")]), ("rol", [_reg("eax"), _reg("cl")])):
            insn = Instruction(0x1000, 3, m, "", "00")
            insn.operands = ops
            lifter = Lifter()
            lifter.mul_flag_sites = set()
            _, state = lift_basic_block(lifter, BasicBlock(start=0x1000, instructions=[insn]))
            for jcc in ("jo", "jb", "jae"):
                j = Instruction(0x2000, 2, jcc, "0x3000", "00")
                j.operands = [_imm(0x3000)]
                out = "\n".join(lift_basic_block(lifter, BasicBlock(start=0x2000, instructions=[j]), flag_state=state)[0])
                self.assertNotIn("_cf", out, (m, jcc, out))

    def test_zero_count_shift_keeps_the_compare_for_the_branch(self):
        # cmp ebx, edx; shl eax, 32; je: the je reads the compare's ZF, not "eax == 0".
        cmp_ = Instruction(0x1000, 2, "cmp", "ebx, edx", "00")
        cmp_.operands = [_reg("ebx"), _reg("edx")]
        shl = Instruction(0x1002, 3, "shl", "eax, 0x20", "00")
        shl.operands = [_reg("eax"), _imm(32)]
        _, state = lift_basic_block(Lifter(), BasicBlock(start=0x1000, instructions=[cmp_, shl]))
        self.assertEqual(state[0], "cmp")

    def test_mul_flag_sites_are_the_ones_a_branch_reads(self):
        from .translator import FunctionTranslator

        def i(addr, m):
            return Instruction(addr, 2, m, "", "00")
        seq = [i(1, "imul"), i(2, "jo"), i(3, "mul"), i(4, "add"), i(5, "jb"), i(6, "mul"), i(7, "adc"),
               i(8, "imul"), i(9, "je")]
        self.assertEqual(FunctionTranslator._mul_flag_sites(seq), {1, 6})   # je reads ZF, undefined after imul
        # HP1 0xC655B: imul, then fcompi; the jb reads the FPU compare.
        seq = [i(1, "imul"), i(2, "fcompi"), i(3, "jb")]
        self.assertEqual(FunctionTranslator._mul_flag_sites(seq), set())
        self.assertFalse(FunctionTranslator._function_needs_cf(seq))
        # inc keeps CF (a jb after it reads the imul's) but sets OF (a jo reads the inc's).
        self.assertEqual(FunctionTranslator._mul_flag_sites([i(1, "imul"), i(2, "inc"), i(3, "jb")]), {1})
        self.assertEqual(FunctionTranslator._mul_flag_sites([i(1, "imul"), i(2, "inc"), i(3, "jo")]), set())
        # rol gives CF (not OF); a shift by an immediate 0 changes nothing.
        self.assertEqual(FunctionTranslator._mul_flag_sites([i(1, "rol"), i(2, "jb")]), {1})
        self.assertEqual(FunctionTranslator._mul_flag_sites([i(1, "rol"), i(2, "jo")]), set())
        z = Instruction(2, 3, "shl", "", "00")
        z.operands = [_reg("eax"), _imm(32)]
        self.assertEqual(FunctionTranslator._mul_flag_sites([i(1, "imul"), z, i(3, "jo")]), {1})
        self.assertTrue(FunctionTranslator._function_needs_cf([i(1, "imul"), z, i(3, "jo")]))
        # Read past a jump: rol; jmp L; cmp; L: jb (review 2026-12-20). And a path that ends unread.
        jmp = i(2, "jmp")
        jmp.jump_target = 4
        self.assertEqual(FunctionTranslator._mul_flag_sites([i(1, "rol"), jmp, i(3, "cmp"), i(4, "jb")]), {1})
        self.assertTrue(FunctionTranslator._function_needs_cf([i(1, "rol"), jmp, i(3, "cmp"), i(4, "jb")]))
        jmp.jump_target = 3
        self.assertEqual(FunctionTranslator._mul_flag_sites([i(1, "rol"), jmp, i(3, "cmp"), i(4, "jb")]), set())
        self.assertEqual(FunctionTranslator._mul_flag_sites([i(1, "imul"), i(2, "ret"), i(3, "jo")]), set())
        # A conditional jump that does not read them: both ways are followed.
        jne = i(2, "jne")
        jne.jump_target = 4
        self.assertEqual(FunctionTranslator._mul_flag_sites([i(1, "imul"), jne, i(3, "ret"), i(4, "jo")]), {1})
        # A loop back to itself ends.
        back = i(2, "jmp")
        back.jump_target = 1
        self.assertEqual(FunctionTranslator._mul_flag_sites([i(0, "nop"), i(1, "mov"), back]), set())

    # ---- shifts and rotates: count masked to zero ----

    def test_zero_count_leaves_destination_and_flags(self):
        for m in ("shl", "shr", "sar", "rol", "ror"):
            for reg, keep in (("eax", "e0"), ("al", "e0"), ("ax", "e0")):
                with self.subTest(m=m, reg=reg):
                    stmt = _lift(m, _reg(reg), _reg("cl"), needs_cf=True)
                    self._sweep(stmt, f"(c0 & 31u) || (eax == {keep} && _cf == 7 && _fa == 0x5555u)")

    def test_immediate_count_masked_to_zero_is_a_no_op(self):
        for m in ("shl", "shr", "sar", "rol", "ror"):
            with self.subTest(m=m):
                stmt = _lift(m, _reg("eax"), _imm(32), needs_cf=True)
                self._sweep(stmt, "eax == e0 && _cf == 7 && _fa == 0x5555u")

    def test_rotate_carry(self):
        for m, width, reg in (("rol", 32, "eax"), ("ror", 32, "eax"), ("rol", 8, "al"), ("ror", 16, "ax")):
            with self.subTest(m=m, reg=reg):
                mask = {8: "0xFFu", 16: "0xFFFFu", 32: "0xFFFFFFFFu"}[width]
                bit = "(eax & 1u)" if m == "rol" else f"((eax & {mask}) >> {width - 1})"
                stmt = _lift(m, _reg(reg), _reg("cl"), needs_cf=True)
                self._sweep(stmt, f"(c0 & 31u) ? _cf == (int){bit} : _cf == 7")

    def test_double_shift_16_bit_count_16(self):
        for m in ("shld", "shrd"):
            with self.subTest(m=m):
                stmt = _lift(m, _reg("ax"), _reg("bx"), _reg("cl"))
                self._sweep(stmt, "(c0 & 31u) != 16 || eax == ((e0 & 0xFFFF0000u) | (b0 & 0xFFFFu))")

    def test_narrow_shl_is_defined_c(self):
        """`shl al, cl` with any count, under UBSan without -fwrapv (the value used to promote to signed int)."""
        for reg, mask in (("al", "0xFFu"), ("ax", "0xFFFFu")):
            with self.subTest(reg=reg):
                stmt = _lift("shl", _reg(reg), _reg("cl"), needs_cf=True)
                self._sweep(stmt, f"(eax & {mask}) == (((e0 & {mask}) << (c0 & 31u)) & {mask})")
        stmt = _lift("shl", _mem("ebx", 1), _reg("cl"))
        self._sweep(stmt, "1", pre="MEM8(b0) = (uint8_t)e0;")


if __name__ == "__main__":
    unittest.main()
