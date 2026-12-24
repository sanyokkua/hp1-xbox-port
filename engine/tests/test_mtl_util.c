/*
 * test_mtl_util.c -- unit tests of the Metal renderer's plain C helpers (mtl_util.c).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nv2a_metal/mtl_util.h"

static int s_fail, s_checks;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        s_checks++;                                                                  \
        if (!(cond)) {                                                               \
            s_fail++;                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                            \
    } while (0)

static void test_prims(void)
{
    uint32_t in[8] = { 10, 11, 12, 13, 14, 15, 16, 17 }, n;
    uint16_t o16[32];
    uint32_t o32[32];
    int mp;

    /* triangles drop a partial triangle */
    CHECK(mu_prim_plan(5, 7, &mp, &n) && mp == MU_PRIM_TRIANGLE && n == 6);
    CHECK(!mu_prim_plan(5, 2, &mp, &n));
    /* fan and polygon: (0, i, i + 1) */
    CHECK(mu_prim_plan(7, 5, &mp, &n) && mp == MU_PRIM_TRIANGLE && n == 9);
    mu_prim_indices16(7, in, 5, o16);
    CHECK(o16[0] == 10 && o16[1] == 11 && o16[2] == 12 && o16[3] == 10 && o16[4] == 12 && o16[5] == 13 &&
          o16[6] == 10 && o16[7] == 13 && o16[8] == 14);
    CHECK(mu_prim_plan(10, 4, &mp, &n) && n == 6);
    /* quads: (a, b, c), (a, c, d) */
    CHECK(mu_prim_plan(8, 8, &mp, &n) && mp == MU_PRIM_TRIANGLE && n == 12);
    mu_prim_indices32(8, in, 8, o32);
    CHECK(o32[0] == 10 && o32[1] == 11 && o32[2] == 12 && o32[3] == 10 && o32[4] == 12 && o32[5] == 13);
    CHECK(o32[6] == 14 && o32[11] == 17);
    /* line loop closes on the first index */
    CHECK(mu_prim_plan(3, 3, &mp, &n) && mp == MU_PRIM_LINE_STRIP && n == 4);
    mu_prim_indices16(3, in, 3, o16);
    CHECK(o16[3] == 10);
    /* strips and quad strips stay strips */
    CHECK(mu_prim_plan(6, 4, &mp, &n) && mp == MU_PRIM_TRIANGLE_STRIP && n == 4);
    CHECK(mu_prim_plan(9, 6, &mp, &n) && mp == MU_PRIM_TRIANGLE_STRIP && n == 6);
    CHECK(mu_prim_plan(1, 1, &mp, &n) && mp == MU_PRIM_POINT);
    CHECK(!mu_prim_plan(0, 9, &mp, &n) && !mu_prim_plan(11, 9, &mp, &n));
    CHECK(mu_prim_class(1) == MU_CLASS_POINTS && mu_prim_class(3) == MU_CLASS_LINES &&
          mu_prim_class(8) == MU_CLASS_TRIANGLES);
}

static void test_layout(void)
{
    CHECK(mu_tex_is_linear(0x12) && mu_tex_is_linear(0x1E) && !mu_tex_is_linear(0x06) && !mu_tex_is_linear(0x0C));
    CHECK(mu_tex_dxt_block(0x0C) == 8 && mu_tex_dxt_block(0x0F) == 16 && mu_tex_dxt_block(0x06) == 0);
    /* DXT1 256x256: 64x64 blocks of 8 bytes; a 2x2 level still takes a whole block */
    CHECK(mu_tex_level_bytes(0x0C, 256, 256) == 32768 && mu_tex_level_bytes(0x0C, 2, 2) == 8);
    CHECK(mu_tex_level_bytes(0x06, 16, 8) == 512 && mu_tex_level_bytes(0x0B, 16, 8) == 128);
    /* a 64x64 A8R8G8B8 cube face with 7 levels: 21844 bytes -> rounded up to 21888 */
    CHECK(mu_tex_face_stride(0x06, 64, 64, 7) == 21888);
    CHECK(mu_tex_face_stride(0x06, 64, 64, 1) == 16384);
    /* levels: the title's count, capped by the full chain, at least 1 */
    CHECK(mu_tex_levels(256, 64, 9) == 9 && mu_tex_levels(256, 64, 12) == 9 && mu_tex_levels(8, 8, 0) == 1);
    CHECK(mu_tex_levels(1, 1, 5) == 1);
}

