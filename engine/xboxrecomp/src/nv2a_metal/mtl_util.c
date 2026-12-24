/*
 * mtl_util.c -- plain C helpers of the Metal renderer (see mtl_util.h).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#include "mtl_util.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../d3d/d3d8_swizzle.h"   /* xbox_swizzle_masks: the executor's own Morton layout */

/* ======================================================================
 * Primitives
 * ====================================================================== */

int mu_prim_class(uint32_t p)
{
    return p == 1 ? MU_CLASS_POINTS : p >= 2 && p <= 4 ? MU_CLASS_LINES : MU_CLASS_TRIANGLES;
}

int mu_prim_plan(uint32_t p, uint32_t n, int *mp, uint32_t *count)
{
    *mp = MU_PRIM_NONE;
    *count = 0;
    switch (p) {
    case 1: *mp = MU_PRIM_POINT; *count = n; break;
    case 2: if (n >= 2) { *mp = MU_PRIM_LINE; *count = n & ~1u; } break;
    case 3: if (n >= 2) { *mp = MU_PRIM_LINE_STRIP; *count = n + 1; } break;
    case 4: if (n >= 2) { *mp = MU_PRIM_LINE_STRIP; *count = n; } break;
    case 5: if (n >= 3) { *mp = MU_PRIM_TRIANGLE; *count = n - n % 3; } break;
    case 6: case 9: if (n >= 3) { *mp = MU_PRIM_TRIANGLE_STRIP; *count = n; } break;
    case 7: case 10: if (n >= 3) { *mp = MU_PRIM_TRIANGLE; *count = 3 * (n - 2); } break;
    case 8: if (n >= 4) { *mp = MU_PRIM_TRIANGLE; *count = 6 * (n / 4); } break;
    default: break;
    }
    return *count != 0;
}

#define CONVERT(T)                                                                  \
    uint32_t i, k = 0;                                                              \
    switch (p) {                                                                    \
    case 3:                                                                         \
        for (i = 0; i < n; i++) out[k++] = (T)in[i];                                \
        out[k] = (T)in[0];                                                          \
        break;                                                                      \
    case 7: case 10:                                                                \
        for (i = 1; i + 1 < n; i++) {                                               \
            out[k++] = (T)in[0]; out[k++] = (T)in[i]; out[k++] = (T)in[i + 1];      \
        }                                                                           \
        break;                                                                      \
    case 8:                                                                         \
        for (i = 0; i + 3 < n; i += 4) {                                            \
            out[k++] = (T)in[i]; out[k++] = (T)in[i + 1]; out[k++] = (T)in[i + 2];  \
            out[k++] = (T)in[i]; out[k++] = (T)in[i + 2]; out[k++] = (T)in[i + 3];  \
        }                                                                           \
        break;                                                                      \
    default: {                                                                      \
        uint32_t c;                                                                 \
        int mp;                                                                     \
        mu_prim_plan(p, n, &mp, &c);                                                \
        for (i = 0; i < c; i++) out[i] = (T)in[i];                                  \
        break;                                                                      \
    }                                                                               \
    }

void mu_prim_indices16(uint32_t p, const uint32_t *in, uint32_t n, uint16_t *out) { CONVERT(uint16_t) }
void mu_prim_indices32(uint32_t p, const uint32_t *in, uint32_t n, uint32_t *out) { CONVERT(uint32_t) }

/* ======================================================================
 * Texture layout
 * ====================================================================== */

int mu_tex_is_linear(uint32_t c)
{
    return (c >= 0x10 && c <= 0x18) || (c >= 0x1B && c <= 0x20) || (c >= 0x24 && c <= 0x26) ||
           (c >= 0x2E && c <= 0x31) || (c >= 0x34 && c <= 0x37) || c == 0x40 || c == 0x41 ||
           (c >= 0x43 && c <= 0x46);
}

uint32_t mu_tex_dxt_block(uint32_t c)
{
    return c == 0x0C ? 8 : (c == 0x0E || c == 0x0F) ? 16 : 0;
}

