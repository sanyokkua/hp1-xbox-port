# SPDX-License-Identifier: MIT
"""cpuid: the guest must see the Xbox's own CPU, not whatever its registers held.

A no-op cpuid leaves eax..edx as they were, so a feature check reads garbage and can take a code path the Xbox
never ran (FlatOut 2 is known to need "Pentium III, no SSE2"). The lifter asks the runtime (xbox_Cpuid) with the
leaf in eax and the subleaf in ecx, and takes all four registers back.
"""

from tools.recomp.disasm import Instruction
from tools.recomp.lifter import Lifter


def _cpuid():
    insn = Instruction(0x1000, 2, "cpuid", "", "0fa2")
    insn.operands = []
    return insn


def test_cpuid_calls_the_runtime_with_leaf_and_subleaf():
    body = "".join(Lifter().lift_instruction(_cpuid()))
    assert "xbox_Cpuid(eax, ecx," in body
    assert "UNIMPL" not in body


def test_cpuid_writes_all_four_registers():
    body = "".join(Lifter().lift_instruction(_cpuid()))
    for reg in ("eax = ", "ebx = ", "ecx = ", "edx = "):
        assert reg in body
