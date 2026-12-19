"""
Self-check for flags reaching a loop head across a back edge.

Blocks are lifted in address order, so the predecessor on a back edge sits
after the block it jumps to and has no computed out-state on a first pass.
The join that decides what flag state a block inherits then sees an unknown
predecessor and gives up, which is safe -- and expensive, because the jcc at
the top of a counted loop is exactly that shape. It lifts to the `_flags`
fallback, a variable nothing ever assigns, so the branch is compiled as never
taken and the loop has no exit.

Shin Megami Tensei: Nine has one in its XMV decoder's row padding:

    mov eax, 0Bh
    sub eax, [ebp+20h]      ; sets ZF
  L:
    jz  done                ; <-- both predecessors set ZF from eax
    movq [edi], mm0
    add edi, edx
    dec eax                 ; sets ZF
    jmp L

Lifted with the fallback it stored eight bytes and advanced edi by sixteen
until it left mapped memory, taking the process with it. Settling the flag
state to a fixed point before emitting gives the jcc its comparison back.

The second property matters as much: when the predecessors genuinely
disagree, the fallback must stay. Inheriting the wrong flags is worse than
inheriting none, because the branch then looks right and goes the wrong way.
"""

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.recomp import config  # noqa: E402
from tools.recomp.translator import FunctionTranslator  # noqa: E402

BASE = 0x00010000


def _translate(image):
    config._install(
        [config.Section(".text", BASE, len(image), 0x0000, len(image), True)],
        entry_point=BASE, kernel_thunk_addr=BASE, origin="flag-join-test")
    db = {BASE: {"start": f"0x{BASE:08X}", "end": BASE + len(image),
                 "_addr": BASE, "size": len(image)}}
    return FunctionTranslator(image, db).translate_function(BASE, db[BASE])


def test_loop_head_inherits_flags_from_both_predecessors():
    #   +0  sub eax, ecx      ; sets ZF, falls through
    #   +2 L: jz  +9          ; back edge from +7 also sets ZF, from dec eax
    #   +4  inc edx
    #   +5  dec eax
    #   +6  jmp L
    #   +8  ret
    image = (b"\x29\xC8"          # sub eax, ecx
             b"\x74\x04"          # jz +4  -> ret at +8
             b"\x42"              # inc edx
             b"\x48"              # dec eax
             b"\xEB\xFA"          # jmp -6 -> the jz
             b"\xC3")             # ret
    code = _translate(image)
    assert "_flags" not in code.replace("int _flags = 0", ""), code
    assert "CMP_EQ" in code or "== 0" in code, code


def test_disagreeing_predecessors_write_their_own_flags():
    # Two predecessors reach the jz: one after `sub`, one after `inc`, whose
    # flags come from a different operand. Neither state may be inherited as
    # the other's; each path writes the ZF it computed, and the jz reads that.
    #   +0  sub eax, ecx
    #   +2  jc +2             -> the inc at +6
    #   +4  jmp +1            -> the jz at +7
    #   +6  inc edx           (falls through to the jz, different flag source)
    #   +7 L: jz +0
    #   +9  ret
    image = (b"\x29\xC8"          # sub eax, ecx
             b"\x72\x02"          # jc +2 -> +6
             b"\xEB\x01"          # jmp +1 -> +7
             b"\x42"              # inc edx
             b"\x74\x00"          # jz +0 -> +9
             b"\xC3")             # ret
    code = _translate(image)
    assert "_flags /*" not in code, code
    assert code.count("_ezf = ((_fa == 0)) ? 1 : 0") == 2, code
    assert "if (_ezf)" in code, code


def test_padding_after_a_jmp_is_not_a_path():
    # FlatOut 2 0x15FE94: a jne reached from a jge, and from `lea esi, [esi]`
    # padding after an unconditional jmp that nothing enters. The padding is
    # not a path; the jne reads the cmp's flags, not the `_flags` fallback.
    #   +0  cmp eax, ecx
    #   +2  jge +5            -> the jne at +B
    #   +4  mov eax, 1
    #   +9  jmp +2            -> the ret at +D
    #   +B L: (no padding needed: see below)
    image = (b"\x39\xC8"          # +0 cmp eax, ecx
             b"\x7D\x0A"          # +2 jge -> +E
             b"\xB8\x01\x00\x00\x00"  # +4 mov eax, 1
             b"\xEB\x08"          # +9 jmp -> +13
             b"\x8D\x76\x00"      # +B lea esi, [esi]   (padding, nothing enters it)
             b"\x75\x01"          # +E jne -> +11
             b"\x40"              # +10 inc eax
             b"\x40"              # +11 inc eax
             b"\x90"              # +12 nop
             b"\xC3")             # +13 ret
    code = _translate(image)
    assert "_flags /*" not in code, code


def test_fcomi_path_hands_its_flags_to_a_join():
    # FlatOut 2 0x1BD60: a jae reached from comiss paths and from an fcomi
    # path. Every path must hand over CF; none may leave the `_flags` fallback.
    #   +0  test eax, eax
    #   +2  jz +5             -> the fcomi at +9
    #   +4  comiss xmm0, xmm1
    #   +7  jmp +4            -> the jae at +D
    #   +9  fcomip st(1)      (DF F1)
    #   +B  fstp st(0)        (DD D8)
    #   +D L: jae +0
    #   +F  ret
    image = (b"\x85\xC0"          # test eax, eax
             b"\x74\x05"          # jz -> +9
             b"\x0F\x2F\xC1"      # comiss xmm0, xmm1
             b"\xEB\x04"          # jmp -> +D
             b"\xDF\xF1"          # fcomip st(1)
             b"\xDD\xD8"          # fstp st(0)
             b"\x73\x00"          # jae -> +F
             b"\xC3")             # ret
    code = _translate(image)
    assert "_flags /*" not in code, code
    assert "_ecf = ((g_fp_cmp < 0 || g_fp_cmp == 2))" in code, code


if __name__ == "__main__":
    test_loop_head_inherits_flags_from_both_predecessors()
    test_disagreeing_predecessors_write_their_own_flags()
    print("ok")