static void test_unswizzle(void)
{
    /* 4x2: Morton order with u before v while both have bits, then u alone */
    uint32_t src[8], dst[8];
    uint8_t p8[8];
    uint32_t pal[2] = { 0xFF0000FFu, 0xFF00FF00u };
    for (uint32_t i = 0; i < 8; i++) {
        src[i] = i;
        p8[i] = (uint8_t)(i & 1 ? 1 : 7);    /* 7 is past the palette: reads entry 0 */
    }
    mu_unswizzle32(dst, (const uint8_t *)src, 4, 2, 0);
    /* (x, y) -> index: x0 -> bit 0, y0 -> bit 1, x1 -> bit 2 */
    CHECK(dst[0] == 0 && dst[1] == 1 && dst[2] == 4 && dst[3] == 5);
    CHECK(dst[4] == 2 && dst[5] == 3 && dst[6] == 6 && dst[7] == 7);
    mu_unswizzle32(dst, (const uint8_t *)src, 4, 2, 1);
    CHECK(dst[0] == 0xFF000000u && dst[7] == 0xFF000007u);
    mu_unswizzle_p8(dst, p8, 4, 2, pal, 2);
    CHECK(dst[0] == pal[0] && dst[1] == pal[1]);
}

static void test_hashes(void)
{
    static uint8_t a[4096], b[4096];
    memset(a, 0x5A, sizeof a);
    memcpy(b, a, sizeof b);
    CHECK(mu_hash_sampled(a, sizeof a) == mu_hash_sampled(b, sizeof b));
    b[4095] ^= 1;                            /* the last word always counts */
    CHECK(mu_hash_sampled(a, sizeof a) != mu_hash_sampled(b, sizeof b));
    b[4095] ^= 1;
    b[1001] ^= 1;                            /* full hash sees every byte */
    CHECK(mu_hash_full(a, sizeof a) != mu_hash_full(b, sizeof b));
    CHECK(mu_hash_full(a, 3) != mu_hash_full(a, 4));
}

static void test_rects(void)
{
    MuRect r;
    /* clear rect: inclusive ends, AA 2x2, clamp to the title size */
    r = mu_clear_rect(639u << 16, 479u << 16, 2, 2, 1280, 960);
    CHECK(r.x0 == 0 && r.x1 == 1280 && r.y0 == 0 && r.y1 == 960);
    r = mu_clear_rect(10u | 19u << 16, 0u | 9999u << 16, 1, 1, 640, 480);
    CHECK(r.x0 == 10 && r.x1 == 20 && r.y1 == 480);
    /* scissor: x | width << 16, empty -> whole */
    r = mu_scissor_rect(8u | 100u << 16, 4u | 50u << 16, 2, 1, 1280, 480);
    CHECK(r.x0 == 16 && r.x1 == 216 && r.y0 == 4 && r.y1 == 54);
    r = mu_scissor_rect(0, 0, 1, 1, 640, 480);
    CHECK(r.x0 == 0 && r.x1 == 640 && r.y1 == 480);
    /* title to stored pixels, round half up */
    r = mu_rect_to_stored((MuRect){ 1, 1, 639, 479 }, 640, 480, 960, 720);
    CHECK(r.x0 == 2 && r.y0 == 2 && r.x1 == 959 && r.y1 == 719);
    CHECK(mu_snap_half(640, 640) == 0.5f && mu_snap_half(640, 2560) == 0.125f && mu_snap_half(640, 0) == 0.5f);
}

static void test_bmp(void)
{
    const char *path = "test_mtl_util.bmp";
    uint8_t px[2 * 2 * 4] = { 1, 2, 3, 0, 4, 5, 6, 0, 7, 8, 9, 0, 10, 11, 12, 0 }, file[70];
    FILE *f;
    size_t n;
    CHECK(mu_write_bmp(path, px, 2, 2, 8));
    f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f)
        return;
    n = fread(file, 1, sizeof file, f);
    fclose(f);
    remove(path);
    CHECK(n == 54 + 16);                     /* rows padded to 8 bytes */
    CHECK(file[0] == 'B' && file[28] == 24);
    CHECK(file[54] == 7 && file[57] == 10);  /* bottom row first, BGR */
    CHECK(file[62] == 1 && file[65] == 4);
}

