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
    int swap_frames;                 /* 1: each Swap is a frame (one present per loop pass; no gui_site/race_site) */
    int pace_ntsc;                   /* 1: flips paced to the console's 59.94 Hz (steplock_logic.h sl_pace_ntsc) */
    void (*step_fields)(FILE *log);  /* the step log's state fields, instead of the world/twister/car fields */
    void (*seed)(uint32_t seed);     /* <P>_SEED: the title's own reseed, instead of the MT19937 init */
    int pad_by_poll;                 /* 1: pad record/replay by the title's pad reads, not race batches */
} StepLockAddrs;

extern const StepLockAddrs game_steplock_addrs;   /* games/<id>/ */

extern volatile int sl_fps60;        /* -1 not read yet, 0 off, 1 on (in effect) */
extern volatile int sl_fps60_want;   /* the overlay's choice; taken over outside a race */

int sl_lock_on(void);
void sl_lock_swap(void);   /* D3D Swap, on the game thread */
void sl_lock_swap_untimed(void);  /* a Swap that is no frame of the game (a loading screen's thread): no vblank */
void sl_lock_add_vblanks(uint64_t n); /* move the counter n vblanks at once (a proof tool's recorded time) */
unsigned sl_swap_count(void);   /* how many times sl_lock_swap ran: the title's frames */
uint64_t sl_lock_vblanks(void); /* the virtual vblanks the lock's counter has moved so far (its time) */
/* The counter for a QueryPerformanceCounter call returning to `ret` (inside the timer, called from timer_caller):
 * 1 and *out when the lock owns that reader. */
int sl_lock_qpc(uint32_t ret, uint32_t timer_caller, uint64_t *out);
/* A read of a busy wait on the clock with no frame (a minimum time for a message, drawn once): one vblank passes and
 * the host sleeps one (the guest lock released), so the wait lasts as on the console and the same in every run. */
void sl_lock_wait_read(void);
/* proof tools and race events, from the game's hooks */
void sl_race_start(void);           /* the race loop's entry */
void sl_race_load(void);            /* the race loader (the seed) */
void sl_car_seen(uint32_t car);
void sl_world_update(uint32_t dt_bits);
void sl_race_batch(uint32_t world); /* after the frame's solver steps */
void sl_pad_state(uint32_t state);  /* XInputGetState's state, after the title's own read */
void sl_pad_state_held(uint32_t state); /* a read that is no frame's (a loading screen's): the last counted pad, not counted */
void sl_pad_skip_reads(long n);         /* count n reads at once (a proof tool's recorded reads) */
long sl_race_steps(void);           /* race batches since the race start; -1 before the first race */
#endif
