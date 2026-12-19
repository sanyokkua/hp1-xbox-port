/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
#include <stdio.h>
#include <stdlib.h>
#include "steplock_logic.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* The title's own timer arithmetic (FlatOut's sub_0015D970): ms = (delta + carried) * 1000 / freq, remainder carried. */
static uint32_t frames_ms(uint64_t *last, uint64_t *carry, uint64_t now)
{
    uint64_t t = (now - *last) * 1000u + *carry;
    *carry = t % SL_TSC_HZ;
    *last = now;
    return (uint32_t)(t / SL_TSC_HZ);
}

int main(void)
{
    uint64_t rest, last = 0, carry = 0, ms = 0, v = 0;
    int i, n33 = 0, n34 = 0;

    CHECK(sl_field_vblanks(1) == 1 && sl_field_vblanks(2) == 2 && sl_field_vblanks(3) == 4);
    CHECK(sl_field_vblanks(0) == 1 && sl_field_vblanks(7) == 1);
    CHECK(sl_vblank_tsc(0) == 0);
    CHECK(sl_vblank_tsc(60000) == 1001u * SL_TSC_HZ);         /* 60000 vblanks = 1001 s */
    CHECK(sl_vblank_tsc(1) == 1001u * SL_TSC_HZ / 60000u);
    CHECK(sl_vblank_tsc(1000000000ull) > sl_vblank_tsc(999999999ull));   /* no overflow at a billion */
    /* monotonic, and each vblank is 12,234,444 or 12,234,445 ticks */
    for (i = 1; i < 200000; i++) {
        uint64_t d = sl_vblank_tsc((uint64_t)i) - sl_vblank_tsc((uint64_t)i - 1);
        if (d != 12234444u && d != 12234445u) { CHECK(0); break; }
    }
    /* 30 fps frames (2 vblanks): the timer sees 33 or 34 ms, 1001 ms every 30 frames */
    for (i = 0; i < 3000; i++) {
        uint32_t m;
        v += 2;
        m = frames_ms(&last, &carry, sl_vblank_tsc(v));
        n33 += m == 33;
        n34 += m == 34;
        ms += m;
    }
    CHECK(n33 + n34 == 3000);
    CHECK(ms == 100099u || ms == 100100u);   /* 3000 frames = 100.1 s, the counter rounded down */
    CHECK(sl_us_vblanks(0, &rest) == 0 && rest == 0);
    CHECK(sl_us_vblanks(1001000000u, &rest) == 60000 && rest == 0);   /* 1001 s */
    CHECK(sl_us_vblanks(16684, &rest) == 1 && rest == 0);
    CHECK(sl_us_vblanks(16683, &rest) == 0 && rest == 16683);
    if (fails)
        return 1;
    printf("fo1_lock ok\n");
    return 0;
}