static void test_target_rules(void)
{
    /* F9: P8 and DXT binds never stand for a render target; the formats a target can have do */
    /* a 2D screen quad's coordinates: every value in [-0.001, 1.001], spanning more than 0.5 */
    {
        const float tile[8] = { 0, 0, 1, 0, 0, 1, 1, 1 }, edge[8] = { -0.0005f, 0, 1.0009f, 0, 0, 1, 1, 1 };
        const float small[8] = { 0.2f, 0.2f, 0.6f, 0.2f, 0.2f, 0.6f, 0.6f, 0.6f };   /* span 0.4 */
        const float out[8] = { 0, 0, 1.01f, 0, 0, 1, 1, 1 }, texels[8] = { 0, 0, 256, 0, 0, 256, 256, 256 };
        const float nan[8] = { 0, 0, 1, 0, 0, 1, 1, NAN };
        CHECK(mu_unit_span_uv(tile, 4) && mu_unit_span_uv(edge, 4));
        CHECK(!mu_unit_span_uv(small, 4) && !mu_unit_span_uv(out, 4) && !mu_unit_span_uv(texels, 4));
        CHECK(!mu_unit_span_uv(nan, 4) && !mu_unit_span_uv(tile, 0));
    }
    /* colour formats without alpha (X1R5G5B5, R5G6B5, X8R8G8B8, swizzled and linear): a target read through one
     * reads alpha 1 */
    CHECK(mu_tex_no_alpha(0x03) && mu_tex_no_alpha(0x05) && mu_tex_no_alpha(0x07) && mu_tex_no_alpha(0x11) &&
          mu_tex_no_alpha(0x1C) && mu_tex_no_alpha(0x1E));
    CHECK(!mu_tex_no_alpha(0x02) && !mu_tex_no_alpha(0x04) && !mu_tex_no_alpha(0x06) && !mu_tex_no_alpha(0x12) &&
          !mu_tex_no_alpha(0x1D) && !mu_tex_no_alpha(0x00));
    CHECK(mu_tex_never_target(0x0B) && mu_tex_never_target(0x0C) && mu_tex_never_target(0x0E) &&
          mu_tex_never_target(0x0F));
    CHECK(!mu_tex_never_target(0x06) && !mu_tex_never_target(0x07) && !mu_tex_never_target(0x12) &&
          !mu_tex_never_target(0x1E));
    /* F11: linear images hashed in full at the first use of a frame, by samples at later uses; others once */
    CHECK(mu_tex_check(0x12, 0, 1) == MU_CHECK_FULL);
    CHECK(mu_tex_check(0x24, 0, 1) == MU_CHECK_FULL);            /* YUY2 movie frames */
    CHECK(mu_tex_check(0x24, 0, 0) == MU_CHECK_SAMPLED);
    CHECK(mu_tex_check(0x06, 0, 1) == MU_CHECK_SAMPLED);
    CHECK(mu_tex_check(0x06, 0, 0) == MU_CHECK_NONE);
    CHECK(mu_tex_check(0x0B, 0, 1) == MU_CHECK_FULL);
    CHECK(mu_tex_check(0x0B, 1, 1) == MU_CHECK_SAMPLED);
    /* F7/F8: 1280-wide surface (pitch 1280 px): 640-wide clip reuses, taller clip grows, origin x 64 widens */
    CHECK(mu_target_fit(1280, 1280, 480, 1280, 1280, 480) == MU_FIT_REUSE);
    CHECK(mu_target_fit(1280, 1280, 480, 1280, 1280, 452) == MU_FIT_REUSE);
    CHECK(mu_target_fit(1280, 1280, 480, 1280, 1280, 720) == MU_FIT_GROW);
    CHECK(mu_target_fit(1280, 1280, 480, 1280, 1344, 480) == MU_FIT_GROW);
    CHECK(mu_target_fit(1280, 1344, 720, 1280, 1280, 480) == MU_FIT_REUSE);  /* narrower again: same target */
    CHECK(mu_target_fit(1280, 1280, 480, 640, 640, 480) == MU_FIT_NEW);      /* another pitch */
    CHECK(mu_target_fit(640, 640, 480, 0, 640, 480) == MU_FIT_REUSE);        /* same width: as before */
}

