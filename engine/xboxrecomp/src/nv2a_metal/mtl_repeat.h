/*
 * mtl_repeat.h -- a later combiner stage that repeats stage 0's texture layer (opt-in per game).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * Some titles feed one base texture to two combiner stages: stage 0 = tex0 x diffuse x 2, then stage s =
 * tex_s x r0 x 2 where tex_s is the same image at the same coordinates, so the colour is squared (over-saturated).
 * For a game that turns it on (nv2a_mtl_set_repeat_layer_fix), such a stage passes r0 through instead. A heuristic for
 * such titles, not a hardware rule. Plain C, no Metal: the unit test runs all of it.
 */
#ifndef MTL_REPEAT_H
#define MTL_REPEAT_H

#include "../kernel/nv2a_backend.h"
#include "mtl_translate.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The first combiner stage s (1..3) of a fixed-function draw (xform 1) that repeats stage 0's layer, or 0. Only the
 * measured pattern matches:
 *   - stage 0: texture mode plain 2D (1); colour exactly tex0.rgb x diffuse.rgb (either order, C and D zero), the sum
 *     to r0 alone, no dot product, no mux, scale x1 or x2; texgen and texture matrix off;
 *   - at least 2 combiner stages; stage s: texture mode plain 2D, the same image, palette and texture words as stage 0
 *     (format, wrap, control, pitch, filter and LOD bias, size, palette, border); colour exactly tex_s.rgb x r0.rgb
 *     (either order, C and D zero), the sum to r0 alone, no dot product, no mux, scale x2; texgen and texture matrix
 *     off; its coordinates the same stored vertex array as stage 0's (address, type, size, stride);
 *   - no stage between them writes r0, colour or alpha (r0 is still stage 0's layer when stage s reads it);
 *   - not when the quad-clamp override applies to the draw (quad_clamped). */
int mr_repeat_layer_find(const XlCombState *cs, const Nv2aRawBatch *b, int quad_clamped);

/* Make stage s pass r0 through: colour r0 x one, C / D zero, the destination kept, no scale. Its alpha, only when it
 * is tex_s.a x r0.a (either order, C / D zero) summed into r0 alone with no mux at scale x1 or x2, becomes r0.a x one
 * with no scale; any other alpha is left exactly as it is. */
void mr_repeat_layer_apply(XlCombState *cs, int s);

/* The switch at a frame boundary: *on = game_value != 0 && env_allowed. 1 when that changed (the caller then lets go
 * of a held batch, so no batch carries a rewritten program across the change). */
int mr_switch_frame(int *on, int game_value, int env_allowed);
/* What the game asked for with nv2a_mtl_set_repeat_layer_fix (0 or 1), for the per-frame latch. Any thread. */
int mr_repeat_layer_requested(void);

#ifdef __cplusplus
}
#endif
#endif
