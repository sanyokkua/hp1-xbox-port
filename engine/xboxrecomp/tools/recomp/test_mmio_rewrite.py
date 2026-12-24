# SPDX-License-Identifier: MIT
"""mmio_rewrite: reads, stores and compound stores of the 8/16/32-bit
accessors become checked MMIO calls; everything else is copied as it is."""

import pytest

from .mmio_rewrite import rewrite


READS = [
    ("edx = MEM16(ebx + 0x2C);", "edx = MMIO_RD16(ebx + 0x2C);"),
    ("ecx = (uint32_t)SMEM8(edi + 7);", "ecx = (uint32_t)((int8_t)MMIO_RD8(edi + 7));"),
    ("esi = SMEM32(0xFEC00004u);", "esi = ((int32_t)MMIO_RD32(0xFEC00004u));"),
    # A comparison after the access leaves it a read.
    ("if (MEM8(esi) != 0x80) goto loc_1;", "if (MMIO_RD8(esi) != 0x80) goto loc_1;"),
    ("ok = MEM16(edx) >= 9;", "ok = MMIO_RD16(edx) >= 9;"),
    ("ok = MEM32(ebx)== 1;", "ok = MMIO_RD32(ebx)== 1;"),
    # A shift that is not an assignment keeps its spacing.
    ("edi = MEM32(ecx)>>4;", "edi = MMIO_RD32(ecx)>>4;"),
    ("ok = MEM8(ecx)\f== 1;", "ok = MMIO_RD8(ecx)\f== 1;"),
]

STORES = [
    ("  MEM16(edi + 2) = ecx;", "  MMIO_WR16(edi + 2, (ecx));"),
    ("SMEM16(esi + -6) = (int16_t)edx; ecx = 1;",
     "MMIO_WR16(esi + -6, ((int16_t)edx)); ecx = 1;"),
    ("MEM8(0xFE801000u)\n    = 0x3F;", "MMIO_WR8(0xFE801000u, (0x3F));"),
    # Every C white-space character may stand between an access and its operator.
    ("MEM32(esi)\f= 1;", "MMIO_WR32(esi, (1));"),
    ("MEM16(esi)\v|= 2;", "MMIO_WR16(esi, MMIO_RD16(esi) | (2));"),
    ("MEM8(esi) \t\r\n\v\f= 3;", "MMIO_WR8(esi, (3));"),
]

COMPOUND_STORES = [
    ("MEM32(ebx + 0x40) |= 0x100;", "MMIO_WR32(ebx + 0x40, MMIO_RD32(ebx + 0x40) | (0x100));"),
    ("MEM16(eax) -= edx;", "MMIO_WR16(eax, MMIO_RD16(eax) - (edx));"),
    ("SMEM32(edi) >>= 3;", "MMIO_WR32(edi, ((int32_t)MMIO_RD32(edi)) >> (3));"),
    ("SMEM8(esi + 1) ^= 0x7;", "MMIO_WR8(esi + 1, ((int8_t)MMIO_RD8(esi + 1)) ^ (0x7));"),
]

NESTED = [
    ("MEM16(MEM32(ebx + 8) + 4) = MEM8(ecx) & 0xF;",
     "MMIO_WR16(MMIO_RD32(ebx + 8) + 4, (MMIO_RD8(ecx) & 0xF));"),
    ("SMEM16(edi + MEM8(ebx)) -= ecx;",
     "MMIO_WR16(edi + MMIO_RD8(ebx), ((int16_t)MMIO_RD16(edi + MMIO_RD8(ebx))) - (ecx));"),
]

UNTOUCHED = [
    "xmm1 = XMM_MEM(esi + 16); d = MEMD(edx); q = MEM64(ecx); SMEM64(eax) = q;",
    "x = REG_MEM16(eax); MEMF(ebx) = f;",
]


@pytest.mark.parametrize("src, want", READS + STORES + COMPOUND_STORES + NESTED)
def test_accesses_are_converted(src, want):
    assert rewrite(src) == want


@pytest.mark.parametrize("src", UNTOUCHED)
def test_other_accessors_are_copied(src):
    assert rewrite(src) == src


def test_assigned_value_runs_to_the_first_top_level_semicolon():
    src = "MEM32(ebx) = g(ecx; edx)[{1;2}];\nesi = 0;"
    assert rewrite(src) == "MMIO_WR32(ebx, (g(ecx; edx)[{1;2}]));\nesi = 0;"


def test_a_whole_function_text():
    src = ("void sub_00020000(void) {\n    ecx = MEM16(edi);\n"
           "    MEM8(edi + 1) = ecx;\n    return;\n}\n")
    assert rewrite(src) == ("void sub_00020000(void) {\n    ecx = MMIO_RD16(edi);\n"
                            "    MMIO_WR8(edi + 1, (ecx));\n    return;\n}\n")


@pytest.mark.parametrize("src", ["ecx = MEM16(edi + (2;", "MEM8(ebx) |= 1"])
def test_malformed_input_raises(src):
    with pytest.raises(ValueError):
        rewrite(src)
