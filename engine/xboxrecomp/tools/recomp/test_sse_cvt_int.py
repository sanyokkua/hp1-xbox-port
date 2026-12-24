# SPDX-License-Identifier: MIT
"""Scalar single-to-int32 conversions (the Xbox CPU has no SSE2, so no double forms): each opcode emits the SSE_CVT_F2I helper
call, with mode 1 (truncate) for the cvtt forms and mode 0 (round) for the
others, written through the destination operand."""

import pytest

from .disasm import Instruction, Operand
from .lifter import Lifter


def _cvt(mnemonic, ops):
    insn = Instruction(0x1000, 4, mnemonic, "eax, xmm0", "f30f2dc0")
    insn.operands = ops
    return Lifter().lift_instruction(insn)


@pytest.mark.parametrize("mnemonic, trunc", [
    ("cvtss2si", 0), ("cvttss2si", 1)])
def test_register_source(mnemonic, trunc):
    ops = [Operand(type="reg", reg="eax"), Operand(type="reg", reg="xmm0")]
    assert _cvt(mnemonic, ops) == [f"eax = SSE_CVT_F2I(xmm0.f[0], {trunc}); /* {mnemonic} */"]


def test_memory_source_uses_the_sse_read():
    mem = Operand(type="mem", mem_base="esi", mem_disp=8, mem_size=4)
    out = _cvt("cvttss2si", [Operand(type="reg", reg="ecx"), mem])
    assert len(out) == 1
    assert out[0].startswith("ecx = SSE_CVT_F2I(MEMF(")
    assert out[0].endswith(", 1); /* cvttss2si */")


def test_without_two_operands_it_is_not_lowered():
    out = _cvt("cvtss2si", [Operand(type="reg", reg="eax")])
    assert "SSE_CVT_F2I" not in "\n".join(out)
