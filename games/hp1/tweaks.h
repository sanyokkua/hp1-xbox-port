/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * tweaks.h -- the Tweaks rows' game side (tweaks.c), called from hooks.c. Each switch is off by default. */
#ifndef HP1_TWEAKS_H
#define HP1_TWEAKS_H
#include <stdint.h>

/* The overlay's rows set these live (defined in options.cpp); -1 = not set yet: read from the environment. */
extern volatile int hp1_skip_cutscenes;      /* HP1_SKIP_CUTSCENES */
extern volatile int hp1_skip_save_messages;  /* HP1_SKIP_SAVE_MESSAGES */

int hp1_skip_logo(uint32_t name_va);          /* the movie player: 1 = do not play this one (HP1_SKIP_LOGOS, at start) */
int hp1_save_wait(uint32_t ret);              /* a stopwatch read returning to `ret`: 1 = a storage message's wait */
int hp1_skip_save_messages_on(void);
int hp1_cut_skip(void);                       /* the cut's skip query (0xD1550): 1 = answer "pressed" */
int hp1_ff_ticks(void);                       /* game ticks per tick call: 1, or 8 while a scene is fast-forwarded */
int hp1_fast_forward(void);                   /* a letterboxed scene is being fast-forwarded */
void hp1_tweaks_frame(void);                  /* once a loop pass (D3D Swap): the fast-forward's start and end */
void hp1_ff_note_hold(uint32_t ctx);          /* after a script ran (0x14D790): the slowest command of a fast-forward */
#endif