uint32_t mu_tex_bpp(uint32_t c)
{
    switch (c) {
    case 0x00: case 0x01: case 0x0B: case 0x13: case 0x19: case 0x1B: case 0x1F:
        return 1;
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x10: case 0x11: case 0x1A: case 0x1C: case 0x1D:
    case 0x20: case 0x24: case 0x25: case 0x27: case 0x28: case 0x29: case 0x2C: case 0x2D: case 0x30:
    case 0x31: case 0x32: case 0x35: case 0x37: case 0x38: case 0x39:
        return 2;
    default:
        return 4;
    }
}

size_t mu_tex_level_bytes(uint32_t c, uint32_t w, uint32_t h)
{
    uint32_t blk = mu_tex_dxt_block(c);
    if (blk)
        return (size_t)((w + 3) / 4) * ((h + 3) / 4) * blk;
    return (size_t)w * h * mu_tex_bpp(c);
}

size_t mu_tex_face_stride(uint32_t c, uint32_t w, uint32_t h, uint32_t levels)
{
    size_t sum = 0;
    uint32_t i;
    if (!levels)
        levels = 1;
    for (i = 0; i < levels; i++) {
        sum += mu_tex_level_bytes(c, w, h);
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    return (sum + 127) & ~(size_t)127;
}

uint32_t mu_tex_levels(uint32_t w, uint32_t h, uint32_t title)
{
    uint32_t m = w > h ? w : h, full = 1;
    while (m > 1) {
        m >>= 1;
        full++;
    }
    if (!title)
        title = 1;
    return title < full ? title : full;
}

void mu_unswizzle32(uint32_t *dst, const uint8_t *src, uint32_t w, uint32_t h, int force_alpha)
{
    uint32_t mx, my, oy = 0, x, y;
    const uint32_t *s = (const uint32_t *)src;
    uint32_t or_mask = force_alpha ? 0xFF000000u : 0;
    xbox_swizzle_masks(w, h, &mx, &my);
    for (y = 0; y < h; y++) {
        uint32_t ox = 0, *row = dst + (size_t)y * w;
        for (x = 0; x < w; x++) {
            uint32_t v;
            memcpy(&v, s + (oy | ox), 4);
            row[x] = v | or_mask;
            ox = (ox - mx) & mx;
        }
        oy = (oy - my) & my;
    }
}

void mu_unswizzle_p8(uint32_t *dst, const uint8_t *src, uint32_t w, uint32_t h,
                     const uint32_t *pal, uint32_t entries)
{
    uint32_t mx, my, oy = 0, x, y;
    xbox_swizzle_masks(w, h, &mx, &my);
    for (y = 0; y < h; y++) {
        uint32_t ox = 0, *row = dst + (size_t)y * w;
        for (x = 0; x < w; x++) {
            uint32_t i = src[oy | ox];
            row[x] = pal[i < entries ? i : 0];
            ox = (ox - mx) & mx;
        }
        oy = (oy - my) & my;
    }
}

uint32_t mu_hash_sampled(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u, v;
    size_t step, i;
    if (n < 4) {
        for (i = 0; i < n; i++)
            h = (h ^ p[i]) * 16777619u;
        return h;
    }
    step = (n / 256) & ~(size_t)3;
    if (step < 4)
        step = 4;
    for (i = 0; i + 4 <= n; i += step) {
        memcpy(&v, p + i, 4);
        h = (h ^ v) * 16777619u;
    }
    memcpy(&v, p + n - 4, 4);
    return (h ^ v) * 16777619u;
}

uint32_t mu_hash_full(const uint8_t *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull, v;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x100000001b3ull;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return (uint32_t)(h ^ (h >> 32));
}

/* ======================================================================
 * Rectangles
 * ====================================================================== */

/* One coordinate from title pixels to stored pixels, rounded half up. */
static uint32_t scale_coord(uint32_t v, uint32_t from, uint32_t to)
{
    if (!from)
        return v;
    return (uint32_t)floor((double)v * to / from + 0.5);
}

MuRect mu_rect_to_stored(MuRect r, uint32_t title_w, uint32_t title_h, uint32_t store_w, uint32_t store_h)
{
    MuRect o;
    o.x0 = scale_coord(r.x0, title_w, store_w);
    o.x1 = scale_coord(r.x1, title_w, store_w);
    o.y0 = scale_coord(r.y0, title_h, store_h);
    o.y1 = scale_coord(r.y1, title_h, store_h);
    o.x1 = o.x1 > store_w ? store_w : o.x1;
    o.y1 = o.y1 > store_h ? store_h : o.y1;
    return o;
}

static uint32_t clampu(uint32_t v, uint32_t hi) { return v > hi ? hi : v; }

MuRect mu_clear_rect(uint32_t horiz, uint32_t vert, uint32_t ax, uint32_t ay, uint32_t tw, uint32_t th)
{
    MuRect r;
    r.x0 = clampu((horiz & 0xFFFF) * ax, tw);
    r.x1 = clampu(((horiz >> 16) + 1) * ax, tw);
    r.y0 = clampu((vert & 0xFFFF) * ay, th);
    r.y1 = clampu(((vert >> 16) + 1) * ay, th);
    return r;
}

MuRect mu_scissor_rect(uint32_t horiz, uint32_t vert, uint32_t ax, uint32_t ay, uint32_t tw, uint32_t th)
{
    MuRect r;
    r.x0 = clampu((horiz & 0xFFFF) * ax, tw);
    r.x1 = clampu(r.x0 + (horiz >> 16) * ax, tw);
    r.y0 = clampu((vert & 0xFFFF) * ay, th);
    r.y1 = clampu(r.y0 + (vert >> 16) * ay, th);
    if (r.x1 <= r.x0 || r.y1 <= r.y0) {
        r.x0 = r.y0 = 0;
        r.x1 = tw;
        r.y1 = th;
    }
    return r;
}

float mu_snap_half(uint32_t title, uint32_t stored)
{
    return stored ? 0.5f * (float)title / (float)stored : 0.5f;
}

/* ======================================================================
 * BMP
 * ====================================================================== */

static void le32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

int mu_write_bmp(const char *path, const uint8_t *bgra, uint32_t w, uint32_t h, size_t row_bytes)
{
    uint8_t hdr[54] = { 'B', 'M' };
    uint32_t row = (w * 3 + 3) & ~3u, y, x;
    uint8_t line[3 * 16384 + 4];
    FILE *f;
    if (w > 16384 || !(f = fopen(path, "wb")))
        return 0;
    le32(hdr + 2, 54 + row * h);
    le32(hdr + 10, 54);
    le32(hdr + 14, 40);
    le32(hdr + 18, w);
    le32(hdr + 22, h);
    hdr[26] = 1;
    hdr[28] = 24;
    le32(hdr + 34, row * h);
    fwrite(hdr, 1, sizeof hdr, f);
    memset(line, 0, sizeof line);
    for (y = h; y-- > 0;) {
        const uint8_t *s = bgra + (size_t)y * row_bytes;
        for (x = 0; x < w; x++) {
            line[3 * x] = s[4 * x];
            line[3 * x + 1] = s[4 * x + 1];
            line[3 * x + 2] = s[4 * x + 2];
        }
        fwrite(line, 1, row, f);
    }
    return fclose(f) == 0;
}

/* ======================================================================
 * Render targets and the texture cache
 * ====================================================================== */

int mu_tex_never_target(uint32_t color)
{
    return color == 0x0B || color == 0x0C || color == 0x0E || color == 0x0F;
}

int mu_tex_no_alpha(uint32_t color)
{
    return color == 0x03 || color == 0x05 || color == 0x07 || color == 0x11 || color == 0x1C || color == 0x1E;
}

void mu_tex_signed_rgba16f(const uint32_t *argb, size_t n, unsigned sign, uint16_t *out)
{
    /* RGBA order: R is ARGB bits 16..23 (sign bit 1), G 8..15 (bit 2), B 0..7 (bit 3), A 24..31 (bit 0) */
    static const int shift[4] = { 16, 8, 0, 24 }, flag[4] = { 2, 4, 8, 1 };
    for (size_t i = 0; i < n; i++)
        for (int c = 0; c < 4; c++) {
            uint32_t b = (argb[i] >> shift[c]) & 0xFFu;
            float v = (sign & (unsigned)flag[c]) ? (float)(int8_t)b / 127.0f : (float)b / 255.0f;
            _Float16 h = (_Float16)(v < -1.0f ? -1.0f : v);
            memcpy(&out[4 * i + (size_t)c], &h, sizeof h);
        }
}

int mu_unit_span_uv(const float *uv, unsigned n)
{
    float lo = 2.0f, hi = -2.0f;
    if (!n)
        return 0;
    for (unsigned i = 0; i < 2 * n; i++) {
        float v = uv[i];
        if (!(v >= -0.001f && v <= 1.001f))       /* NaN fails too */
            return 0;
        lo = v < lo ? v : lo;
        hi = v > hi ? v : hi;
    }
    return hi - lo > 0.5f;
}

int mu_tex_check(uint32_t color, int is_cube, int first_use_in_frame)
{
    if (mu_tex_is_linear(color) && !is_cube)
        return first_use_in_frame ? MU_CHECK_FULL : MU_CHECK_SAMPLED;
    if (!first_use_in_frame)
        return MU_CHECK_NONE;
    return color == 0x0B && !is_cube ? MU_CHECK_FULL : MU_CHECK_SAMPLED;
}

int mu_target_fit(uint32_t have_pitch_w, uint32_t have_w, uint32_t have_h, uint32_t pitch_w, uint32_t w, uint32_t h)
{
    if (have_w == w && have_h >= h)
        return MU_FIT_REUSE;
    if (have_pitch_w != pitch_w)
        return MU_FIT_NEW;
    return w <= have_w && h <= have_h ? MU_FIT_REUSE : MU_FIT_GROW;
}

int mu_scene_ready(uint32_t votes, int warm, uint32_t cold, uint32_t warm_need)
{
    return votes >= (warm ? warm_need : cold);
}

int mu_scene_may_replace(uint32_t votes, uint32_t cold)
{
    return votes < cold;
}

unsigned mu_movie_hold(unsigned hold, int seen, unsigned n)
{
    if (seen)
        return n;
    return hold ? hold - 1 : 0;
}

int mu_present_plan(int size_ok, int got_drawable, int overlay_shot)
{
    if (size_ok && got_drawable)
        return MU_PRESENT_DRAWABLE;
    return overlay_shot ? MU_PRESENT_OFFSCREEN : MU_PRESENT_SKIP;
}

int mu_present_shows(int plan)
{
    return plan != MU_PRESENT_SKIP;
}

int mu_present_counts_fps(int plan)
{
    return plan == MU_PRESENT_DRAWABLE;
}

int mu_present_result(int plan, int shown)
{
    return plan == MU_PRESENT_DRAWABLE ? shown : 0;
}

void mu_offscreen_size(double drawable_w, double drawable_h, uint32_t pic_w, uint32_t pic_h, uint32_t *w, uint32_t *h)
{
    if (drawable_w >= 1 && drawable_h >= 1) {
        *w = (uint32_t)drawable_w;
        *h = (uint32_t)drawable_h;
    } else if (pic_w && pic_h) {
        *w = pic_w;
        *h = pic_h;
    } else {
        *w = 640;
        *h = 480;
    }
}

double mu_gpu_busy_ms(double *busy_until, double start, double end)
{
    double from = fmax(start, *busy_until);
    if (end <= from)
        return 0.0;
    *busy_until = end;
    return (end - from) * 1e3;
}

int mu_fps_counter_env(const char *value)
{
    return value && value[0] == '1';
}
