/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * game.c -- Harry Potter and the Sorcerer's Stone (Xbox, USA): identity and boot. */
#include "common/boot.h"
#include "common/game_api.h"
#include "xdk/xdk_hooks.h"
#include "view.h"

/* The player folder and app name keep the apostrophe: ~/Library/Application Support/Harry Potter Sorcerer's Stone/. */
const char *game_title(void) { return "Harry Potter Sorcerer's Stone"; }
const char *game_log_name(void) { return "hp1"; }

/* No step lock: the title already waits for the vblank itself, so every present keeps the interval it asks for. */
int game_steplock_on(void) { return 0; }
void game_steplock_vblank(void) {}
unsigned game_steplock_flip(unsigned asked_interval) { return asked_interval; }

int game_main(void) { return recomp_boot("Harry Potter and the Sorcerer's Stone (Xbox)", hp1_view_init); }
