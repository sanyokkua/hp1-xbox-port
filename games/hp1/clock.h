/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
#ifndef HP1_CLOCK_H
#define HP1_CLOCK_H
void hp1_present_probe(void);   /* logs the game's present interval word when it changes */
/* HP1_SYNC_LOADS=1 (default on when HP1_SEED is set: the proof runs): the cut start gate waits for the worker
 * threads instead of polling them (hooks.c). */
int hp1_sync_loads_on(void);
/* One wait step at a gate check that did not pass yet (n: steps so far): sleeps 1 ms with the guest lock released
 * and returns 1, or returns 0 once 1.5 s passed (the gate then polls as the game does; logged). */
int hp1_sync_wait(int n, const char *what);
#endif
