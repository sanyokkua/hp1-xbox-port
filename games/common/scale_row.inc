// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// scale_row.inc: the shared Resolution Scale row (porting-kit docs/settings-overlay.md, "Resolution
// Scale"): each choice names its size and tier ("2x  1280×960  HD"), "What you will see" the chosen step's size and
// the best step for the display the window is on, and the first-run step is that best step, never above the game's
// measured smooth cap (GAME_SCALE_SMOOTH_MAX, games/<id>/game.cmake, whole steps; 0 = no cap). The steps are
// engine_rows.inc's (1x 1.5x 2x 2.5x 3x 4x .. 8x). Included by games/<id>/options.cpp after engine_rows.inc, with
// GAME_BASE_W / GAME_BASE_H (the game's 3D size at 1x, measured: docs/settings-audit*.md) and GAME_FPS (the rate the
// cap was measured at, 30 or 60; default 30) defined; the game calls scale_row_default(&row) from overlay_game_rows().
#include <string>

#include "core/resolution_scale.h"

#ifndef GAME_SCALE_SMOOTH_MAX   // game.cmake: the highest whole step measured smooth at GAME_FPS (0: no cap)
#define GAME_SCALE_SMOOTH_MAX 0
#endif
#ifndef GAME_FPS                // the game's own frame rate, named in the capped help ("smooth 30 fps")
#define GAME_FPS 30
#endif
#ifndef GAME_SCREEN_DEFAULT     // the shape while RECOMP_SCREEN is unset: the game's Aspect Ratio row default ("4:3"), or
#define GAME_SCREEN_DEFAULT "4:3"   // for a game without one what the host then shows ("fit": 16:9, hc_picture_aspect)
#endif

enum { SCALE_N = COUNT(k_scale), SCALE_FALLBACK = 2 /* 2x: an unknown display */, SCALE_FPS = GAME_FPS /* the game's rate */ };
static const char *k_scale_sized[SCALE_N] = {"1x", "1.5x", "2x", "2.5x", "3x", "4x", "5x", "6x", "7x", "8x"};
static int k_scale_pct[SCALE_N];   // k_scale_v as numbers (100 .. 800)
static OverlayRow *g_scale_row;    // the game's row, for its help text
static void scale_steps(void) {
  for (int i = 0; i < SCALE_N; i++) k_scale_pct[i] = std::atoi(k_scale_v[i]);
}

// The picture's shape for the best step: a Picture choice (RECOMP_SCREEN's values; Screen follows the display up to
// 16:9), as view.c widens it. The height is always the 3D's full height (Hor+).
static void picture_shape(const char *s, int dw, int dh, int *aw, int *ah) {
  std::string v = s ? s : GAME_SCREEN_DEFAULT;
  if (v == "4:3") { *aw = 4; *ah = 3; return; }
  if (v == "fit" || dw <= 0 || dh <= 0 || (long)dw * 9 >= (long)dh * 16) { *aw = 16; *ah = 9; return; }
  if ((long)dw * 3 <= (long)dh * 4) { *aw = 4; *ah = 3; return; }   // the picture is never narrower than 4:3
  *aw = dw; *ah = dh;                                     // between 4:3 and 16:9: the picture fills the display's height
}

// Read every frame (a dynamic row that is always visible): each step's size in its choice, and the chosen step's size
// and tier and the best step for the display in "What you will see". The sizes are what the renderer draws for the
// Picture shape now and the Square Pixels row (render_width: with Square Pixels on, 16:9 is 853 columns at 1x).
static int scale_row_update(void) {
  static std::string labels[SCALE_N], see;
  int dw = 0, dh = 0, aw = 4, ah = 3, chosen = SCALE_FALLBACK, square = nv2a_vk_square != 0;
  if (!overlay_host_display_pixels(&dw, &dh)) dw = dh = 0;
  picture_shape(std::getenv("RECOMP_SCREEN"), dw, dh, &aw, &ah);   // the Picture now
  scale_steps();
  for (int i = 0; i < SCALE_N; i++) {
    labels[i] = scale_choice_label_pct(GAME_BASE_W, GAME_BASE_H, k_scale_pct[i], aw, ah, square);
    k_scale_sized[i] = labels[i].c_str();
  }
  for (int i = 0; i < SCALE_N; i++)
    if (k_scale_pct[i] == nv2a_vk_scale_pct) chosen = i;
  see = scale_help_steps(GAME_BASE_W, GAME_BASE_H, k_scale_pct[chosen], k_scale_pct, SCALE_N, dw, dh, aw, ah,
                         GAME_SCALE_SMOOTH_MAX * 100, SCALE_FPS, square);
  if (g_scale_row) g_scale_row->see = see.c_str();
  return 1;
}

// The row; WHAT and WATCH are the game's own help parts ("What you will see" is written by scale_row_update).
#define ROW_SCALE_SIZED(P, WHAT, WATCH) \
{OV_GRAPHICS, 0, "Resolution Scale", WHAT, "Sharper edges and text.", WATCH, \
   k_scale_sized, SCALE_N, SCALE_FALLBACK /* the display's best step: scale_row_default */, 0, 0, P "_SCALE", k_scale_v, \
   apply_scale, 0, 0, 0, 0, scale_row_update},

// Resolution Scale starts at the best step for the display the game opens on, no higher than the game's smooth cap,
// when the player has saved no choice (a saved value wins in the core). The host reads the display before it loads the
// settings; an unknown display keeps 2x. The step is for the Picture now (RECOMP_SCREEN; its default 4:3 before the
// settings are read): the core asks the rows again once every row is loaded and after Reset all, so a saved Picture
// gives its own best step, and a quit-time save compares with that default.
static void scale_row_default(OverlayRow *row) {
  int dw = 0, dh = 0, aw = 4, ah = 3;
  g_scale_row = row;
  if (!overlay_host_display_pixels(&dw, &dh)) dw = dh = 0;
  picture_shape(std::getenv("RECOMP_SCREEN"), dw, dh, &aw, &ah);
  scale_steps();
  row->def = default_scale_step(GAME_BASE_H, k_scale_pct, SCALE_N, SCALE_FALLBACK, dw, dh, aw, ah,
                                GAME_SCALE_SMOOTH_MAX * 100);
}
