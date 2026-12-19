/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * wideview_logic.h -- which 2D elements of a frame are one piece (engine/tests/test_wideview_logic.c). Boxes are in the
 * title's 4:3 2D units. */
#ifndef WIDEVIEW_LOGIC_H
#define WIDEVIEW_LOGIC_H

#include <math.h>

typedef struct { float x0, x1, y0, y1; } Box;

static inline float wv_overlap(float a0, float a1, float b0, float b1)
{
    float lo = a0 > b0 ? a0 : b0, hi = a1 < b1 ? a1 : b1;
    return hi > lo ? hi - lo : 0.0f;
}

/* Two elements of one piece: drawn one right after the other with one lying (mostly) inside the other (a caption on
 * its plate, a bar in its strip), or sharing the whole of one edge (the pieces of a framed panel, in any order).
 * Merely touching or crossing is not enough: separate widgets overlap on the 4:3 screen (the music popup's plate over
 * the position and lap counters, a panel's corner over the speedometer). */
static inline int wv_linked(const Box *a, const Box *b, int next)
{
    float aw = a->x1 - a->x0, ah = a->y1 - a->y0, bw = b->x1 - b->x0, bh = b->y1 - b->y0;
    float ox = wv_overlap(a->x0, a->x1, b->x0, b->x1), oy = wv_overlap(a->y0, a->y1, b->y0, b->y1);
    float small = aw * ah < bw * bh ? aw * ah : bw * bh;
    if (next && small > 0.0f && ox * oy >= 0.8f * small)
        return 1;
    /* the same edge: both pieces span it (a panel's corner and its side, its side and its middle) */
    if ((fabsf(a->x1 - b->x0) <= 1.0f || fabsf(b->x1 - a->x0) <= 1.0f) && oy >= 0.9f * (ah > bh ? ah : bh))
        return 1;
    return (fabsf(a->y1 - b->y0) <= 1.0f || fabsf(b->y1 - a->y0) <= 1.0f) && ox >= 0.9f * (aw > bw ? aw : bw);
}

static inline int wv_root(int *up, int i)
{
    while (up[i] != i)
        i = up[i] = up[up[i]];
    return i;
}

#endif
