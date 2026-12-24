/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
/* The end of a title's fast-forward (apu_ff.h): the APU's deadline, far ahead on the title's clock, never reaches the
 * wall clock's pacing, wherever the stop falls between the APU thread's reads. */
#include "apu_ff.h"

#include <stdio.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define WALL 1000000        /* the wall clock, us */
#define TITLE 61000000      /* the title's clock: a minute was skipped */

int main(void)
{
    int on = 0;
    int64_t dl = WALL;

    /* no fast-forward: the wall clock's deadline is left alone */
    CHECK(apu_ff_wall(&on, 0, &dl) == 1 && dl == WALL && !on);

    /* on: the title's clock paces, the deadline is the caller's */
    CHECK(apu_ff_wall(&on, TITLE, &dl) == 0 && dl == WALL && on);
    dl = TITLE;

    /* stopped before the next block: cleared at the first read of 0, once */
    CHECK(apu_ff_wall(&on, 0, &dl) == 1 && dl == 0 && !on);
    dl = WALL + 5333;
    CHECK(apu_ff_wall(&on, 0, &dl) == 1 && dl == WALL + 5333);

    /* stopped between the read before a block and the read after its wait: the second one clears it */
    CHECK(apu_ff_wall(&on, TITLE, &dl) == 0);
    dl = TITLE;
    CHECK(apu_ff_wall(&on, 0, &dl) == 1 && dl == 0);

    /* one more block on the title's clock after the title decided to stop (it read the clock just before the store):
     * the next read still clears it. With a flag that the block before had used up, this one was lost. */
    CHECK(apu_ff_wall(&on, TITLE, &dl) == 0);
    CHECK(apu_ff_wall(&on, TITLE, &dl) == 0);
    dl = TITLE + 5333;
    CHECK(apu_ff_wall(&on, 0, &dl) == 1 && dl == 0);

    /* stopped and started again between two reads: still the title's clock (the start aligns the deadline) */
    CHECK(apu_ff_wall(&on, TITLE, &dl) == 0);
    CHECK(apu_ff_wall(&on, WALL, &dl) == 0 && on);

    /* the wait: until the deadline, the title's stop, or its next start (whose clock is behind the old deadline) */
    CHECK(apu_ff_wait(TITLE, 0, TITLE + 1) && !apu_ff_wait(TITLE, 0, TITLE));
    CHECK(!apu_ff_wait(0, 0, TITLE));
    CHECK(!apu_ff_wait(WALL, 1, TITLE));

    if (fails)
        return 1;
    printf("test_apu_ff: passed\n");
    return 0;
}
