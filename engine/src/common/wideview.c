/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * wideview.c -- Hor+ for titles that draw 4:3 only (wideview.h).
 *  - 3D: after the frustum builder, the left/right bounds of the views that are seen are widened. Rendering and the
 *    CPU culling read the same bounds, so what comes into view at the sides is drawn. The vertical view is unchanged.
 *  - 2D: when the queue is drawn, its quads are grouped into elements (a run of quads on one line, a dial) and each
 *    element is narrowed to its 4:3 shape: in a race HUD it goes to its edge of the wide picture (as a game made for
 *    16:9 places it), in menus all stay in the 4:3 middle; a quad spanning the whole width (fades, dimmers) stays full,
 *    and so does (menu_art_height) tall, narrow menu art drawn over a backdrop that the title stretches across the picture.
 *    A title may give its 2D as a vertex stream instead (wv_flush_verts), and mark a 4:3 picture (a movie) with wv_fit.
 *  - A culler whose result reaches the game's state (e.g. a particle budget drawing from the game's random stream) can
 *    be given the stock bounds (wv_unwiden / wv_rewiden), so the race does not change.
 * Drawing only: no game state is read or written except the frustum bounds of this frame and the queued vertices. */
#include "wideview.h"
#include <stdio.h>
#include <stdlib.h>
#include "recomp_funcs.h"
#include "steplock.h"
#include "wideview_logic.h"

#define A (&game_wideview_addrs)

extern double xbox_video_frame_aspect(void);

float wv_wide(void)
{
    double a = xbox_video_frame_aspect();
    return a > 1.34 ? (float)(a * 0.75) : 1.0f;
}

/* The frustums widened this frame, with the bounds they were given, so a culler can see the stock bounds (and only of a
 * frustum that is still the widened one). */
static struct { uint32_t f; float left, right, wide_left, wide_right; } s_widened[8];
static unsigned s_widened_next;
static int s_no_squeeze;

void wv_frustum(uint32_t ret, uint32_t f)
{
    const uint32_t *r;
    float s;
    for (r = A->frustum_rets; *r && *r != ret; r++)
        ;
    if (!*r)
        return;
    s = wv_wide();
    if (s == 1.0f)
        return;
    {
        unsigned k = s_widened_next++ % 8;
        s_widened[k].f = f;
        s_widened[k].left = MEMF(f);
        s_widened[k].right = MEMF(f + 4);
        MEMF(f) = MEMF(f) * s;
        MEMF(f + 4) = MEMF(f + 4) * s;
        s_widened[k].wide_left = MEMF(f);
        s_widened[k].wide_right = MEMF(f + 4);
    }
}

int wv_unwiden(uint32_t f)
{
    unsigned i;
    for (i = 0; i < 8; i++) {
        if (s_widened[i].f == f && MEMF(f) == s_widened[i].wide_left && MEMF(f + 4) == s_widened[i].wide_right) {
            MEMF(f) = s_widened[i].left;
            MEMF(f + 4) = s_widened[i].right;
            return (int)i;
        }
    }
    return -1;
}

void wv_rewiden(uint32_t f, int slot)
{
    if (slot < 0 || s_widened[slot].f != f)
        return;
    MEMF(f) = s_widened[slot].wide_left;
    MEMF(f + 4) = s_widened[slot].wide_right;
}

static uint8_t s_held[256];   /* per queue slot: queued while world-anchored 2D was drawn */

void wv_hold(int on)
{
    s_no_squeeze += on ? 1 : -1;
}

void wv_quad(void)
{
    uint32_t n = MEM32(A->quad_count);
    if (n >= 1 && n <= 256)
        s_held[n - 1] = s_no_squeeze > 0;
}

static int s_log;   /* RECOMP_WV_LOG: this flush is logged */


