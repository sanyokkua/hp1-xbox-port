/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * guest_span.h -- does a guest span lie in a window that is really mapped.
 *
 * The layout maps RAM, its mirrors, the contiguous window and the tiled aperture one by one, and any of them can
 * fail (a mirror skipped where it would overlap the aperture, a map refused): a span inside a window's nominal
 * bounds is not yet memory. The caller lists the windows in priority order (the aperture before the mirrors it
 * displaces); the first window that holds the whole span answers. Pure. */
#ifndef GUEST_SPAN_H
#define GUEST_SPAN_H

#include <stdint.h>

typedef struct {
    uint64_t lo, hi;                /* [lo, hi) in guest addresses */
    int mapped;
} GuestWindow;

/* 1 mapped, 0 inside a window that is not mapped (or a span that is empty or wraps), -1 in no window. */
static inline int guest_span_in(const GuestWindow *w, int n, uint64_t va, uint64_t bytes)
{
    uint64_t end = va + bytes;
    int i;
    if (!bytes || end < va)
        return 0;
    for (i = 0; i < n; i++)
        if (va >= w[i].lo && end <= w[i].hi)
            return w[i].mapped != 0;
    return -1;
}

/* The first guest address of RAM that is always mapped. Page zero below it is left out: RECOMP_TRAP_NULL protects it
 * (a host page of up to 16 KB), and nothing the title names lives there. The same value as XBOX_TIB_MAIN, where the
 * first thread's TIB is built -- but a constant: the RAM window used to start at XBOX_FS_BASE, which is g_fs_base, the
 * CALLING thread's TIB. On a host thread that is the main TIB (0x4000), on a guest thread its own TIB from the heap,
 * and every word below that TIB then looked unmapped (review 2026-12-21). */
#define GUEST_RAM_FIRST 0x00004000u

/* The windows of the layout, in priority order (the tiled aperture before the mirrors it displaces): the aperture
 * (mapped up to tiled_size), the contiguous window, RAM from GUEST_RAM_FIRST, then each mirror of RAM. Returns the
 * count written (3 + mirrors). Nothing in it depends on the calling thread. */
static inline int guest_layout_windows(GuestWindow *w, uint64_t tiled_lo, uint64_t tiled_size, int tiled_mapped,
                                       uint64_t contig_lo, uint64_t contig_size, int contig_mapped,
                                       uint64_t ram_size, const int *mirror_mapped, int mirrors)
{
    int n = 0, m;
    w[n++] = (GuestWindow){ tiled_lo, tiled_lo + tiled_size, tiled_mapped };
    w[n++] = (GuestWindow){ contig_lo, contig_lo + contig_size, contig_mapped };
    w[n++] = (GuestWindow){ GUEST_RAM_FIRST, ram_size, 1 };
    for (m = 0; m < mirrors; m++) {
        uint64_t lo = (uint64_t)(m + 1) * ram_size;
        w[n++] = (GuestWindow){ lo, lo + ram_size, mirror_mapped[m] };
    }
    return n;
}

#endif
