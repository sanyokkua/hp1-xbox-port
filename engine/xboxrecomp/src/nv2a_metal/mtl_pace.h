/*
 * mtl_pace.h -- which display refresh shows a frame (RECOMP_PRESENT default: display sync, paced).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * The flip that ends a frame is handed to Metal just after the emulated vblank that retires it. Shown "as soon as
 * possible", a frame appears at the first display refresh after its GPU work ends, 12-19 ms later, so on a 120 Hz
 * panel (8.3 ms refreshes) one steady 30 fps cadence came out as 3, 4 or 5 refreshes a frame. Instead each frame is
 * shown at a fixed delay after its own vblank, `lead`, a whole number of refreshes: the vblanks are evenly spaced, so
 * the frames are too. The time asked for is put on the display's own grid, a whole number of refreshes after the
 * last frame it showed: a ProMotion panel shows a frame at its own next step after the time asked for (seen: 0.6 ms
 * early or 3.4 ms late), so a time off its grid came out a refresh early or late by turns. The phase lock
 * (nv2a_post_pace_shown) keeps the vblanks on that grid, so the rounding never sits half way. A frame
 * shown one refresh after its target makes `lead` one refresh longer (up to 4); it never shrinks within a run.
 * Pure functions, no Metal: tests/test_mtl_pace.c.
 */
#ifndef MTL_PACE_H
#define MTL_PACE_H

typedef struct MtlPace {
    int lead;               /* refreshes between a frame's vblank and the refresh that shows it; 0 = not set yet */
    unsigned grown;         /* times lead grew */
} MtlPace;

#define MTL_PACE_LEAD_START 2   /* 16.7 ms at 120 Hz, 33.3 ms at 60 Hz */
#define MTL_PACE_LEAD_MAX 4

/* The refresh that shows a frame whose vblank was at `vblank` (s, the display's clock); `refresh`: the panel's
 * refresh period (s); `shown`: when the display last showed a frame (s, <= 0: none yet), its grid. */
double mtl_pace_target(MtlPace *p, double vblank, double refresh, double shown);

/* A frame aimed at `target` was shown at `shown`. Returns 1 when it was a refresh late (then later frames need a
 * longer lead: call mtl_pace_grow), 0 when on time or when far later (a hitch, not a too-short lead). */
int mtl_pace_late(double target, double shown, double refresh);

/* One refresh more of lead, up to MTL_PACE_LEAD_MAX. */
void mtl_pace_grow(MtlPace *p);

#endif
