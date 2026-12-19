/*
 * mtl_util.h -- plain C helpers of the Metal renderer: primitive conversion, NV2A texture
 * layout, rectangles, change detection and the BMP writer.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * No Metal in here, so the unit tests can run all of it.
 */
#ifndef MTL_UTIL_H
#define MTL_UTIL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- primitives: NV2A SET_BEGIN_END ops to what Metal draws ---- */
enum { MU_PRIM_NONE, MU_PRIM_POINT, MU_PRIM_LINE, MU_PRIM_LINE_STRIP, MU_PRIM_TRIANGLE, MU_PRIM_TRIANGLE_STRIP };
enum { MU_CLASS_POINTS, MU_CLASS_LINES, MU_CLASS_TRIANGLES };
/* The Metal primitive (MU_PRIM_*) for an NV2A op and the number of indices it draws from n
 * input indices; 0 when there is nothing to draw. */
int mu_prim_plan(uint32_t nv2a_prim, uint32_t n, int *metal_prim, uint32_t *out_count);
int mu_prim_class(uint32_t nv2a_prim);
/* Write the converted index list (out_count entries from mu_prim_plan); 16 or 32 bits. */
void mu_prim_indices16(uint32_t nv2a_prim, const uint32_t *in, uint32_t n, uint16_t *out);
void mu_prim_indices32(uint32_t nv2a_prim, const uint32_t *in, uint32_t n, uint32_t *out);

/* ---- NV2A texture layout ---- */
int mu_tex_is_linear(uint32_t color);              /* image size from IMAGE_RECT, texel coordinates */
uint32_t mu_tex_dxt_block(uint32_t color);         /* bytes per 4x4 block (8 / 16), 0 if not DXT */
uint32_t mu_tex_bpp(uint32_t color);               /* bytes per texel of an uncompressed format */
size_t mu_tex_level_bytes(uint32_t color, uint32_t w, uint32_t h);
/* Guest bytes of one cube face: every level of the title's chain, rounded up to 128. */
size_t mu_tex_face_stride(uint32_t color, uint32_t w, uint32_t h, uint32_t levels);
/* 1 + floor(log2(max(w, h))) capped by the title's count (at least 1). */
uint32_t mu_tex_levels(uint32_t w, uint32_t h, uint32_t title_levels);

/* Unswizzle a w x h 32-bit image (Morton order, u bit before v bit) into rows; force_alpha
 * ORs 0xFF000000 into each texel (X8R8G8B8). */
void mu_unswizzle32(uint32_t *dst, const uint8_t *src, uint32_t w, uint32_t h, int force_alpha);
/* Unswizzle an 8-bit indexed image through a 32-bit ARGB palette of `entries` (an index past
 * the end reads entry 0). */
void mu_unswizzle_p8(uint32_t *dst, const uint8_t *src, uint32_t w, uint32_t h,
                     const uint32_t *palette, uint32_t entries);

/* Change detection: a 32-bit FNV-1a over ~256 words spread over the bytes, plus the last word. */
uint32_t mu_hash_sampled(const uint8_t *p, size_t n);
/* Every byte, 8 at a time (64-bit FNV-1a, folded). */
uint32_t mu_hash_full(const uint8_t *p, size_t n);

/* ---- rectangles ---- */
typedef struct { uint32_t x0, y0, x1, y1; } MuRect;     /* x1, y1 exclusive */
/* Title-pixel rectangle (AA already applied) to stored pixels, round half up. */
MuRect mu_rect_to_stored(MuRect r, uint32_t title_w, uint32_t title_h, uint32_t store_w, uint32_t store_h);
/* SET_CLEAR_RECT_HORIZONTAL / VERTICAL (inclusive ends) times AA, clamped to the title size. */
MuRect mu_clear_rect(uint32_t horiz, uint32_t vert, uint32_t aa_x, uint32_t aa_y, uint32_t tw, uint32_t th);
/* SET_SURFACE_CLIP_HORIZONTAL / VERTICAL (x | width << 16) times AA, clamped; empty -> whole. */
MuRect mu_scissor_rect(uint32_t horiz, uint32_t vert, uint32_t aa_x, uint32_t aa_y, uint32_t tw, uint32_t th);

/* Half a stored pixel in title pixels, for the vertex snap of one axis: 0.5 * title / stored. */
float mu_snap_half(uint32_t title, uint32_t stored);

/* ---- BMP: 24-bit, rows bottom-up, from BGRA rows top-first ---- */
int mu_write_bmp(const char *path, const uint8_t *bgra, uint32_t w, uint32_t h, size_t row_bytes);

#ifdef __cplusplus
}
#endif
#endif
