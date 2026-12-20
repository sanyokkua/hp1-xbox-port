/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * view.c -- the picture's shape (Picture 4:3 / 16:9 / Screen) and the Detail Distance research switch. The title draws 4:3 only, so the
 * port widens the view itself (Hor+; the shared 2D part is engine/src/common/wideview.c). The hooks are in hooks.c.
 *
 * The TV's shape. The runtime's widescreen flag stays on (the renderer shows the picture at the Picture row's shape
 * only then), but the title is told it has a 4:3 TV: XGetVideoFlags 0x18DD0B, the title's only query of the video
 * setting (ExQueryNonVolatileSetting 8; its one caller, the renderer init 0x159C60, tests only the PAL-60 bit 0x40),
 * answers without the widescreen bit 0x01, as with RECOMP_WIDESCREEN=0.
 *
 * 3D. The camera object keeps its horizontal projection scale at +0xE4 (cot of half the horizontal angle, 1.2 in play)
 * and the vertical one at +0xE8 (4/3 of it). The scene render 0x178440(camera) builds the frustum's planes from both,
 * sets the projection 0x15A2A0 from them, walks the portals and draws; the sorted list 0x177C60 is drawn after it.
 * For the passes that are seen (the world in play 0x141990 / 0x14196B, the cut frame 0x1410DD, the menus' 3D and the
 * world behind a UI screen through 0x178880) the scale at +0xE4 is divided by the widening for the time of that pass
 * only: from the scene render's start to the end of its sorted list. Frustum, culling and projection then agree, and
 * what comes into view at the sides is drawn. Two readers of the scale are game logic, and both run outside the pass,
 * so they keep the stock 4:3 value: the spell lock-on 0x153080 (drops the target when it leaves x -64..704) and the
 * boss's slot pick 0xBDF70 (the first slot that projects inside -1..1). Both check that the pass is closed. Mirrors
 * and the render-to-texture views (the Mirror of Erised, the Fat Lady, 0xDE580) keep 4:3: they draw into a picture of
 * fixed shape.
 *
 * 2D. All 2D goes through one immediate-mode stream in a 640x480 space: Begin 0x1654E0 (mode [0x35CE0C], 5..9 are
 * 2D), vertices of 0x20 bytes appended by 0x165750 (cursor [0x35CDF0] on the last one, index [0x35CE10] from the
 * element's first [0x35CE00]), drawn at the flush 0x1655F0. At the flush each element keeps its 4:3 shape: the HUD
 * (drawn by 0x151D50, 0x11A00, 0x1A630, 0x14FB70 in play, mode [0x3566E0] 2) goes to the picture's edges, everything
 * else (menus, pause, hint boxes, save screens, the spell reticle, subtitles) to the 4:3 middle; full-width rects
 * (letterbox bars 0x2A610, fades) stay full width; the movie frame (the rect called from 0x164413) and the loading
 * screen's picture (0x147CB8, with its progress bar's frame drawn in) are 4:3 pictures and go to the middle with bars.
 *
 * Detail Distance (research only: HP1_DETAIL). Before the world render 0x145380 hides each character farther than 3000.0 from the camera (the
 * compare at 0x1454E9, constant [0x20A07C]) in the camera's direction and lists it; after the render 0x1456D0 draws a
 * plain stand-in for each listed one nearer than 8000.0 ([0x20D924], 0x145796) and shows the character again. The
 * hidden state lasts only for the render. Both distances are scaled for the time of their call; neither function, nor
 * what it calls, reads the constant elsewhere (its other readers 0xE0C94, 0xE6BCC, 0xF8C6C, 0xF8CA1 are other
 * functions), so this is the same as patching the two compares.
 *
 * Drawing only: no game state is read or written but the camera's scale during the pass, the 2D vertices being drawn
 * and the two distances during their calls. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "nv2a_metal/mtl_renderer.h"
#include "recomp_funcs.h"
#include "common/wideview.h"
#include "view.h"

