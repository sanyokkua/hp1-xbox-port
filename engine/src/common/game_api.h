/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * game_api.h -- the seam between the shared engine (src/apple, src/common, xboxrecomp) and a game folder
 * (games/<id>/). The engine holds no game names or addresses (tests/shared_neutral.sh). */
#ifndef GAME_API_H
#define GAME_API_H

/* ---- defined by the game (games/<id>/) ---- */
const char *game_title(void);        /* "<Title>": app name, player folder ~/Library/Application Support/<title>, dialogs */
const char *game_log_name(void);     /* "<id>": logs/<name>.log */
int  game_main(void);                /* on the game thread (mac_main.c); calls recomp_boot() (common/boot.h) */
void game_settings_flush(void);      /* quit: write what the game keeps outside the overlay (options.cpp) */
int  game_steplock_on(void);         /* frame pacing owner: 0 off, else the locked rate: 30, or 61 for 60 fps (not 60:
                                        the frame report, mac_perf.m, knows 30 and 61) */
int  game_stick_range(void);         /* 1: the sticks are stretched by the travel learned per direction (a pad that
                                        never reaches the edge still reaches the game's full value); 0: they pass as they are */
int  game_quit_hold(int timeout_ms); /* optional (weak default: -1, no hold): on the quit path, before the settings flush,
                                        hold the game thread at a point where ending the process cuts nothing the game
                                        writes (a save screen); 1 held, 0 not reached within timeout_ms */

/* ---- shared ---- */
const char *game_dir(void);          /* common/boot.c: RECOMP_GAME_DIR, else "game" */
void game_pad_setup(void);           /* common/xbox_pad.cpp: after the settings load, before the game starts */
void game_picture_set(const char *screen);   /* apple/mac_main.c: the Picture row changed while the game runs */
/* With RECOMP_KIT_INPUT, xinput_device.c calls game_kit_pad_read, game_kit_pad_rumble and game_kit_pad_present
 * (common/xbox_pad.cpp). */

#endif
