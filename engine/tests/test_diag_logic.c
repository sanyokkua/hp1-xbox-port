/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
#include <stdio.h>
#include <string.h>
#include "diag_logic.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
    static DiagSite t[64];
    unsigned used = 0, i, reported;
    DiagSite *s;

    /* the 1st, 10th, 100th ... hit */
    CHECK(!diag_report_hit(0));
    CHECK(diag_report_hit(1) && diag_report_hit(10) && diag_report_hit(100) && diag_report_hit(1000000));
    CHECK(!diag_report_hit(2) && !diag_report_hit(11) && !diag_report_hit(20) && !diag_report_hit(110));

    /* 50 sites hit 1000 times each (as boot did), then a new one: the new site's first hit is still reported (the old
     * log printed the first 50 hits in all and hid it) */
    for (i = 0; i < 50; i++)
        for (int k = 0; k < 1000; k++) {
            s = diag_site(t, 64, &used, 0x1000 + i, 0);
            s->hits++;
        }
    CHECK(used == 50);
    s = diag_site(t, 64, &used, 0x9000, 0);
    CHECK(s && s->hits == 0);
    s->hits++;
    CHECK(diag_report_hit(s->hits));
    CHECK(diag_site(t, 64, &used, 0x1000, 0)->hits == 1000);

    /* the same target from two call sites is two sites */
    CHECK(diag_site(t, 64, &used, 0x356970, 0x147900) != diag_site(t, 64, &used, 0x356970, 0x147A00));

    /* reports for one site in a 1,000,000-hit loop: 7 lines */
    memset(t, 0, sizeof t);
    used = 0;
    reported = 0;
    for (i = 0; i < 1000000; i++) {
        s = diag_site(t, 64, &used, 0x42, 0x43);
        if (diag_report_hit(++s->hits))
            reported++;
    }
    CHECK(reported == 7);

    /* a full table answers NULL and keeps the sites it has */
    memset(t, 0, sizeof t);
    used = 0;
    for (i = 0; i < 100; i++)
        diag_site(t, 64, &used, i + 1, 0) ? (void)diag_site(t, 64, &used, i + 1, 0)->hits++ : (void)0;
    CHECK(used == 63);
    CHECK(diag_site(t, 64, &used, 1000, 0) == NULL);
    CHECK(diag_site(t, 64, &used, 1, 0) != NULL);

    if (fails)
        return 1;
    printf("diag_logic: ok\n");
    return 0;
}