#define GAME_MODE      0x003566E0u   /* 2 play, 3 pause, 5 hint box, ... */
#define STREAM_MODE    0x0035CE0Cu   /* the 2D stream's Begin mode (5..9: 2D) */
#define STREAM_CURSOR  0x0035CDF0u   /* the last vertex written */
#define STREAM_FIRST   0x0035CE00u   /* the element's first vertex index */
#define STREAM_INDEX   0x0035CE10u   /* the next vertex index */
#define STREAM_PRIMS   0x0020F454u   /* mode -> primitive: 1 points, 2 lines, 3 line strip, 4 triangles, 5 strip, 6 fan */
#define CHAR_NEAR      0x0020A07Cu   /* 3000.0: characters farther are hidden for the render */
#define CHAR_STANDIN   0x0020D924u   /* 8000.0: hidden ones nearer get a stand-in */

/* Detail Distance research (HP1_DETAIL=<percent>, 100..): no settings row, as no run has shown a character hidden for
 * distance yet (level 6 and a walk in the level-7 hub: the hidden count [0x35679C] stayed 0). */
static int s_detail_pct = 100;

static int s_log = -1;   /* HP1_VIEW_LOG=1: what the view does; 2: also each 2D flush in the first frames of a mode */

static int view_log(void)
{
    if (s_log < 0)
        s_log = getenv("HP1_VIEW_LOG") ? atoi(getenv("HP1_VIEW_LOG")) : 0;
    return s_log;
}

extern volatile int nv2a_vk_square;   /* the renderer's Square Pixels (on by default) */

void hp1_view_init(void)
{
    /* Square Pixels off: the title draws its picture 1280 wide (2x across, the clip 1280x452), which at 16:9 already has
     * more columns than the picture's square grid (853); the renderer's square surfaces would thin it to that (a
     * blockier picture in an A/B shot at the same step). Off, the 1280 columns are scaled to the picture's shape at
     * present. */
    nv2a_vk_square = 0;
    /* Rooms have 80-170 depth-tested draws a frame: the default 150 votes (60 warm) left the effects off in 600 of
     * 600 frames. 40 cold, 16 warm (40 %). */
    nv2a_mtl_set_scene_votes(40, 16);
    if (getenv("HP1_DETAIL") && atoi(getenv("HP1_DETAIL")) > 100)
        s_detail_pct = atoi(getenv("HP1_DETAIL"));
}

/* XGetVideoFlags' answer as the title gets it: a 4:3 TV. */
uint32_t hp1_view_video_flags(uint32_t flags)
{
    return flags & ~0x01u;
}

/* ---- 3D ---------------------------------------------------------------------------------------------------------- */

static uint32_t s_cam;
static float s_stock, s_wide;
static int s_open;

void hp1_view_open(uint32_t cam)
{
    float s = wv_wide(), xs, ys;
    if (s_open || s == 1.0f || !cam)
        return;
    xs = MEMF(cam + 0xE4);
    ys = MEMF(cam + 0xE8);
    if (!(xs > 0.0f) || fabsf(ys / xs - 4.0f / 3.0f) > 0.01f)   /* only a 4:3 view (not the Fat Lady's effect camera) */
        return;
    s_cam = cam;
    s_stock = xs;
    s_wide = (float)((double)xs / s);
    MEMF(cam + 0xE4) = s_wide;
    s_open = 1;
}

void hp1_view_close(void)
{
    if (!s_open)
        return;
    if (MEMF(s_cam + 0xE4) == s_wide)
        MEMF(s_cam + 0xE4) = s_stock;
    else if (view_log())
        fprintf(stderr, "[view] the camera's scale changed during the pass: %g kept\n", (double)MEMF(s_cam + 0xE4));
    s_open = 0;
}

void hp1_view_logic(const char *who)
{
    if (!s_open)
        return;
    fprintf(stderr, "[view] %s ran inside the wide pass: the stock scale given back first\n", who);
    hp1_view_close();
}

/* ---- 2D ---------------------------------------------------------------------------------------------------------- */

static int s_hud;
static uint32_t s_hud_fn;   /* for the log */

void hp1_view_hud(int on)
{
    s_hud += on ? 1 : -1;
}

void hp1_view_hud_fn(uint32_t fn)
{
    s_hud_fn = fn;
}

