/*
 * vblank_sched.h -- the pure rules of the emulated vblank clock, apart from the bridge so a unit
 * test can run them (engine/tests/test_vblank_sched.c).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#ifndef VBLANK_SCHED_H
#define VBLANK_SCHED_H

#include <stdlib.h>
#include <string.h>

/* How long the final stretch before a vblank is slept to the microsecond by the timer thread, instead of
 * waiting for a millisecond timeout that wakes up to a millisecond late. */
#define VBLANK_EXACT_SLEEP_US 1500

/* The vblank period in microseconds. The display runs at 60.00 Hz, so the default is 16667; present mode
 * "free" (no display sync) keeps the console's 59.94 Hz, 16683. hz == "120" halves either (8333 / 8341).
 * An override in 4000..40000 wins. Any argument may be NULL. */
static inline long long vblank_pick_period_us(const char *present, const char *hz, const char *us)
{
    long long p = present && !strcmp(present, "free") ? 16683 : 16667;
    if (hz && atoi(hz) == 120)
        p /= 2;
    if (us && atol(us) >= 4000 && atol(us) <= 40000)
        p = atol(us);
    return p;
}

/* The timer thread's wait, in milliseconds, for a vblank due at due_us when it is now_us. due_us == 0 means no
 * vblank is scheduled (not started, or disabled): wait the longest, 10 ms. With posix_exact, the last
 * VBLANK_EXACT_SLEEP_US are left to the exact sleep: 0 inside them. Otherwise whole milliseconds rounded up,
 * 10 at most; on Windows (no exact sleep) a late vblank waits 1. */
static inline unsigned long vblank_wait_ms(long long due_us, long long now_us, int posix_exact)
{
    long long left;
    if (!due_us)
        return 10;
    left = due_us - now_us;
    if (!posix_exact) {
        if (left <= 0)
            return 1;
    } else {
        left -= VBLANK_EXACT_SLEEP_US;
        if (left <= 0)
            return 0;
    }
    left = (left + 999) / 1000;
    return (unsigned long)(left < 10 ? left : 10);
}

/* RECOMP_VBLANK: delivery is on when the variable is set to anything but exactly "0". */
static inline int vblank_switch_on(const char *v)
{
    return v != NULL && strcmp(v, "0") != 0;
}

/* How long the exact sleep waits, in microseconds, before a vblank due at due_us: the whole gap when it is
 * inside the last VBLANK_EXACT_SLEEP_US, else 0 (not scheduled, already due, or still far off). */
static inline long long vblank_exact_gap_us(long long due_us, long long now_us)
{
    long long gap = due_us - now_us;
    if (!due_us || gap <= 0 || gap > VBLANK_EXACT_SLEEP_US)
        return 0;
    return gap;
}

/* The TV encoder's field pin as port 0x80C0 shows it (bit 5) after that many vblanks: an interlaced picture shows the
 * other field at every vblank. D3D's vblank interrupt reads it once per vblank for GetDisplayFieldStatus. */
static inline unsigned char vblank_field_pin(unsigned vblanks)
{
    return (unsigned char)((vblanks & 1u) << 5);
}

#endif