/* The layout of the 2D being placed: a primitive of nv vertices every pstride bytes, a vertex every vert_bytes bytes (x at
 * +0, y at +4). The quad queue: quads of 4 vertices of 0x18 bytes (wv_flush); a vertex stream: wv_flush_verts. */
static struct { uint32_t pstride, nv, vert_bytes; int queue; } L = { 0x60u, 4u, 0x18u, 1 };
static int s_fit;   /* wv_fit: a 4:3 picture is being drawn */
static int s_mid;   /* wv_middle: 2D that belongs in the middle is being drawn */

static Box quad_box(uint32_t q)
{
    Box b = { MEMF(q), MEMF(q), MEMF(q + 4), MEMF(q + 4) };
    uint32_t i;
    for (i = 1; i < L.nv; i++) {
        float x = MEMF(q + L.vert_bytes * i), y = MEMF(q + L.vert_bytes * i + 4);
        b.x0 = x < b.x0 ? x : b.x0; b.x1 = x > b.x1 ? x : b.x1;
        b.y0 = y < b.y0 ? y : b.y0; b.y1 = y > b.y1 ? y : b.y1;
    }
    return b;
}

static int held(uint32_t k)
{
    return L.queue && k < 256 && s_held[k];
}

/* The side of the wide picture an element of x0..x1 goes to: -1 left edge, 1 right edge, 0 the middle. */
static int side_of(float x0, float x1, int edges)
{
    float w = A->screen_w, c = (x0 + x1) / 2;
    return !edges ? 0 : c < w / 3 ? -1 : c > 2 * w / 3 ? 1 : 0;
}

/* x narrowed by s towards its side (the element keeps its 4:3 shape). */
static float move_x(float x, int side, float s)
{
    float w = A->screen_w;
    return side < 0 ? x / s : side > 0 ? w - (w - x) / s : w / 2 + (x - w / 2) / s;
}

static void place(uint32_t start, uint32_t from, uint32_t to, int side, float s)
{
    uint32_t k, i;
    for (k = from; k < to; k++) {
        uint32_t q = start + L.pstride * k;
        if (held(k))
            continue;
        for (i = 0; i < L.nv; i++) {
            uint32_t a = q + L.vert_bytes * i;
            MEMF(a) = move_x(MEMF(a), side, s);
        }
    }
}

/* A frame's elements come in many flushes (a panel's nine pieces, a bar and its caption are queued and drawn one by
 * one), so one flush cannot see that they belong together. Each element of a frame is kept; when the next frame
 * begins, the elements of one piece are joined into groups (linked()), and each group's side (and whether it is
 * backdrop art) is decided from the whole group. The next frame's elements take their group's answer: a HUD panel moves as one piece, a panel's
 * edges stay on it. An element not seen the frame before (just appeared, or moved far) decides alone, for one frame. */
#define WV_KEEP 512
typedef struct { Box b; int side, art, group; } Seen;
static Seen s_cur[WV_KEEP], s_prev[WV_KEEP];
static unsigned s_ncur, s_nprev, s_frame = ~0u;
static int s_edges_cur;

static int art_shape(const Box *g, int edges)
{
    float h = g->y1 - g->y0;
    return !edges && A->menu_art_height > 0.0f && h >= A->menu_art_height && h >= 1.8f * (g->x1 - g->x0);
}

