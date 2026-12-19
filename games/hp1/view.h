/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
#ifndef HP1_VIEW_H
#define HP1_VIEW_H
#include <stdint.h>
void hp1_view_init(void);   /* before the kernel bridge (recomp_boot's game_init) */
uint32_t hp1_view_video_flags(uint32_t flags);   /* XGetVideoFlags' answer for the title: a 4:3 TV */

/* Picture 16:9 / Screen (view.c): the wide 3D pass around a seen scene render, opened with its camera and closed after
 * its sorted list; a reader of the camera that is game logic calls hp1_view_logic first. */
void hp1_view_open(uint32_t cam);
void hp1_view_close(void);
void hp1_view_logic(const char *who);
void hp1_view_hud(int on);     /* around the in-play HUD's draw calls */
void hp1_view_hud_fn(uint32_t fn);   /* which one (for the log) */
void hp1_view_flush(void);     /* before the 2D stream's flush */
void hp1_view_movie(int on);
void hp1_view_rect_log(uint32_t ret, float x0, float y0, float x1, float y1);   /* HP1_VIEW_LOG=3 */   /* around the movie frame's rect */

/* Detail Distance: the distance at [standin ? 8000 : 3000] scaled for one call; give the stock value back after. */
float hp1_detail_begin(int standin);
void hp1_detail_end(int standin, float stock);
#endif
