/* SPDX-License-Identifier: MIT */
/* The vblank period choice and the timer thread's wait (kernel/vblank_sched.h). */
#include "kernel/vblank_sched.h"

#include <stdio.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void)
{
    /* period: 60.00 Hz default, 59.94 Hz without display sync, 120 Hz halves, the override wins */
    CHECK(vblank_pick_period_us(NULL, NULL, NULL) == 16667);
    CHECK(vblank_pick_period_us("sync", NULL, NULL) == 16667);
    CHECK(vblank_pick_period_us("free", NULL, NULL) == 16683);
    CHECK(vblank_pick_period_us(NULL, "120", NULL) == 8333);
    CHECK(vblank_pick_period_us("free", "120", NULL) == 8341);
    CHECK(vblank_pick_period_us(NULL, "60", NULL) == 16667);
    CHECK(vblank_pick_period_us(NULL, "", "") == 16667);
    CHECK(vblank_pick_period_us("free", "120", "20000") == 20000);      /* US override */
    CHECK(vblank_pick_period_us(NULL, NULL, "4000") == 4000);
    CHECK(vblank_pick_period_us(NULL, NULL, "40000") == 40000);
    CHECK(vblank_pick_period_us(NULL, NULL, "3999") == 16667);          /* out of range: ignored */
    CHECK(vblank_pick_period_us("free", NULL, "40001") == 16683);

    /* wait with the exact sleep (POSIX): nothing due -> 10 ms, never 0 (RECOMP_VBLANK=0 must not spin) */
    CHECK(vblank_wait_ms(0, 123456, 1) == 10);
    CHECK(vblank_wait_ms(0, 0, 1) == 10);
    CHECK(vblank_wait_ms(1000000, 1000000 - 1500, 1) == 0);             /* inside the exact-sleep window */
    CHECK(vblank_wait_ms(1000000, 1000000 - 400, 1) == 0);
    CHECK(vblank_wait_ms(1000000, 1000000 + 5000, 1) == 0);             /* late */
    CHECK(vblank_wait_ms(1000000, 1000000 - 1501, 1) == 1);             /* 1 us over the window: 1 ms */
    CHECK(vblank_wait_ms(1000000, 1000000 - 5000, 1) == 4);             /* 3500 us -> 4 ms */
    CHECK(vblank_wait_ms(1000000, 1000000 - 16667, 1) == 10);           /* capped */
    CHECK(vblank_wait_ms(1000000, 1000000 - 100000, 1) == 10);

    /* RECOMP_VBLANK: on only when set and not exactly "0" */
    CHECK(!vblank_switch_on(NULL));
    CHECK(!vblank_switch_on("0"));
    CHECK(vblank_switch_on("1"));
    CHECK(vblank_switch_on(""));
    CHECK(vblank_switch_on("00"));

    /* the exact sleep: the gap only inside the last 1500 us */
    CHECK(vblank_exact_gap_us(0, 5) == 0);                              /* not scheduled */
    CHECK(vblank_exact_gap_us(1000000, 1000000) == 0);                  /* due now */
    CHECK(vblank_exact_gap_us(1000000, 1000100) == 0);                  /* late */
    CHECK(vblank_exact_gap_us(1000000, 1000000 - 1) == 1);
    CHECK(vblank_exact_gap_us(1000000, 1000000 - 1500) == 1500);        /* edge of the window */
    CHECK(vblank_exact_gap_us(1000000, 1000000 - 1501) == 0);           /* the wait's job */

    /* the TV encoder's field pin (port 0x80C0, bit 5): the other field at every vblank, no other bit, over the wrap too */
    CHECK(vblank_field_pin(0) == 0);
    CHECK(vblank_field_pin(1) == 0x20);
    CHECK(vblank_field_pin(2) == 0);
    CHECK(vblank_field_pin(0xFFFFFFFFu) == 0x20);

    /* wait without it (Windows) */
    CHECK(vblank_wait_ms(0, 99, 0) == 10);
    CHECK(vblank_wait_ms(1000000, 1000000 + 1, 0) == 1);                /* late */
    CHECK(vblank_wait_ms(1000000, 1000000, 0) == 1);
    CHECK(vblank_wait_ms(1000000, 1000000 - 2500, 0) == 3);
    CHECK(vblank_wait_ms(1000000, 1000000 - 50000, 0) == 10);

    if (fails) { printf("%d failed\n", fails); return 1; }
    puts("vblank_sched: all pass");
    return 0;
}
