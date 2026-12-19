// SPDX-License-Identifier: MIT
/*
 * Vertex helpers of the pushbuffer executor that need no executor state:
 * attribute formats, current-value methods, near-plane clipping and the
 * off-screen box test. Unit-tested (engine/tests/test_nv2a_exec.c).
 */
#ifndef NV2A_VTX_H
#define NV2A_VTX_H

#include <stdint.h>
#include "nv2a_backend.h"

/* NV097 SET_VERTEX_DATA_ARRAY_FORMAT type codes. */
enum { NV2A_T_D3DCOLOR = 0, NV2A_T_S1 = 1, NV2A_T_F = 2, NV2A_T_UB = 4, NV2A_T_S32K = 5, NV2A_T_CMP = 6 };

/* One stored element as floats; missing components (0, 0, 0, 1). 0 for an
 * unknown type (out then holds the defaults). */
int nv2a_attr_decode(uint32_t type, uint32_t size, const uint8_t *p, float out[4]);

/* Bytes one element of an INLINE_ARRAY vertex takes before dword padding. */
uint32_t nv2a_attr_inline_bytes(uint32_t type, uint32_t size);

/* SET_VERTEX_DATA2F/2S/4UB/4S/4F (0x1880 .. 0x1AFF): update the attribute's
 * current value. Returns 1 if `method` is one of them. */
int nv2a_vertex_data(uint32_t method, uint32_t param, float cur[16][4]);

/* Bounding box of `n` elements (position attribute) at `base`, stride apart.
 * Eligible: float size 1-4 (size 4: every w exactly 1), S1/S32K size <= 3.
 * Missing components are 0. Returns 0 when not eligible, a bound is not
 * finite, or an element holds a NaN. */
int nv2a_attr_box(uint32_t type, uint32_t size, uint32_t stride, const uint8_t *base,
                  uint32_t n, float lo[3], float hi[3]);

/* clip[i] = sum_j m[4i + j] * (p, 1)[j] */
void nv2a_ff_clip(const float m[16], const float p[3], float clip[4]);

/* Fixed-function transform of a position (w taken as 1) to real pixels.
 * 0 when w <= 1e-6 (behind the eye) or the result is not finite. */
int nv2a_ff_screen(const float m[16], const float vp_off[4], float sx, float sy,
                   const float p[3], float *x, float *y);

/* Is the screen box entirely beyond one edge of the clip rectangle, with a
 * 2-pixel margin? (real pixels) */
int nv2a_box_offscreen(float min_x, float max_x, float min_y, float max_y,
                       uint32_t clip_x, uint32_t clip_y, uint32_t clip_w, uint32_t clip_h);

/* Near-plane clip (w >= 1e-4) of a triangle of divided vertices. Writes 0, 3
 * or 4 points (a convex polygon in order) and returns the count. */
#define NV2A_NEAR_W 1e-4f
int nv2a_clip_near(const Nv2aVertex in[3], Nv2aVertex out[4]);

#endif /* NV2A_VTX_H */
