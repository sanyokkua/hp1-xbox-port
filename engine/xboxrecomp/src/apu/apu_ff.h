/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
/* Whose clock the APU's deadline is on, during and after a title's fast-forward (apu.h mcpx_apu_ff_*). Pure: the APU
 * thread's own state, tested by test_apu_ff.c. */
#ifndef APU_FF_H
#define APU_FF_H

#include <stdint.h>

/* The APU thread's step before a block and after each wait: `now` is the title's clock as just read (0: no
 * fast-forward), *on_title whether the deadline was set on that clock. 1: pace by the wall clock. A deadline left on
 * the title's clock, which ran ahead of the wall clock, is cleared first (0 = start again from now), or the APU would
 * wait for the whole skipped time. The thread remembers this itself, so the title's stop is one store and no order of
 * the two threads can lose it. 0: the title's clock paces; the deadline is on it from here. */
static inline int apu_ff_wall(int *on_title, int64_t now, int64_t *deadline)
{
    if (now) {
        *on_title = 1;
        return 0;
    }
    if (*on_title)
        *deadline = 0;
    *on_title = 0;
    return 1;
}

/* Whether the APU thread waits on for its deadline on the title's clock. Not once the title stopped (now 0), nor once it
 * started again (`align`): the deadline is then the last fast-forward's, which the new clock may never reach. */
static inline int apu_ff_wait(int64_t now, int align, int64_t deadline)
{
    return now && !align && deadline > now;
}

#endif
