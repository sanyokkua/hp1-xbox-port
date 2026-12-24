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

    /* the display's own fixed delay is no lateness: always a refresh after the target -> the lead stays */
    {
        MtlPace q = {0};
        const double t = mtl_pace_target(&q, 1.0, r, 0);
        for (i = 0; i < 50; i++)
            mtl_pace_shown(&q, q.gen, t, t + r + (i % 3) * 0.0002, r);
        CHECK(q.lead == MTL_PACE_LEAD_START && q.grown == 0);
        mtl_pace_shown(&q, q.gen, t, t - r, r);                 /* early, or a hitch: nothing */
        mtl_pace_shown(&q, q.gen, t, t + 10 * r, r);
        mtl_pace_shown(&q, q.gen - 1, t, t + 2 * r, r);         /* an old frame: nothing */
        CHECK(q.lead == MTL_PACE_LEAD_START);
        for (i = 0; i < 10; i++) {                              /* single late ones, far apart: left alone */
            int k;
            mtl_pace_shown(&q, q.gen, t, t + 2 * r, r);
            for (k = 0; k < MTL_PACE_LATE_SPAN; k++)
                mtl_pace_shown(&q, q.gen, t, t + r, r);
        }
        CHECK(q.lead == MTL_PACE_LEAD_START);
        mtl_pace_shown(&q, q.gen, t, t + 2 * r, r);
        mtl_pace_shown(&q, q.gen, t, t + 2 * r, r);
        mtl_pace_shown(&q, q.gen, t, t + r, r);
        CHECK(q.lead == MTL_PACE_LEAD_START);
        for (i = 0; i < 5; i++)
            mtl_pace_shown(&q, 0, t, t + 2 * r, r);             /* the third close together: grow, once */
        CHECK(q.lead == MTL_PACE_LEAD_START + 1 && q.grown == 1);
        for (i = 0; i < 50; i++)
            mtl_pace_shown(&q, q.gen, t, t + r, r);
        CHECK(q.lead == MTL_PACE_LEAD_START + 1);
    }
    {
        MtlPace q = {0};
        const double t = mtl_pace_target(&q, 1.0, r, 0);
        mtl_pace_shown(&q, q.gen, t, t + r, r);                 /* the first one late, the next on time: no growth ... */
        mtl_pace_shown(&q, q.gen, t, t, r);
        CHECK(q.lead == MTL_PACE_LEAD_START);
        for (i = 0; i < 3; i++)
            mtl_pace_shown(&q, 0, t, t + r, r);                 /* ... then uneven */
        CHECK(q.lead == MTL_PACE_LEAD_START + 1);
    }

    mtl_pace_grow(&p, p.gen);
    CHECK(p.lead == MTL_PACE_LEAD_START + 1 && p.grown == 1);
    CHECK(NEAR(mtl_pace_target(&p, 200.0, r, 0), 200.0 + (MTL_PACE_LEAD_START + 1) * r));
    mtl_pace_grow(&p, p.gen - 1);                               /* queued before the change: says nothing about it */
    CHECK(p.lead == MTL_PACE_LEAD_START + 1 && p.grown == 1);
    for (i = 0; i < 10; i++)
        mtl_pace_grow(&p, p.gen);
    CHECK(p.lead == MTL_PACE_LEAD_MAX);

    /* shorter again only after MTL_PACE_CALM frames in a row that were ready a refresh early */
    {
        MtlPace q = {0};
        const double early = r + MTL_PACE_MARGIN + 0.001;
        double v = 1.0;
#define FRAME(spare) (mtl_pace_target(&q, v += 2 * vb, r, 0), mtl_pace_ready(&q, q.gen, (spare), r))
        for (i = 0; i < 2 * MTL_PACE_CALM; i++)
            FRAME(early);
        CHECK(q.lead == MTL_PACE_LEAD_START && q.shrunk == 0);  /* never below the start */
        mtl_pace_grow(&q, q.gen);
        for (i = 0; i < MTL_PACE_CALM - 1; i++)
            FRAME(early);
        FRAME(r);                                               /* one frame without room: count again */
        for (i = 0; i < MTL_PACE_CALM - 1; i++)
            FRAME(early);
        FRAME(-1.0);                                            /* a failed one: again */
        for (i = 0; i < MTL_PACE_CALM; i++) {
            mtl_pace_ready(&q, q.gen - 1, early, r);            /* old frames do not count */
            FRAME(early);
        }
        CHECK(q.lead == MTL_PACE_LEAD_START + 1 && q.shrunk == 0);
        FRAME(early);
        CHECK(q.lead == MTL_PACE_LEAD_START && q.shrunk == 1);
        /* too short at once: twice the proof the next time */
        mtl_pace_grow(&q, q.gen);
        CHECK(q.need == 2 * MTL_PACE_CALM);
        for (i = 0; i < 2 * MTL_PACE_CALM; i++)
            FRAME(early);
        CHECK(q.shrunk == 1);
        FRAME(early);
        CHECK(q.lead == MTL_PACE_LEAD_START && q.shrunk == 2);
        /* it held: a later miss is a new one and asks for the plain proof */
        for (i = 0; i < MTL_PACE_TRIAL; i++)
            FRAME(early);
        mtl_pace_grow(&q, q.gen);
        CHECK(q.lead == MTL_PACE_LEAD_START + 1 && q.need == 0);
        for (i = 0; i < 20; i++) {
            q.trial = 1;
            q.lead = MTL_PACE_LEAD_START;
            mtl_pace_grow(&q, q.gen);
        }
        CHECK(q.need == MTL_PACE_CALM_MAX);
    }
    /* a shrink never aims two frames at one refresh: content rate (vblanks a frame) by panel */
    for (i = 0; i < 4; i++) {
        const double rr = i & 1 ? 1.0 / 120.0 : 1.0 / 60.0, step = i & 2 ? 2 * vb : vb;
        MtlPace q = {0};
        double v = 1.0, prev = mtl_pace_target(&q, v, rr, 0);
        int k, clash = 0;
        mtl_pace_grow(&q, q.gen);
        prev = mtl_pace_target(&q, v += step, rr, 0);
        for (k = 0; k < 3 * MTL_PACE_CALM; k++) {
            double t;
            mtl_pace_ready(&q, q.gen, rr + 0.004, rr);
            t = mtl_pace_target(&q, v += step, rr, 0);
            clash += t < prev + rr * 0.5;
            prev = t;
        }
        CHECK(clash == 0);
        CHECK(q.shrunk == (i != 0));                            /* 60 fps on 60 Hz: no free refresh ... */
        mtl_pace_ready(&q, q.gen, rr + 0.004, rr);
        mtl_pace_target(&q, v += step + vb, rr, 0);             /* ... until a frame is left out */
        CHECK(q.lead == MTL_PACE_LEAD_START && q.shrunk == 1);
    }
    if (!fails)
        printf("mtl_pace: all checks passed\n");
    return fails != 0;
}
