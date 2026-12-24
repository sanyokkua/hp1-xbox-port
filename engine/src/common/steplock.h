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
    uint32_t present_word;          /* D3D's presentation interval word, read at every present; 0 = none: one vblank
                                     * a present, the 60 fps switch writes nothing */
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
    int menu_by_read;                /* 1: outside a race, pad record/replay count the title's pad reads since boot, not
                                      * GUI frames (a title whose menus do not all run the world update) */
    int menu_by_ms;                  /* 1: outside a race, pad record/replay by the ms since the previous change (menus
                                      * that follow host time: loads, pad polls as fast as the host) */
} StepLockAddrs;

extern const StepLockAddrs game_steplock_addrs;   /* games/<id>/ */

extern volatile int sl_fps60;        /* -1 not read yet, 0 off, 1 on (in effect) */
extern volatile int sl_fps60_want;   /* the overlay's choice; taken over outside a race */

/* A Swap ends a frame, and the Picture row's shape is taken over there with D3D's next fence (xdk_d3d_frame_end), so it
 * must be reported before the lifted Swap runs. sl_lock_swap and sl_lock_swap_untimed do it. A title that calls them only
 * after the Swap calls sl_frame_end before it, on the same thread; they then do not report that Swap again. */
void sl_frame_end(void);
int sl_lock_on(void);
void sl_lock_swap(void);   /* D3D Swap, on the game thread */
void sl_lock_swap_untimed(void);  /* a Swap that is no frame of the game (a loading screen's thread): no vblank */
void sl_lock_add_vblanks(uint64_t n); /* move the counter n vblanks at once (a proof tool's recorded time) */
/* The counter reads `tsc` from now on, its vblank arithmetic restarted here (a proof run's fixed level origin, so the
 * game's absolute times are the same in every run from that point). On the game thread; not 0 (no origin yet). */
void sl_lock_set_tsc(uint64_t tsc);
/* 0: the counter moves with the presents only, even 2 s or more without one (a proof run from its origin: a load
 * that the host's load makes long moves no game time); 1 (the default): such a wait follows real time. Turned on again
 * in such a wait, the lock makes up all of it at once. */
void sl_lock_follow_real(int on);
unsigned sl_swap_count(void);   /* how many times sl_lock_swap ran: the title's frames */
uint64_t sl_lock_vblanks(void); /* the virtual vblanks the lock's counter has moved so far (its time) */
/* The counter for a QueryPerformanceCounter call returning to `ret` (inside the timer, called from timer_caller):
 * 1 and *out when the lock owns that reader. */
int sl_lock_qpc(uint32_t ret, uint32_t timer_caller, uint64_t *out);
/* A read of a busy wait on the clock with no frame (a minimum time for a message, drawn once): the present interval
 * passes and the host sleeps as long (the guest lock released), so the wait lasts as on the console and the same in
 * every run. */
void sl_lock_wait_read(void);
/* The lock's time line for other clocks (steplock_logic.h: lock units of 1/60000 s, now = max(vblanks x 1001, floor)).
 * One time with the counter above: a title routes each of its clock reads (by return address, in its hooks) to these
 * or to host time; nothing changes for a title that calls none of them. While the lock is off (sl_lock_on() 0) they do
 * not move: the title keeps its host clocks then. Any thread may read; the reads run the 2 s rule as sl_lock_qpc does.
 * Origin: 0 at the lock's start (a title adds its own epoch); every value is rounded down. */
uint64_t sl_lock_ms(void);            /* whole ms (GetTickCount's meaning; a title truncates to its 32 bits) */
uint64_t sl_lock_ticks(unsigned hz);  /* an hz count: floor(t x hz), e.g. 100 Hz = floor(ms / 10); the title writes it
                                       * into its counter words where its game thread reads them */
uint64_t sl_lock_tsc(void);           /* the console's 733,333,333 Hz counter on the same time (since the lock's start,
                                       * not sl_lock_qpc's origin) */
/* A title's scheduler found nothing due and waits for `ms` (absolute, sl_lock_ms's time): the lock's time jumps there.
 * Monotone: a time at or behind now, or out of range ("never"), changes nothing (0). The floor leads the vblank grid
 * by under two vblanks; a longer jump moves the vblank count too (steplock_logic.h sl_advance), so a later Swap still
 * ends its vblank on the grid. The jump and its host deadline are published together; the host sleeps until that
 * deadline: the anchor's host instant plus the lock time from it to `ms`, exact in ns (re-anchored at the host when
 * more than 2 s late; the guest lock released; a present meanwhile leaves the anchor). The deadline is the 2 s rule's
 * lock event, so nothing follows real time while it sleeps. Game thread. Returns 1 when time moved. */
int sl_lock_advance_to_ms(uint64_t ms);
/* The same, to the first time an hz count reaches n: a poll loop waiting on a counter (e.g. n = sl_lock_ticks(hz) + 1
 * at each poll) moves one count per poll at the console's pace. */
int sl_lock_advance_to_tick(unsigned hz, uint64_t n);
/* Runs a lifted function (e.g. sub_X_gen from a game hook) with every rdtsc in it and its callees reading
 * sl_lock_tsc on this thread (the runtime's xbox_tsc_source); with the lock off, the host counter. Wrap leaf
 * functions: a callee that reads QueryPerformanceCounter through rdtsc reads the lock's counter too. */
void sl_lock_tsc_call(void (*fn)(void));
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