/* HP1_VIEW_LOG=2: each 2D flush (mode, HUD call, box) in the first 3 frames after the game's mode changed. */
static void log_flush(uint32_t first, uint32_t n)
{
    static uint32_t mode = ~0u, frames, last_pass;
    extern unsigned sl_swap_count(void);
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    uint32_t k;
    if (MEM32(GAME_MODE) != mode) {
        mode = MEM32(GAME_MODE);
        frames = 0;
        last_pass = sl_swap_count();
    }
    if (sl_swap_count() != last_pass) {
        last_pass = sl_swap_count();
        frames++;
    }
    if (frames > 2)
        return;
    for (k = 0; k < n; k++) {
        float x = MEMF(first + 0x20u * k), y = MEMF(first + 0x20u * k + 4);
        x0 = x < x0 ? x : x0; x1 = x > x1 ? x : x1; y0 = y < y0 ? y : y0; y1 = y > y1 ? y : y1;
    }
    fprintf(stderr, "[view] pass %u mode %u hud %d fn %06X: %u verts x %.1f..%.1f y %.1f..%.1f\n", last_pass, mode,
            s_hud, s_hud > 0 ? s_hud_fn : 0, n, x0, x1, y0, y1);
}

/* The HUD calls are made only by the in-level frame (one call site each, no pointer to them), so their 2D is the HUD in
 * whatever screen is up over play (a hint box, the save screen): it stays at the edges and does not jump to the middle
 * when such a box opens. Everything else is placed in the middle (hp1_view_flush). */
static int hud_edges(void)
{
    return 1;
}

static const uint32_t k_frustum_rets[] = { 0 };   /* the 3D is widened above, not through wv_frustum */
const WideViewAddrs game_wideview_addrs = { k_frustum_rets, 0, 0, 640.0f, hud_edges, 0.0f };

void hp1_view_flush(void)
{
    uint32_t mode = MEM32(STREAM_MODE), n, prim, per;
    if (mode < 5 || mode > 9)
        return;
    n = MEM32(STREAM_INDEX) - MEM32(STREAM_FIRST);
    if (n == 0 || n > 65536u)
        return;
    prim = MEM32(STREAM_PRIMS + 4 * mode);
    per = prim == 1 ? 1 : prim == 2 ? 2 : prim == 4 ? 3 : 0;
    if (view_log() && s_open) {
        static int said;
        if (said++ < 5)
            fprintf(stderr, "[view] 2D drawn inside the wide pass (mode %u, %u vertices)\n", mode, n);
    }
    if (view_log() >= 2)
        log_flush(MEM32(STREAM_CURSOR) - 0x20u * (n - 1), n);
    if (!s_hud)
        wv_middle(1);
    wv_flush_verts(MEM32(STREAM_CURSOR) - 0x20u * (n - 1), n, 0x20u, per);
    if (!s_hud)
        wv_middle(0);
}

/* A guest float as an int for a log key: (int) of a NaN or of a value past the int range is undefined in C. */
static uint32_t key_int(float v)
{
    return (v > -32768.0f && v < 32768.0f) ? (uint32_t)(int)v : 0x7FFFu;
}

void hp1_view_rect_log(uint32_t ret, float x0, float y0, float x1, float y1)
{
    static uint32_t seen[512][2];
    static unsigned n;
    unsigned k;
    uint32_t key;
    if (view_log() < 3)
        return;
    key = key_int(x0) << 16 ^ key_int(y0) << 8 ^ key_int(x1) ^ MEM32(GAME_MODE) << 28;
    for (k = 0; k < n; k++)
        if (seen[k][0] == ret && seen[k][1] == key)
            return;
    if (n < 512) {
        seen[n][0] = ret;
        seen[n][1] = key;
        n++;
    }
    fprintf(stderr, "[view] rect from %06X mode %u hud %d: x %.1f..%.1f y %.1f..%.1f\n", ret, MEM32(GAME_MODE), s_hud,
            (double)x0, (double)x1, (double)y0, (double)y1);
}

void hp1_view_movie(int on)
{
    wv_fit(on);
}

/* ---- Detail Distance --------------------------------------------------------------------------------------------- */

float hp1_detail_begin(int standin)
{
    uint32_t a = standin ? CHAR_STANDIN : CHAR_NEAR;
    float stock = MEMF(a);
    if (s_detail_pct > 100)
        MEMF(a) = (float)((double)stock * s_detail_pct / 100.0);
    return stock;
}

void hp1_detail_end(int standin, float stock)
{
    if (s_detail_pct > 100)   /* off (the default): the game's memory is not touched */
        MEMF(standin ? CHAR_STANDIN : CHAR_NEAR) = stock;
}