static void close_frame(void)
{
    static int up[WV_KEEP], sides[WV_KEEP];
    static Box gb[WV_KEEP];
    unsigned i, j;
    for (i = 0; i < s_ncur; i++)
        up[i] = (int)i;
    for (i = 0; i < s_ncur; i++)
        for (j = i + 1; j < s_ncur; j++)
            if (wv_linked(&s_cur[i].b, &s_cur[j].b, j == i + 1)) {
                int a = wv_root(up, (int)i), b = wv_root(up, (int)j);
                if (a != b)
                    up[b] = a;
            }
    for (i = 0; i < s_ncur; i++)
        if (wv_root(up, (int)i) == (int)i)
            gb[i] = s_cur[i].b;
    for (i = 0; i < s_ncur; i++) {
        int r = wv_root(up, (int)i);
        Box *g = &gb[r];
        if ((int)i != r) {
            const Box *b = &s_cur[i].b;
            g->x0 = b->x0 < g->x0 ? b->x0 : g->x0; g->x1 = b->x1 > g->x1 ? b->x1 : g->x1;
            g->y0 = b->y0 < g->y0 ? b->y0 : g->y0; g->y1 = b->y1 > g->y1 ? b->y1 : g->y1;
        }
    }
    for (i = 0; i < s_ncur; i++)
        sides[i] = 0;
    for (i = 0; i < s_ncur; i++) {
        int own = side_of(s_cur[i].b.x0, s_cur[i].b.x1, s_edges_cur);
        sides[wv_root(up, (int)i)] |= own < 0 ? 1 : own > 0 ? 2 : 0;
    }
    for (i = 0; i < s_ncur; i++) {
        int r = wv_root(up, (int)i);
        s_prev[i].b = s_cur[i].b;
        /* a piece with a part at one edge goes to that edge whole; with parts at both (a centred panel's sides) or
         * none, it stays in the middle */
        s_prev[i].side = sides[r] == 1 ? -1 : sides[r] == 2 ? 1 : 0;
        s_prev[i].art = art_shape(&gb[r], s_edges_cur);
        s_prev[i].group = r;
    }
    s_nprev = s_ncur;
    s_ncur = 0;
}

/* The answer kept for an element like b in the frame before: the same size, at most 24 units away (a sliding popup). */
static const Seen *seen_before(const Box *b)
{
    const Seen *best = 0;
    float bd = 24.0f;
    unsigned i;
    for (i = 0; i < s_nprev; i++) {
        const Box *p = &s_prev[i].b;
        float d;
        if (p->x1 - p->x0 > b->x1 - b->x0 + 0.5f || p->x1 - p->x0 < b->x1 - b->x0 - 0.5f
            || p->y1 - p->y0 > b->y1 - b->y0 + 0.5f || p->y1 - p->y0 < b->y1 - b->y0 - 0.5f)
            continue;
        d = (p->x0 > b->x0 ? p->x0 - b->x0 : b->x0 - p->x0) + (p->y0 > b->y0 ? p->y0 - b->y0 : b->y0 - p->y0);
        if (d <= bd) {
            bd = d;
            best = &s_prev[i];
            if (d == 0.0f)
                break;
        }
    }
    return best;
}

/* One element of this frame (queue slots from..to, box g): kept for the grouping, placed by its group's answer. */
static void element(uint32_t start, uint32_t from, uint32_t to, const Box *g, int edges, float s)
{
    const Seen *p = seen_before(g);
    int side = p ? p->side : side_of(g->x0, g->x1, edges), art = p ? p->art : art_shape(g, edges);
    int alone = s_fit > 0 || s_mid > 0;   /* placed in the middle, and not part of the frame's pieces */
    if (!edges || alone)
        side = 0;
    if (alone)
        art = 0;
    if (s_log > 0)
        fprintf(stderr, "[wv] %u-%u x %.1f..%.1f y %.1f..%.1f side %d art %d%s\n", from, to, g->x0, g->x1, g->y0,
                g->y1, side, art, alone ? " (middle)" : p ? "" : " (new)");
    if (!alone && s_ncur < WV_KEEP) {
        s_cur[s_ncur].b = *g;
        s_ncur++;
    }
    if (!art)
        place(start, from, to, side, s);
}

int wv_span(float *x0, float *x1)
{
    float s = wv_wide();
    int side;
    if (s == 1.0f)
        return 0;
    side = side_of(*x0, *x1, A->hud_edges && A->hud_edges());
    *x0 = move_x(*x0, side, s);
    *x1 = move_x(*x1, side, s);
    return 1;
}

