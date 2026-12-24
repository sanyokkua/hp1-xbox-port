/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
/* The XMV movie library's vblank count and field in normal play (games/common/movie_clock.h). */
#include "movie_clock.h"

#include <stdio.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void test_count(void)
{
    MovieClock c = { 0 };
    uint64_t t0 = 123456789u, d;
    CHECK(movie_clock_count(&c, t0, 500) == 500);               /* D3D's own at the first call */
    CHECK(movie_clock_count(&c, t0 + 16683, 500) == 500);       /* one field is 16683.3 us */
    CHECK(movie_clock_count(&c, t0 + 16684, 500) == 501);
    CHECK(movie_clock_count(&c, t0 + 1001000, 7) == 560);       /* real time, whatever D3D's count says now */
    for (d = 0; d < 2000000; d++) {                             /* every microsecond of 2 s */
        MovieClock n = { 0 };
        movie_clock_count(&n, t0, 500);
        CHECK(movie_clock_count(&n, t0 + d, 0) == 500 + (uint32_t)(d * 60000u / 1001u / 1000000u));
        if (fails)
            return;
    }
}

/* Progressive and unknown values stay; an interlaced field is 1 (odd) only on an odd count read less than two vblanks
 * after the one before. Every field value and every pair of counts near zero and near the 32-bit wrap. */
static void test_field(void)
{
    static const uint32_t from[] = { 0, 1000, 0xFFFFFFF0u };
    uint32_t field, i, a, b;
    for (field = 0; field < 8; field++)
        for (i = 0; i < 3; i++)
            for (a = 0; a < 32; a++)
                for (b = 0; b < 8; b++) {
                    uint32_t last = from[i] + a, count = last + b, want = field;
                    if (field == 1 || field == 2)
                        want = b < 2 && (count & 1) ? 1u : 2u;
                    CHECK(movie_clock_field(field, last, count) == want);
                    if (fails)
                        return;
                }
}

int main(void)
{
    test_count();
    test_field();
    if (!fails)
        puts("test_movie_clock: PASS");
    return fails != 0;
}
