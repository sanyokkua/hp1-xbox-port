/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
#ifndef HP1_CLOCK_H
#define HP1_CLOCK_H
#include <stdint.h>
void hp1_present_probe(void);   /* logs the game's present interval word when it changes */
/* HP1_SYNC_LOADS=1 (default on when HP1_SEED is set: the proof runs): the cut start gate waits for the worker
 * threads instead of polling them (hooks.c). */
int hp1_sync_loads_on(void);
/* One wait step at a gate check that did not pass yet (n: steps so far): sleeps 1 ms with the guest lock released
 * and returns 1, or returns 0 once 1.5 s passed (the gate then polls as the game does; logged). */
int hp1_sync_wait(int n, const char *what);
/* Loading screens inside a level in proof runs (clock.c, hp1_logic.h hp1_present_timed). */
void hp1_world_tick(void);       /* a world tick starts (the game thread) */
void hp1_level_init(void);       /* a level starts loading */
int  hp1_present_is_frame(void); /* at a D3D Swap: 1 the game's frame (a vblank), 0 a loading screen's present */
void hp1_lock_event(void);       /* the game thread reads the lock's counter: a loading screen before it ends here */
int  hp1_pad_read_held(void);    /* at pad 1's read: 1 a loading screen's (held, not counted), 0 the game's */
/* Resource polls the load sync could not wait at (a guest lock held, hp1_logic.h hp1_poll_plan): not loaded until the
 * thread's next point that holds no guest lock, which waits for them (clock.c). */
int  hp1_load_deferred(uint32_t req);   /* 1: deferred and not settled yet */
int  hp1_load_defer(uint32_t req);      /* 1: deferred (0: no room, poll as the game does) */
void hp1_load_settle(const char *site, int present); /* wait for the deferred loads if no guest lock is held */
/* Speech lines in proof runs (HP1_SYNC_LOADS): a line's end in the lock's virtual time (clock.c). */
void hp1_line_start(uint32_t stream);                  /* after 0x165220(stream) */
void hp1_line_stop(uint32_t stream);                   /* before 0x1651B0(stream) */
void hp1_line_prime_wait(uint32_t stream);             /* before a poll: a priming line waits */
uint32_t hp1_line_answer(uint32_t stream, uint32_t st); /* 0x164C10's answer as the game sees it */
/* Sound voices in proof runs: over in the lock's virtual time (clock.c). */
void hp1_voice_played(uint32_t voice);                      /* after 0x163220 / 0x163B00 played it */
void hp1_voice_released(uint32_t voice);                    /* before 0x163C00 */
void hp1_voice_status(uint32_t buffer, uint32_t status_ptr); /* after GetStatus from the sweep (0x164027) */
/* After D3D's GetDisplayFieldStatus filled the D3DFIELD_STATUS at guest address `status`. */
void hp1_field_status(uint32_t status);

#endif
