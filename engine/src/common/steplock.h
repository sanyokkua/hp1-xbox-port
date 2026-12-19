/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * steplock.h -- the step lock and its proof tools (steplock.c), shared by titles with fixed-step physics over
 * QueryPerformanceCounter timer objects. The game defines game_steplock_addrs (its addresses) and calls the sl_*
 * functions from its hooks. */
#ifndef STEPLOCK_H
#define STEPLOCK_H
#include <stdint.h>
#include <stdio.h>

typedef struct {
    /* QueryPerformanceCounter return addresses inside the title's timer object: the tick, its start and its reset */
    uint32_t qpc_tick_ret, qpc_start_ret, qpc_reset_ret;
    /* the tick's caller (the return address 32 bytes up the stack at the tick's QPC call) that is a frame clock: the
     * GUI loop's accumulator and the race loop's stopwatch, each read once a frame */
    uint32_t gui_site, race_site;
    uint32_t present_word;          /* D3D's presentation interval word, read at every present */
    uint32_t race_timer;            /* the race's timer object (64-bit last reading, 64-bit carry); 0 = none */
    uint32_t mt_state, mt_index, mt_ready;   /* the title's MT19937: 624 words, the index word, the ready byte */
    uint32_t world_batch, world_clock;       /* step log: offsets in the world object (batch counter, race clock ms) */
    uint32_t car_pos, car_hash_bytes;        /* step log: a car's position (3 floats) and how many bytes to hash */
    void (*race_batch_hook)(void);           /* called at each race batch (e.g. the game's pause); may be 0 */
    /* optional (0 = none): */
    uint32_t qpc_extra_ret;          /* a fourth QPC site of the timer object (e.g. a frame-average reset) */
    uint32_t race_timer_ptr;         /* where the race's timer object is held, when it is on the heap (race_timer 0) */
    int (*in_race)(void);            /* the game's own state, when GUI and race share one frame clock (gui_site ==
                                      * race_site): the 60 fps switch is taken over only outside a race */
    /* optional, for a title whose loop presents on every vblank (0 = the behaviour above): */
    int locked_rate;                 /* game_steplock_on's rate (30, 61); 0 = 30, or 61 with the 60 fps switch */
    int swap_frames;                 /* 1: a Swap with no frame-clock read since the previous Swap is a frame too (the
                                      * menus have their own clock reads, read once a frame or not at all) */
    int pace_ntsc;                   /* 1: flips paced to the console's 59.94 Hz (steplock_logic.h sl_pace_ntsc) */
    void (*step_fields)(FILE *log);  /* the step log's state fields, instead of the world/twister/car fields */
    void (*seed)(uint32_t seed);     /* <P>_SEED: the title's own reseed, instead of the MT19937 init */
} StepLockAddrs;

extern const StepLockAddrs game_steplock_addrs;   /* games/<id>/ */

extern volatile int sl_fps60;        /* -1 not read yet, 0 off, 1 on (in effect) */
extern volatile int sl_fps60_want;   /* the overlay's choice; taken over outside a race */

int sl_lock_on(void);
void sl_lock_swap(void);   /* D3D Swap, on the game thread */
unsigned sl_swap_count(void);   /* how many times sl_lock_swap ran: the title's frames */
/* The counter for a QueryPerformanceCounter call returning to `ret` (inside the timer, called from timer_caller):
 * 1 and *out when the lock owns that reader. */
int sl_lock_qpc(uint32_t ret, uint32_t timer_caller, uint64_t *out);
/* A wait the title times on the host clock with no frame (a minimum time for a message, drawn once): the counter
 * follows real time from the last frame at once, not only after 2 s. Ends at the next frame. Game thread. */
void sl_lock_host_wait(void);
/* proof tools and race events, from the game's hooks */
void sl_race_start(void);           /* the race loop's entry */
void sl_race_load(void);            /* the race loader (the seed) */
void sl_car_seen(uint32_t car);
void sl_world_update(uint32_t dt_bits);
void sl_race_batch(uint32_t world); /* after the frame's solver steps */
void sl_pad_state(uint32_t state);  /* XInputGetState's state, after the title's own read */
long sl_race_steps(void);           /* race batches since the race start; -1 before the first race */
#endif
