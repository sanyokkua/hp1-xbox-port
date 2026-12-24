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
#include <string.h>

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

/* ---- render targets and the texture cache ---- */
/* A colour format no render target has (P8, DXT1, DXT3, DXT5): a bind in it reads the guest bytes even where a
 * render target lives at the same address. */
int mu_tex_never_target(uint32_t color);
/* A colour format without alpha (X1R5G5B5, R5G6B5, X8R8G8B8; swizzled 0x03 0x05 0x07, linear 0x1C 0x11 0x1E): a
 * render target sampled through it reads alpha 1, whatever alpha the target's pixels hold. */
int mu_tex_no_alpha(uint32_t color);
/* SET_TEXTURE_FILTER bits 28..31 (A, R, G, B SIGNED; the title's D3DTSS_COLORSIGN): a channel so marked holds a
 * two's-complement byte, read as max(b / 127, -1); the others read b / 255. Converts n decoded ARGB8 texels to
 * RGBA16Float (4 halves each, as uint16 bits) for a texture uploaded in that format. sign = filter >> 28. */
void mu_tex_signed_rgba16f(const uint32_t *argb, size_t n, unsigned sign, uint16_t *out);
/* n (u, v) pairs, interleaved: 1 when every value lies in [-0.001, 1.001] and the values span more than 0.5 (a
 * screen quad's coordinates over one whole tile). For nv2a_mtl_quad_clamp; a heuristic, not a hardware rule. */
int mu_unit_span_uv(const float *uv, unsigned n);
/* Which content check a cached texture gets at a use. Linear images are hashed in full at their first use in a
 * frame, and by samples at later uses in the same frame (a sample change then hashes in full); the other formats
 * keep one check a frame (P8 in full, the rest by samples). */
enum { MU_CHECK_NONE, MU_CHECK_SAMPLED, MU_CHECK_FULL };
int mu_tex_check(uint32_t color, int is_cube, int first_use_in_frame);

/* A draw or clear at the address of a live render target: reuse it, grow it (its pixels stay where they are, the
 * new area is black), or make a new one. pitch_w: the pitch in pixels (0: none); w, h: the extent the clip needs.
 * Same width with enough height reuses (as before); with the same pitch a larger extent grows the target and a
 * smaller one reuses it; another pitch makes a new target. */
enum { MU_FIT_REUSE, MU_FIT_GROW, MU_FIT_NEW };
int mu_target_fit(uint32_t have_pitch_w, uint32_t have_w, uint32_t have_h, uint32_t pitch_w, uint32_t w, uint32_t h);

/* ---- the effects' scene detector (nv2a_post.m) ----
 * Depth-tested draws vote for their surface; the first draw without depth testing after `need` votes is the HUD,
 * and the effects run before it. need = cold before the effects ran in a recent frame, else warm. A new candidate
 * surface replaces the current one only while that one has fewer than `cold` votes. */
int mu_scene_ready(uint32_t votes, int warm, uint32_t cold, uint32_t warm_need);
int mu_scene_may_replace(uint32_t votes, uint32_t cold);

/* ---- movies drawn as textures (nv2a_mtl_movie_frame) ----
 * The 4:3 hold, counted in presents: a movie frame since the last present sets it to n, else it counts down to 0. */
unsigned mu_movie_hold(unsigned hold, int seen, unsigned n);

/* ---- one present ----
 * size_ok: the layer's drawable size is at least 1 x 1; got_drawable: nextDrawable gave one (asked only when size_ok);
 * overlay_shot: RECOMP_OVERLAY_SHOT, or a presented shot waits for this flip. A frame goes to the drawable, offscreen (no drawable or no size, overlay shot on:
 * composed for the shots, not presented) or nowhere. Headless runs never present and are not planned here. */
enum { MU_PRESENT_SKIP, MU_PRESENT_DRAWABLE, MU_PRESENT_OFFSCREEN };
int mu_present_plan(int size_ok, int got_drawable, int overlay_shot);
int mu_present_shows(int plan);         /* a frame was composed: the movie hold moves */
int mu_present_counts_fps(int plan);    /* the FPS counter counts it: on screen only */
int mu_present_result(int plan, int shown);   /* present()'s result: shown on screen, else 0 */
/* RECOMP_FPS_COUNTER: "1" turns the FPS counter on at start. */
int mu_fps_counter_env(const char *value);
/* The offscreen frame's size: the drawable's when at least 1 x 1, else the picture's when known, else 640 x 480. */
void mu_offscreen_size(double drawable_w, double drawable_h, uint32_t pic_w, uint32_t pic_h, uint32_t *w, uint32_t *h);

/* ---- stored vertex attributes (NV097 type codes: 0 D3DCOLOR (B, G, R, A bytes), 1 S1, 2 float, 4 UB, 5 S32K) ---- */
/* 1 for a type code the readers below know. */
static inline int mu_attr_type_known(uint32_t type)
{
    return type == 0 || type == 1 || type == 2 || type == 4 || type == 5;
}

/* Bytes one stored element occupies. */
static inline size_t mu_attr_span(uint32_t type, uint32_t size)
{
    if (type == 2)
        return 4u * size;
    if (type == 1 || type == 5)
        return 2u * size;
    return size;
}

/* One stored element read as the NV2A reads it; missing components (0, 0, 0, 1). */
static inline void mu_attr_value(const uint8_t *p, uint32_t type, uint32_t size, float *out)
{
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    if (size > 4)
        size = 4;
    for (uint32_t c = 0; c < size; c++) {
        int16_t sh;
        switch (type) {
        case 0:                                      /* bytes B, G, R, A */
            out[c] = p[c == 3 ? 3 : 2 - c] / 255.0f;
            break;
        case 1:
            memcpy(&sh, p + 2 * c, 2);
            out[c] = sh < -32767 ? -1.0f : sh / 32767.0f;
            break;
        case 2:
            memcpy(&out[c], p + 4 * c, 4);
            break;
        case 4:
            out[c] = p[c] / 255.0f;
            break;
        case 5:
            memcpy(&sh, p + 2 * c, 2);
            out[c] = (float)sh;
            break;
        default:
            break;
        }
    }
}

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

/* ---- GPU time ----
 * Milliseconds the GPU worked on a command buffer that ran from start to end (seconds), without the time already counted
 * for the buffers before it: buffers of consecutive frames overlap on the GPU (one's vertex work runs beside the other's
 * pixel work). *busy_until: the latest end so far, 0 at first. One reported after a later one counts what lies past it: 0. */
double mu_gpu_busy_ms(double *busy_until, double start, double end);

/* ---- BMP: 24-bit, rows bottom-up, from BGRA rows top-first ---- */
int mu_write_bmp(const char *path, const uint8_t *bgra, uint32_t w, uint32_t h, size_t row_bytes);

#ifdef __cplusplus
}
#endif
#endif