static void test_scene_votes(void)
{
    /* F20: the default profile needs 150 cold, 60 warm; a game's 40 / 16 */
    CHECK(!mu_scene_ready(149, 0, 150, 60) && mu_scene_ready(150, 0, 150, 60));
    CHECK(!mu_scene_ready(59, 1, 150, 60) && mu_scene_ready(60, 1, 150, 60));
    CHECK(!mu_scene_ready(39, 0, 40, 16) && mu_scene_ready(40, 0, 40, 16));
    CHECK(!mu_scene_ready(15, 1, 40, 16) && mu_scene_ready(16, 1, 40, 16));
    CHECK(mu_scene_may_replace(149, 150) && !mu_scene_may_replace(150, 150));
    CHECK(mu_scene_may_replace(39, 40) && !mu_scene_may_replace(40, 40));
}

static float half_at(const uint16_t *h, int i)
{
    _Float16 v;
    memcpy(&v, &h[i], sizeof v);
    return (float)v;
}

/* Signed texture channels (SET_TEXTURE_FILTER bits 28..31) to RGBA16Float. */
static void test_signed_texels(void)
{
    const uint32_t px[3] = { 0x80FF017Fu, 0x00800000u, 0xFF7F80FFu };
    uint16_t h[12];
    /* unsigned: b / 255, RGBA order */
    mu_tex_signed_rgba16f(px, 1, 0, h);
    CHECK(fabsf(half_at(h, 0) - 1.0f) < 1e-3f && fabsf(half_at(h, 1) - 1.0f / 255) < 1e-3f);
    CHECK(fabsf(half_at(h, 2) - 127.0f / 255) < 1e-3f && fabsf(half_at(h, 3) - 128.0f / 255) < 1e-3f);
    /* every channel signed: 0xFF -> -1/127, 0x01 -> 1/127, 0x7F -> 1, 0x80 -> -1 (clamped from -128/127) */
    mu_tex_signed_rgba16f(px, 3, 0xF, h);
    CHECK(fabsf(half_at(h, 0) + 1.0f / 127) < 1e-3f && fabsf(half_at(h, 1) - 1.0f / 127) < 1e-3f);
    CHECK(fabsf(half_at(h, 2) - 1.0f) < 1e-3f && half_at(h, 3) == -1.0f);
    CHECK(half_at(h, 4) == -1.0f && half_at(h, 5) == 0.0f && half_at(h, 6) == 0.0f && half_at(h, 7) == 0.0f);
    /* only B and G signed (a V8U8 / X8L8V8U8 bump map): R (luminance) and A stay unsigned */
    mu_tex_signed_rgba16f(&px[2], 1, 0xC, h);
    CHECK(fabsf(half_at(h, 0) - 127.0f / 255) < 1e-3f && half_at(h, 1) == -1.0f);
    CHECK(fabsf(half_at(h, 2) + 1.0f / 127) < 1e-3f && fabsf(half_at(h, 3) - 1.0f) < 1e-3f);
}

static void test_movie_hold(void)
{
    unsigned h = 0;
    CHECK(mu_movie_hold(0, 0, 10) == 0);            /* no movie: stays 0 */
    h = mu_movie_hold(0, 1, 10);                    /* a movie frame: N */
    CHECK(h == 10);
    for (unsigned want = 9;; want--) {              /* none since: N-1 ... 0, then stays 0 */
        h = mu_movie_hold(h, 0, 10);
        CHECK(h == want);
        if (!want)
            break;
    }
    CHECK(mu_movie_hold(h, 0, 10) == 0);
    CHECK(mu_movie_hold(3, 1, 10) == 10);           /* a new frame restarts the hold */
    CHECK(mu_movie_hold(0, 1, 0) == 0);             /* N 0: never held */
    CHECK(mu_movie_hold(1, 0, 10) == 0);
}

