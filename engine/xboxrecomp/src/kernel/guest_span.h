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

#endif
