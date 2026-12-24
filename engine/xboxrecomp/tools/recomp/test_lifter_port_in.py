# SPDX-License-Identifier: MIT
"""in al, dx: D3D's vblank interrupt reads the TV encoder's field pin from port 0x80C0.

As a no-op it left al as it was, so D3D's field never turned and an XMV movie that waits for the even field did not
start (Futurama: a black screen after New Game). The runtime answers by port; it gets al to give back for a port it
does not know.
"""

from tools.recomp.disasm import Instruction, Operand
from tools.recomp.lifter import Lifter, _EFLAGS_PRESERVE


def _in(dst, raw):
    insn = Instruction(0x1000, 1, "in", f"{dst}, dx", raw)
    insn.operands = [Operand(type="reg", reg=dst), Operand(type="reg", reg="dx")]
    return insn


def test_in_al_dx_asks_the_runtime_by_port():
    body = "".join(Lifter().lift_instruction(_in("al", "ec")))
    assert "SET_LO8(eax, xbox_port_in8(LO16(edx), LO8(eax)));" in body
    assert "UNIMPL" not in body


def test_other_widths_stay_reported():
    body = "".join(Lifter().lift_instruction(_in("eax", "ed")))
    assert "UNIMPL" in body and "xbox_port_in8" not in body


def test_in_leaves_the_flags_alone():
    assert "in" in _EFLAGS_PRESERVE
