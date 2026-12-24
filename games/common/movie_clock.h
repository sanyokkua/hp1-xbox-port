/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
/* The XMV movie library's clock, for titles that play their movies with it (HP1, Futurama).
 *
 * The library times a movie by two clocks: each sound packet by the real-time clock (rdtsc), the pictures by D3D's
 * vblank count. The console's vblank never stops; ours drops the ticks it is late for. Without this, after a slowdown
 * the count stays behind for good: every later packet comes too late and the movie runs on in slow motion.
 *
 * Hook: wrap D3D's GetDisplayFieldStatus (stdcall: D3DFIELD_STATUS*; +0 Field, +4 VBlankCount) and, after the lifted
 * body filled the status, replace both words in normal play:
 *     count = movie_clock_count(&clock, now_us, MEM32(status + 4));         now_us: the clock behind rdtsc
 *     MEM32(status) = movie_clock_field(MEM32(status), first ? count : last, count);
 *     MEM32(status + 4) = last = count;                                     first: !clock.started before the call
 * Proof runs (<P>_SEED) do not use it: they keep D3D's count (or another that is the same in every run), so that
 * recordings replay. */
#ifndef MOVIE_CLOCK_H
#define MOVIE_CLOCK_H

#include <stdint.h>

typedef struct { int started; uint64_t start_us; uint32_t base; } MovieClock;

/* D3D's own count at the first call, the console's 60000/1001 Hz in real time from there. */
static inline uint32_t movie_clock_count(MovieClock *c, uint64_t now_us, uint32_t d3d_count)
{
    if (!c->started) {
        c->started = 1;
        c->start_us = now_us;
        c->base = d3d_count;
    }
    return c->base + (uint32_t)((now_us - c->start_us) * 3u / 50050u);
}

/* The field that goes with that count: progressive (3) stays, an interlaced one is 1 on an odd count and 2 on an even
 * one. A movie starts only on a field other than 1, and at half rate every read can land on an odd count: a read two
 * or more vblanks after the last one (`last`) answers as an even one. */
static inline uint32_t movie_clock_field(uint32_t field, uint32_t last, uint32_t count)
{
    if (field != 1 && field != 2)
        return field;
    return count - last < 2u && (count & 1u) ? 1u : 2u;
}

#endif
