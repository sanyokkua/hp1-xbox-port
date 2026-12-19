/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * steplock_logic.h -- the step lock's pure arithmetic (engine/tests/test_steplock_logic.c).
 *
 * A title whose physics runs fixed steps against timer objects over QueryPerformanceCounter (the console's
 * 733,333,333 Hz, whole milliseconds kept, the remainder carried). On the Xbox every frame flips after the title's
 * present interval in NTSC vblanks (1001/60000 s each), so each frame's timers advance by that much. */
#ifndef STEPLOCK_LOGIC_H
#define STEPLOCK_LOGIC_H

#include <stdint.h>

#define SL_TSC_HZ 733333333ull

/* D3D's present field: 1, 2, 3 = 1, 2, 4 vblanks (NV2A flip interval); anything else, one. */
static inline uint32_t sl_field_vblanks(unsigned field)
{
    return field == 2 ? 2u : field == 3 ? 4u : 1u;
}

/* Counter ticks after `vblanks` NTSC vblanks, rounded down; exact for any count (no 64-bit overflow). */
static inline uint64_t sl_vblank_tsc(uint64_t vblanks)
{
    uint64_t q = vblanks * 1001u, s = q / 60000u, r = q % 60000u;
    return s * SL_TSC_HZ + r * SL_TSC_HZ / 60000u;
}

/* Whole vblanks in `us` microseconds of host time, the rest left in *rest_us. */
static inline uint64_t sl_us_vblanks(uint64_t us, uint64_t *rest_us)
{
    uint64_t n = us * 60000u / 1001000000u;
    *rest_us = us - (n * 1001000000u + 59999u) / 60000u;
    if ((int64_t)*rest_us < 0)
        *rest_us = 0;
    return n;
}

#endif