/* n primitives at start (L's layout): grouped into elements and placed. */
static void flush_prims(uint32_t start, uint32_t n, float s)
{
    float w = A->screen_w;
    uint32_t k, from = 0;
    int edges, open = 0;
    Box g = { 0, 0, 0, 0 };
    edges = A->hud_edges && A->hud_edges();
    if (sl_swap_count() != s_frame || edges != s_edges_cur) {
        if (edges != s_edges_cur)
            s_ncur = 0;               /* a race began or ended: the groups of the other screen do not apply */
        close_frame();
        s_frame = sl_swap_count();
        s_edges_cur = edges;
    }
    /* RECOMP_WV_LOG=<n>: dev only, n flushes (RECOMP_WV_LOG_HUD: race HUD only; RECOMP_WV_SKIP: after that many) */
    {
        static int left = -1, tick;
        if (left < 0)
            left = getenv("RECOMP_WV_LOG") ? atoi(getenv("RECOMP_WV_LOG")) : 0;
        s_log = left > 0 && (edges || !getenv("RECOMP_WV_LOG_HUD"))
                && tick++ >= (getenv("RECOMP_WV_SKIP") ? atoi(getenv("RECOMP_WV_SKIP")) : 0);
        if (s_log) {
            left--;
            fprintf(stderr, "[wv] flush: %u prims of %u, hud %d, fit %d, frame %u\n", n, L.nv, edges, s_fit > 0,
                    s_frame);
        }
    }
    for (k = 0; k <= n; k++) {
        Box b = { 0, 0, 0, 0 };
        int skip = 1, joins = 0;
        if (k < n) {
            b = quad_box(start + L.pstride * k);
            skip = held(k) || (s_fit <= 0 && b.x0 <= 0.5f && b.x1 >= w - 0.5f);
            /* the same element: overlapping lines and touching (glyphs of a word, parts of a dial) */
            joins = open && !skip && b.y0 <= g.y1 + 2 && b.y1 >= g.y0 - 2 && b.x0 <= g.x1 + 12 && b.x1 >= g.x0 - 12;
        }
        if (open && !joins) {
            element(start, from, k, &g, edges, s);
            open = 0;
        }
        if (k == n || skip)
            continue;
        if (joins) {
            g.x0 = b.x0 < g.x0 ? b.x0 : g.x0; g.x1 = b.x1 > g.x1 ? b.x1 : g.x1;
            g.y0 = b.y0 < g.y0 ? b.y0 : g.y0; g.y1 = b.y1 > g.y1 ? b.y1 : g.y1;
        } else {
            g = b; from = k; open = 1;
        }
    }
}

void wv_flush(void)
{
    uint32_t n = MEM32(A->quad_count);
    float s = wv_wide();
    if (s == 1.0f || n == 0 || n > 256)
        return;
    L.pstride = 0x60u; L.nv = 4u; L.vert_bytes = 0x18u; L.queue = 1;
    flush_prims(MEM32(A->quad_end) - 0x60u * n, n, s);
}

void wv_flush_verts(uint32_t first, uint32_t nverts, uint32_t vert_bytes, uint32_t per_prim)
{
    float s = wv_wide();
    if (s == 1.0f || nverts == 0 || nverts > 65536u || vert_bytes < 8 || vert_bytes > 0x100u
        || (uint64_t)first + (uint64_t)(nverts - 1) * vert_bytes + 8 > 0x100000000ull)
        return;
    if (per_prim == 0)
        per_prim = nverts;
    if (per_prim > nverts)            /* not one whole primitive */
        return;
    L.pstride = per_prim * vert_bytes; L.nv = per_prim; L.vert_bytes = vert_bytes; L.queue = 0;
    flush_prims(first, nverts / per_prim, s);
}

void wv_fit(int on)
{
    s_fit += on ? 1 : -1;
}

void wv_middle(int on)
{
    s_mid += on ? 1 : -1;
}
