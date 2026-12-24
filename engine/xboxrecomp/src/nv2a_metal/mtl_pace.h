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
 * (nv2a_post_pace_shown) keeps the vblanks on that grid, so the rounding never sits half way. The display may show
 * every frame the same number of refreshes after its target (seen: one, 3362 of 3367 frames, whatever the lead): that
 * is even, and no lead changes it. Frames shown a refresh later than the others of their lead are uneven: the third
 * within MTL_PACE_LATE_SPAN or so frames makes `lead` one refresh longer (up to 4); a single one is left alone, since
 * the change would be a second uneven step. It gets shorter again only on
 * evidence: when every frame of MTL_PACE_CALM in a row was ready early enough for the shorter lead too, and then at
 * the first frame whose target stays free of the frame before it. A shortened lead that turns out too short within
 * its first MTL_PACE_TRIAL frames doubles the proof the next try needs, so the cadence does not swing. What frames
 * report counts only for the lead they were shown with (`gen`): frames already queued when it changes say nothing.
 * Pure functions, no Metal: tests/test_mtl_pace.c.
 */
#ifndef MTL_PACE_H
#define MTL_PACE_H

typedef struct MtlPace {
    int lead;               /* refreshes between a frame's vblank and the refresh that shows it; 0 = not set yet */
    unsigned gen;           /* times lead changed: a frame takes the value it was aimed with */
    unsigned grown, shrunk; /* times lead got longer, shorter */
    int calm;               /* frames in a row that were ready a refresh early */
    int need;               /* calm frames asked for before a shrink; 0 = MTL_PACE_CALM */
    int trial;              /* frames left in which a shortened lead still has to prove itself */
    int wish;               /* shrink at the next frame that has room */
    int base;               /* refreshes from target to screen of this lead's earliest frame, plus 1; 0 = none yet */
    int late;               /* frames until the late ones seen are forgotten */
    double last;            /* the last frame's target */
} MtlPace;

#define MTL_PACE_LEAD_START 2   /* 16.7 ms at 120 Hz, 33.3 ms at 60 Hz */
#define MTL_PACE_LEAD_MAX 4
#define MTL_PACE_CALM 90        /* 3 s at 30 fps, 1.5 s at 60 */
#define MTL_PACE_TRIAL 1200     /* 40 s at 30 fps */
#define MTL_PACE_LATE_SPAN 60   /* frames after which a late one is forgotten */
#define MTL_PACE_CALM_MAX 5760  /* 3 min at 30 fps */
#define MTL_PACE_MARGIN 0.002   /* s a frame must be ready before the refresh that shows it */

/* The refresh that shows a frame whose vblank was at `vblank` (s, the display's clock); `refresh`: the panel's
 * refresh period (s); `shown`: when the display last showed a frame (s, <= 0: none yet), its grid. A wished shrink
 * is done here. */
double mtl_pace_target(MtlPace *p, double vblank, double refresh, double shown);

/* A frame of `gen` aimed at `target` was shown at `shown`: one refresh later than the earliest of its lead is late,
 * and the third late one close together makes the lead longer. Shown early, or far later (a hitch, not a too-short lead): nothing. */
void mtl_pace_shown(MtlPace *p, unsigned gen, double target, double shown, double refresh);

/* One refresh more of lead for frames of `gen`, up to MTL_PACE_LEAD_MAX (mtl_pace_shown calls it). */
void mtl_pace_grow(MtlPace *p, unsigned gen);

/* The picture of a frame of `gen` was ready `spare` seconds before its target (negative: after it, or unknown). */
void mtl_pace_ready(MtlPace *p, unsigned gen, double spare, double refresh);

#endif
