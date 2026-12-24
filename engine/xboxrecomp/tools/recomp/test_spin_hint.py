# SPDX-License-Identifier: MIT
"""spin_hint: which one-block loops get RECOMP_SPIN_HINT() on their back edge."""

import pytest

from .spin_hint import rewrite

HEAD = "loc_0003A7C0: ;"
JUMP = "goto loc_0003A7C0;"
BACK_EDGE = f"    if (CMP_NE(_fa, _fb)) {JUMP} /* jne: not equal / not zero */"
HINTED = BACK_EDGE.replace(JUMP, "{ RECOMP_SPIN_HINT(); " + JUMP + " }")


def _block(*body, back_edge=BACK_EDGE, head=HEAD):
    return "\n".join([head] + ["    " + line for line in body] + [back_edge])


ELIGIBLE = [
    ("eax = MEM32(0x00051F04u);", "eax = eax & 0x3u;"),
    ("edx = MMIO_RD16(0xFE820200u);", "ecx = edx;", "ecx = ecx | 0x1u;"),
    ("esi = MEM8(ebx + 12);",),
    # A shift and a plain `=` define their target without reading it.
    ("edi = MEM32(ebx);", "ecx <<= 2;"),
    # Text in comments and struct members are not register uses.
    ("eax = MEM16(edx); /* ecx += 1 */",),
    ("ecx = MEM32(edi);", "s.esi = 4;", "p->ebx = esi;"),
]

REJECTED = {
    "the read address moves": ("ecx = MEM8(esi + 1);", "esi = esi + 1;"),
    "a counter is carried round": ("eax = MEM32(edx);", "ebx--;"),
    "an add reads its own target": ("eax = MEM32(edx);", "ecx += 4;"),
    "a register is used before this pass defines it": ("ecx = MEM32(edx); ebx = ecx;",),
    "it stores": ("eax = MEM16(ecx);", "MEM16(edi + 2) = eax;"),
    "it calls a guest function": ("eax = MEM32(ecx);", "sub_0002F110();"),
    "it pushes": ("eax = MEM32(ecx);", "PUSH32(esp, eax);"),
    "it touches the x87 stack": ("eax = MEM32(ecx);", "fp_push(1.0);"),
    "it calls a runtime helper": ("eax = MEM32(ecx);", "recomp_leaf_st_ecx(g_ecx);"),
    "it never reads memory": ("edx = edx ^ 1;",),
    "it is empty": (),
}


@pytest.mark.parametrize("body", ELIGIBLE)
def test_wait_loops_get_the_hint(body):
    out, count = rewrite(_block(*body))
    assert count == 1
    assert out.split("\n")[-1] == HINTED


@pytest.mark.parametrize("body", list(REJECTED.values()), ids=list(REJECTED))
def test_other_loops_are_left_alone(body):
    src = _block(*body)
    assert rewrite(src) == (src, 0)


def test_only_the_jump_of_the_back_edge_changes():
    out, count = rewrite(_block("eax = MEM32(0x00051F04u);"))
    assert count == 1
    assert out == "\n".join([HEAD, "    eax = MEM32(0x00051F04u);", HINTED])


@pytest.mark.parametrize("back_edge", [
    f"    if (CMP_NE(_fa, _fb)) {{ {JUMP} }}",                      # already braced
    f"    if (CMP_NE(_fa, _fb)) {JUMP} else goto loc_0003A800;",    # two gotos
    "    if (CMP_NE(_fa, _fb)) goto loc_0003A800; /* jne */",      # other label
    f"    {JUMP}",                                                  # not conditional
    f"    if (CMP_NE(_fa, _fb)) {JUMP} ecx = 0;",                   # code after it
])
def test_the_back_edge_must_be_one_conditional_jump_to_the_head(back_edge):
    assert rewrite(_block("eax = MEM32(0x00051F04u);", back_edge=back_edge))[1] == 0


def test_an_inner_label_starts_a_new_block():
    inner = "loc_0003A7D0: ;"
    src = "\n".join([HEAD, "    eax = MEM32(0x00051F04u);",
                     _block("eax = MEM32(0x00051F04u);", head=inner,
                            back_edge=BACK_EDGE.replace("A7C0", "A7D0"))])
    out, count = rewrite(src)
    assert count == 1
    assert "{ RECOMP_SPIN_HINT(); goto loc_0003A7D0; }" in out


def test_the_scan_limit_is_forty_lines():
    assert rewrite(_block(*["eax = MEM32(0x00051F04u);"] * 39))[1] == 1
    assert rewrite(_block(*["eax = MEM32(0x00051F04u);"] * 40))[1] == 0


def test_a_closing_brace_ends_the_function():
    src = "\n".join([HEAD, "    eax = MEM32(0x00051F04u);", "}", BACK_EDGE])
    assert rewrite(src)[1] == 0


def test_each_loop_of_a_function_is_counted():
    second = _block("edx = MEM8(0x00051F08u);", head="loc_0003A900: ;",
                    back_edge="    if (CMP_E(_fa, _fb)) goto loc_0003A900; /* je */")
    out, count = rewrite(_block("eax = MEM32(0x00051F04u);") + "\n" + second)
    assert count == 2
    assert "{ RECOMP_SPIN_HINT(); goto loc_0003A900; } /* je */" in out
