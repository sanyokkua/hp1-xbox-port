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

/* The sticks pass as they are (0.1.x and 0.2.0 did the same): HP1's walk and run need no stretch to the edge. */
int game_stick_range(void) { return 0; }

/* The step lock (game_steplock_*) is engine/src/common/steplock.c with this game's addresses in clock.c. */

int game_main(void) { return recomp_boot("Harry Potter and the Sorcerer's Stone (Xbox)", hp1_view_init); }