/* B6, C7, C8: what one present does. */
static void test_present_plan(void)
{
    uint32_t w, h;
    /* a drawable: shown on screen, counted by the FPS counter, its result handed back */
    CHECK(mu_present_plan(1, 1, 0) == MU_PRESENT_DRAWABLE);
    CHECK(mu_present_plan(1, 1, 1) == MU_PRESENT_DRAWABLE);
    /* no drawable: nothing without the overlay shot (the movie hold is not consumed), offscreen with it */
    CHECK(mu_present_plan(1, 0, 0) == MU_PRESENT_SKIP);
    CHECK(mu_present_plan(1, 0, 1) == MU_PRESENT_OFFSCREEN);
    /* a zero drawable size: the same */
    CHECK(mu_present_plan(0, 0, 0) == MU_PRESENT_SKIP);
    CHECK(mu_present_plan(0, 0, 1) == MU_PRESENT_OFFSCREEN);
    /* only a frame really composed moves the movie hold */
    CHECK(mu_present_shows(MU_PRESENT_DRAWABLE) && mu_present_shows(MU_PRESENT_OFFSCREEN) &&
          !mu_present_shows(MU_PRESENT_SKIP));
    /* the FPS counter counts on-screen presents only */
    CHECK(mu_present_counts_fps(MU_PRESENT_DRAWABLE) && !mu_present_counts_fps(MU_PRESENT_OFFSCREEN) &&
          !mu_present_counts_fps(MU_PRESENT_SKIP));
    /* the caller sees 0 for an offscreen frame (the idle overlay path keeps a pending shot, as before) */
    CHECK(mu_present_result(MU_PRESENT_DRAWABLE, 2) == 2 && mu_present_result(MU_PRESENT_OFFSCREEN, 2) == 0 &&
          mu_present_result(MU_PRESENT_SKIP, 1) == 0);
    /* RECOMP_FPS_COUNTER, read at renderer start */
    CHECK(mu_fps_counter_env("1") && !mu_fps_counter_env("0") && !mu_fps_counter_env("") && !mu_fps_counter_env(NULL));
    /* offscreen size: the drawable's, else the picture's, else 640 x 480 */
    mu_offscreen_size(1920, 1080, 1280, 960, &w, &h);
    CHECK(w == 1920 && h == 1080);
    mu_offscreen_size(0, 0, 1280, 960, &w, &h);
    CHECK(w == 1280 && h == 960);
    mu_offscreen_size(0.4, 700, 0, 0, &w, &h);
    CHECK(w == 640 && h == 480);
}

static void test_attr_reader(void)
{
    float v[4], f[2] = { 0.25f, -2.0f };
    uint8_t col[4] = { 0x00, 0x80, 0xFF, 0x40 };    /* B, G, R, A */
    int16_t sh[2] = { 32767, -32768 };
    mu_attr_value((const uint8_t *)f, 2, 2, v);
    CHECK(v[0] == 0.25f && v[1] == -2.0f && v[2] == 0.0f && v[3] == 1.0f);
    mu_attr_value(col, 0, 4, v);
    CHECK(v[0] == 1.0f && v[2] == 0.0f && v[3] == 0x40 / 255.0f);
    mu_attr_value((const uint8_t *)sh, 1, 2, v);
    CHECK(v[0] == 1.0f && v[1] == -1.0f);
    CHECK(mu_attr_span(2, 3) == 12 && mu_attr_span(1, 2) == 4 && mu_attr_span(0, 4) == 4);
    CHECK(mu_attr_type_known(5) && !mu_attr_type_known(3) && !mu_attr_type_known(6));
}

/* GPU time of command buffers in the order they are reported (seconds): what each adds. */
static void test_gpu_busy(void)
{
    static const struct { double start, end, ms; } rows[] = {
        { 1.000, 1.010, 10 },       /* the first */
        { 1.020, 1.035, 15 },       /* no overlap: all of it, not the gap before */
        { 1.030, 1.050, 15 },       /* overlaps the one before by 5 ms */
        { 1.050, 1.060, 10 },       /* starts where the one before ended */
        { 1.052, 1.058, 0 },        /* inside the one before */
        { 1.055, 1.070, 10 },       /* after that: still counted from 1.060 */
        { 1.090, 1.100, 10 },
        { 1.075, 1.085, 0 },        /* reported late, after a later one: nothing, and the next is not counted twice */
        { 1.095, 1.110, 10 } };
    double until = 0, sum = 0;
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        double ms = mu_gpu_busy_ms(&until, rows[i].start, rows[i].end);
        CHECK(fabs(ms - rows[i].ms) < 1e-6);
        sum += ms;
    }
    CHECK(sum <= (1.110 - 1.000) * 1e3);         /* never more than the time that passed */
    CHECK(until == 1.110);
}

int main(void)
{
    test_prims();
    test_layout();
    test_unswizzle();
    test_hashes();
    test_rects();
    test_bmp();
    test_target_rules();
    test_scene_votes();
    test_signed_texels();
    test_movie_hold();
    test_attr_reader();
    test_present_plan();
    test_gpu_busy();
    printf("mtl_util: %d checks, %d failed\n", s_checks, s_fail);
    return s_fail != 0;
}
