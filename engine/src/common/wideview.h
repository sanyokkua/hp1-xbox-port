/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * wideview.h -- Hor+ for titles that draw 4:3 only (Picture 16:9 / Screen). The renderer shows the title's picture at
 * the picture's shape; the title is asked to draw a wider view into it. Each game gives its addresses (games/<id>/). */
#ifndef COMMON_WIDEVIEW_H
#define COMMON_WIDEVIEW_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const uint32_t *frustum_rets;   /* return addresses of the frustum builder's calls for views that are seen, 0-ended */
    uint32_t quad_count;            /* the 2D queue's quad count (quads of 4 vertices of 0x18 bytes, x at +0, y at +4) */
    uint32_t quad_end;              /* the queue's end pointer: the queue functions append there (0x60 bytes a quad) */
    float screen_w;                 /* the 2D screen's width (640) */
    int (*hud_edges)(void);         /* 1 while the 2D is a HUD (in a race): its elements go to the picture's edges */
    float menu_art_height;          /* 0, or: in menus a piece (its joined elements) at least this tall (2D units) and 1.8 times taller
                                     * than wide (a figure's outline) is art placed on the menu's backdrop, which the
                                     * title draws across the whole picture; it keeps the backdrop's stretch instead of
                                     * being narrowed to the middle */
} WideViewAddrs;

extern const WideViewAddrs game_wideview_addrs;   /* games/<id>/ */

/* The factor the 4:3 view is widened by (picture aspect x 3/4; 1 at 4:3). */
float wv_wide(void);

/* After the frustum builder (left/right at [f], [f+4]) returned to ret: widen a seen view's left/right bounds. */
void wv_frustum(uint32_t ret, uint32_t frustum);

/* The stock 4:3 bounds of a widened frustum for one call (e.g. a culler whose result reaches the game's state); give the
 * slot back with wv_rewiden. -1 when the frustum was not widened this frame. */
int wv_unwiden(uint32_t frustum);
void wv_rewiden(uint32_t frustum, int slot);

/* World-anchored 2D (names, flares), projected with the wide camera already: no squeeze while on. */
void wv_hold(int on);

/* After a 2D quad was queued: notes whether it is world-anchored (wv_hold). */
void wv_quad(void);

/* Before the queue is drawn (the flush): each 2D element keeps its 4:3 shape. In a HUD an element
 * goes to its side of the wide picture (left third: the left edge, right third: the right edge, else the middle); in
 * menus all stay in the 4:3 middle. A quad spanning the whole width (fades, dimmers) stays full. */
void wv_flush(void);

/* A HUD element the title draws outside the 2D queue (e.g. a textured map quad), x0..x1 in screen_w units: moved as
 * wv_flush moves a queued element (to its edge in a race HUD, else the 4:3 middle), keeping its 4:3 width. 0 at 4:3
 * (nothing changed). */
int wv_span(float *x0, float *x1);

#ifdef __cplusplus
}
#endif
#endif
