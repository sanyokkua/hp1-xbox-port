/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/*
 * xbox_phys_tag.h -- physical addresses of ordinary (low) RAM.
 *
 * This runtime keeps two separate memories where the console has one: the
 * title's ordinary RAM at its own VAs, and the contiguous arena seen through
 * the window at XBOX_CONTIG_BASE (physical P = VA - XBOX_CONTIG_BASE). The
 * arena's physical offsets run from the end of the image upwards, so they
 * overlap the VAs of the title's heap: physical 0x01497B50 can be either the
 * arena block at 0x81497B50 or the heap buffer at 0x01497B50.
 *
 * MmGetPhysicalAddress therefore answers for a heap VA with the VA plus a tag
 * bit above the console's 64 MB (bit 26), and every device model reads a
 * tagged address back from the heap. Arena offsets never carry the bit.
 * A title whose sound library streams ADPCM from a heap buffer played noise
 * until this: the APU decoded the arena memory at the same offset.
 */
#ifndef XBOX_PHYS_TAG_H
#define XBOX_PHYS_TAG_H

#include <stdint.h>

#define XBOX_PHYS_LOWRAM_TAG   0x04000000u   /* bit 26: above the console's 64 MB */
#define XBOX_PHYS_LOWRAM_FIRST 0x00010000u   /* below: page zero and the fake TIB */

/* The physical address MmGetPhysicalAddress gives for a VA outside the arena. */
static inline uint32_t xbox_phys_tag_lowram(uint32_t va)
{
    return (va >= XBOX_PHYS_LOWRAM_FIRST && va < XBOX_PHYS_LOWRAM_TAG) ? (va | XBOX_PHYS_LOWRAM_TAG) : va;
}

/* 1 when a device was handed the physical address of ordinary RAM. */
static inline int xbox_phys_is_lowram(uint32_t phys)
{
    return (phys & 0xFC000000u) == XBOX_PHYS_LOWRAM_TAG;
}

static inline uint32_t xbox_phys_lowram_va(uint32_t phys)
{
    return phys & ~XBOX_PHYS_LOWRAM_TAG;
}

#endif /* XBOX_PHYS_TAG_H */
