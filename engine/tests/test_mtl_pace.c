/* SPDX-License-Identifier: MIT */
/* Present targets (nv2a_metal/mtl_pace.h): evenly spaced vblanks give evenly spaced refreshes. */
#include "nv2a_metal/mtl_pace.h"

#include <math.h>
#include <stdio.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
#define NEAR(a, b) (fabs((a) - (b)) < 1e-9)

int main(void)
{
    const double r = 1.0 / 120.0, vb = 1.0 / 60.0;
    MtlPace p = {0};
    double t0, t1, t2;
    int i;

    /* 30 fps on 120 Hz: flips 2 vblanks apart -> 4 refreshes apart; 60 fps -> 2 */
    t0 = mtl_pace_target(&p, 100.0, r, 0);
    t1 = mtl_pace_target(&p, 100.0 + 2 * vb, r, 0);
    t2 = mtl_pace_target(&p, 100.0 + 3 * vb, r, 0);
    CHECK(NEAR(t0, 100.0 + MTL_PACE_LEAD_START * r));
    CHECK(NEAR(t1 - t0, 4 * r) && NEAR(t2 - t1, 2 * r));
    /* 30 fps on a 60 Hz panel: 2 refreshes */
    {
        MtlPace q = {0};
        double a = mtl_pace_target(&q, 5.0, vb, 0), b = mtl_pace_target(&q, 5.0 + 2 * vb, vb, 0);
        CHECK(NEAR(b - a, 2 * vb));
    }
    /* onto the display's grid (the last shown frame), whatever the vblank's small drift: 4 refreshes every time */
    {
        MtlPace q = {0};
        double shown = 50.0012, prev = 0;
        int bad = 0;
        for (i = 0; i < 200; i++) {
            double vbl = 50.0 + i * 2 * vb + ((i % 3) - 1) * 0.0002;     /* nudged +-0.2 ms */
            double t = mtl_pace_target(&q, vbl, r, shown);
            if (fabs(fmod(t - 50.0012 + 1e-9, r)) > 1e-6 && fabs(fmod(t - 50.0012 + 1e-9, r) - r) > 1e-6)
                bad++;
            if (i && !NEAR(t - prev, 4 * r))
                bad++;
            prev = shown = t;
        }
        CHECK(bad == 0);
    }

    /* late by one refresh: grow; on time, early or a hitch: not */
    CHECK(mtl_pace_late(t0, t0 + r, r) == 1);
    CHECK(mtl_pace_late(t0, t0, r) == 0);
    CHECK(mtl_pace_late(t0, t0 + 0.0002, r) == 0);
    CHECK(mtl_pace_late(t0, t0 - r, r) == 0);
    CHECK(mtl_pace_late(t0, t0 + 10 * r, r) == 0);
    mtl_pace_grow(&p);
    CHECK(p.lead == MTL_PACE_LEAD_START + 1 && p.grown == 1);
    CHECK(NEAR(mtl_pace_target(&p, 200.0, r, 0), 200.0 + (MTL_PACE_LEAD_START + 1) * r));
    for (i = 0; i < 10; i++)
        mtl_pace_grow(&p);
    CHECK(p.lead == MTL_PACE_LEAD_MAX);
    if (!fails)
        printf("mtl_pace: all checks passed\n");
    return fails != 0;
}
