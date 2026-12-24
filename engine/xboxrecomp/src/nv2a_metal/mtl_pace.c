/*
 * mtl_pace.c -- see mtl_pace.h.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#include "mtl_pace.h"

#include <math.h>

static double aim(int lead, double vblank, double refresh, double shown)
{
    double t = vblank + lead * refresh;
    if (shown > 0.0 && refresh > 0.0)
        t = shown + floor((t - shown) / refresh + 0.5) * refresh;
    return t;
}

double mtl_pace_target(MtlPace *p, double vblank, double refresh, double shown)
{
    if (p->lead <= 0)
        p->lead = MTL_PACE_LEAD_START;
    if (p->wish && aim(p->lead - 1, vblank, refresh, shown) > p->last + refresh * 0.5) {
        p->lead--;
        p->gen++;
        p->shrunk++;
        p->calm = p->wish = p->base = p->late = 0;
        p->trial = MTL_PACE_TRIAL;
    }
    return p->last = aim(p->lead, vblank, refresh, shown);
}

void mtl_pace_shown(MtlPace *p, unsigned gen, double target, double shown, double refresh)
{
    int after;
    if (gen != p->gen || refresh <= 0.0 || fabs(shown - target) > 4 * refresh)
        return;
    after = (int)floor((shown - target) / refresh + 0.5);
    if (after < 0)
        return;
    if (!p->base || after + 1 < p->base)
        p->base = after + 1;
    else if (after == p->base) {        /* one more than the earliest */
        p->late += MTL_PACE_LATE_SPAN;
        if (p->late > 2 * MTL_PACE_LATE_SPAN)
            mtl_pace_grow(p, gen);
        return;
    }
    if (p->late)
        p->late--;
}

void mtl_pace_grow(MtlPace *p, unsigned gen)
{
    if (gen != p->gen)
        return;
    p->calm = p->wish = 0;
    if (p->lead >= MTL_PACE_LEAD_MAX)
        return;
    p->lead++;
    p->base = p->late = 0;
    p->gen++;
    p->grown++;
    if (p->trial) {                     /* the shorter lead did not hold: ask for longer proof */
        int need = p->need ? p->need : MTL_PACE_CALM;
        p->need = need >= MTL_PACE_CALM_MAX / 2 ? MTL_PACE_CALM_MAX : need * 2;
        p->trial = 0;
    }
}

void mtl_pace_ready(MtlPace *p, unsigned gen, double spare, double refresh)
{
    if (gen != p->gen)
        return;
    if (p->trial && --p->trial == 0)
        p->need = 0;                    /* it held: the next try is a new one */
    if (refresh <= 0.0 || p->lead <= MTL_PACE_LEAD_START || !(spare >= refresh + MTL_PACE_MARGIN)) {
        p->calm = p->wish = 0;
        return;
    }
    if (++p->calm >= (p->need ? p->need : MTL_PACE_CALM)) {
        p->calm = 0;
        p->wish = 1;
    }
}
