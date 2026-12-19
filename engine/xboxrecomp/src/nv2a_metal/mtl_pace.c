/*
 * mtl_pace.c -- see mtl_pace.h.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#include "mtl_pace.h"

#include <math.h>

double mtl_pace_target(MtlPace *p, double vblank, double refresh, double shown)
{
    double t;
    if (p->lead <= 0)
        p->lead = MTL_PACE_LEAD_START;
    t = vblank + p->lead * refresh;
    if (shown > 0.0 && refresh > 0.0)
        t = shown + floor((t - shown) / refresh + 0.5) * refresh;
    return t;
}

int mtl_pace_late(double target, double shown, double refresh)
{
    double late = shown - target;
    return refresh > 0.0 && late > refresh * 0.5 && late < refresh * 1.5;
}

void mtl_pace_grow(MtlPace *p)
{
    if (p->lead < MTL_PACE_LEAD_MAX) {
        p->lead++;
        p->grown++;
    }
}
