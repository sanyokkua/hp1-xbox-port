// SPDX-License-Identifier: MIT
/*
 * The 2D objects of the pushbuffer executor: NV062 (2D surfaces) and NV09F (image blit), what D3D's CopyRects
 * uses. No executor state: unit-tested (engine/tests/test_nv2a_2d.c).
 *
 * Which subchannel holds which object is learnt from the stream, not assumed: a subchannel's SET_OBJECT (method
 * 0x0000) names its object, and the blit's SET_CONTEXT_SURFACES (0x019C) names the surfaces object it copies
 * between. From then on:
 *   surfaces  0x0300 SET_COLOR_FORMAT, 0x0304 SET_PITCH (source low 16 bits, destination high 16),
 *             0x0308 SET_OFFSET_SOURCE, 0x030C SET_OFFSET_DESTIN (DMA offsets, resolved like the 3D surfaces')
 *   blit      0x0300 POINT_IN (y << 16 | x), 0x0304 POINT_OUT, 0x0308 SIZE (h << 16 | w): SIZE starts the copy.
 * These offsets alias 3D methods (0x0308 is SET_CULL_FACE_ENABLE): they never touch the 3D state.
 */
#ifndef NV2A_2D_H
#define NV2A_2D_H

#include <stdint.h>
#include "nv2a_backend.h"

typedef struct {
    uint32_t handle[8];         /* SET_OBJECT per subchannel */
    int surf_subch, blit_subch; /* -1: not known yet */
    uint32_t format, pitch, src_offset, dst_offset;
    uint32_t point_in, point_out;
} Nv2a2d;

void nv2a_2d_reset(Nv2a2d *s);
/* A method on a subchannel other than 0. 0: not a 2D method this module knows; 1: taken; 2: taken, and *out is
 * a copy to carry out now (offsets still DMA offsets: the caller resolves src_va / dst_va). */
int nv2a_2d_method(Nv2a2d *s, uint32_t subch, uint32_t method, uint32_t param, Nv2aCopyRect *out);
/* Bytes per pixel of an NV062 colour format (1 Y8, 2-5 16-bit, 6/7/0xA/0xB 32-bit); 0 unknown. */
uint32_t nv2a_2d_bpp(uint32_t format);
/* The copy in guest memory: rows of w * bpp bytes; overlapping rows are safe. */
void nv2a_2d_copy_bytes(uint8_t *dst_base, const uint8_t *src_base, const Nv2aCopyRect *c);

#endif
