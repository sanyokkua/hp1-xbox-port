/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * steplock.c -- the step lock for titles whose physics runs fixed steps against timer objects over
 * QueryPerformanceCounter (on by default; <P>_STEPLOCK=0 turns it off, for comparisons). <P> is the game's prefix
 * (OVERLAY_PREFIX); every address comes from the game's table (game_steplock_addrs, steplock.h).
 *
 * The title's timer objects (the tick and its start/reset each call QueryPerformanceCounter) decide how many fixed
 * physics steps each frame runs. With the lock their counter is driven by the title's frames: each read of the
 * frame clock at the GUI loop's or the race loop's own site adds the title's present interval in NTSC vblanks, as on
 * an Xbox that never misses a vblank. Every other counter reader keeps the real counter. 2 s without a frame follows
 * real time (logged), so no other wait can hang.
 *
 * <P>_PROBE_FLIP=1 logs the present intervals the title asks for (a histogram every 150 presents), and how many flips
 * came later than their interval (vblanks between two flips' traps beyond what the earlier one asked for).
 *
 * Titles that present once per loop pass on every vblank (StepLockAddrs: locked_rate, swap_frames, pace_ntsc) count
 * each Swap as the frame instead (no frame-clock sites), and pace their flips to the console's 59.94 Hz: on a 60.00 Hz
 * host vblank about one flip in a thousand is shown a vblank longer (steplock_logic.h sl_pace_ntsc). A busy wait on
 * the clock with no frame (sl_lock_wait_read) gets one vblank per read while the host sleeps one: as long as on the
 * console, the same in every run.
 *
 * Proof tools (research; each off unless set):
 *   <P>_STEP_LOG=<file>    one line per race batch (the frame's whole solver steps, after them): race batch, the
 *                          world's batch counter, race clock ms, the Mersenne twister's index and a hash of its state,
 *                          then each car seen this race: address, position (three floats as hex) and a hash of its
 *                          first bytes (heap pointers skipped); after '|' the host parts (GUI frame, vblanks since
 *                          the race start, wall s).
 *                          Compare runs with cut -d'|' -f1.
 *   <P>_PAD_STEPS=<script> pad 1 by race batch: "batch:buttons:batches,...", buttons as RECOMP_PAD_SCRIPT's plus sl/sr
 *                          (left stick full left/right) and su/sd (full up/down). In a race it replaces what
 *                          XInputGetState returns.
 *   <P>_PAD_FROM=<n>       the pad tools (steps, record, replay) start at the n-th race start (1 = the first; each
 *                          is logged); before it the real pad is read. Unset: from the start.
 *                          With StepLockAddrs pad_by_poll, record and replay count the title's pad reads since the
 *                          race's first batch (the race field of the file; a fourth field holds the race start's
 *                          number) instead of race batches: every read is played back as it was recorded, across
 *                          races, and a race starts on its own count whatever ran between (menus, movies). Reads
 *                          between a race start and its first race batch (the load, as long as the host takes) are
 *                          not counted: they keep the pad as it was.
 *   <P>_PAD_MS=1           <P>_PAD_STEPS counts ms of the game's time since the race loaded instead of batches (the
 *                          same input at 30 and 60 fps)
 *   <P>_PAD_RECORD=<file>  write pad 1 as the title reads it, one line each change: GUI frame, race batch, 18 bytes hex.
 *   <P>_PAD_REPLAY=<file>  play such a file back instead of the pad: by GUI frame outside a race, by race batch in one.
 *   <P>_STALL=<batch>:<ms> sleep that long on the host after that race batch (a deterministic hitch, for proofs).
 *   <P>_SHOT_STEPS=<b,...> with <P>_SHOT_DIR: a picture after each listed race batch.
 *   <P>_CAR_DUMP=<b>:<file> the first car's bytes (car_hash_bytes) after that batch.
 *   <P>_SEED=<hex>         when the race starts loading the title's Mersenne twister is seeded with this value, as its
 *                          own init does: the loader no longer depends on the boot clock or the menu path. A title
 *                          with its own generators reseeds them (StepLockAddrs seed). */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "common/game_api.h"
#include "xdk/xdk_hooks.h"
#include "steplock_logic.h"
#include "steplock.h"
#include "recomp_funcs.h"

extern uint64_t xbox_ReadTimeStampCounter(void);

#define ENV(name) OVERLAY_PREFIX "_" name
#define A (&game_steplock_addrs)

static int s_mode = -1, s_probe;
static _Atomic uint64_t s_vblanks;          /* virtual vblanks since the lock started */
static _Atomic uint64_t s_last_present_us;
static uint64_t s_base_tsc, s_follow_us;     /* guarded by the game's timer calls (main thread) */
static _Atomic uint32_t s_hist[8], s_presents;
static _Atomic uint32_t s_spin_waits;        /* vblanks the step spin waited (no present between reads) */
static _Atomic uint64_t s_vbl_seen;          /* guest vblanks (game_steplock_vblank) */

static uint64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

static void init(void)
{
    const char *e;
    if (s_mode >= 0)
        return;
    e = getenv(ENV("STEPLOCK"));
    s_mode = !(e && *e == '0');                 /* on unless <P>_STEPLOCK=0 */
    e = getenv(ENV("PROBE_FLIP"));
    s_probe = e && *e == '1';
    if (s_mode)
        fprintf(stderr, "[lock] step lock on: the game's timers follow its presents\n");
}

int sl_lock_on(void)
{
    init();
    return s_mode;
}

extern volatile int sl_fps60;   /* below: -1 not read yet, 0 off, 1 on */

/* The locked rate (game_api.h): 30, or 61 with the 60 fps research switch; the host's frame report measures stutters
 * against it. The present interval goes through game_steplock_flip either way. */
int game_steplock_on(void)
{
    init();
    if (!s_mode && !s_probe)
        return 0;
    if (A->locked_rate)
        return A->locked_rate;
    return sl_fps60 == 1 ? 61 : 30;
}

void game_steplock_vblank(void)
{
    atomic_fetch_add(&s_vbl_seen, 1);
}

/* The flip traps (the PGRAPH handler, under its trap lock): pacing and the late-flip count. */
static SlPace s_pace;
static uint64_t s_flip_vbl, s_late_flips, s_late_vblanks, s_held;
static unsigned s_flip_field;

unsigned game_steplock_flip(unsigned asked)
{
    unsigned field = asked;
    uint64_t v = atomic_load(&s_vbl_seen);
    atomic_fetch_add(&s_hist[asked & 7], 1);
    if (A->pace_ntsc && sl_lock_on()) {
        field = sl_pace_ntsc(&s_pace, asked, now_us());
        s_held += field != asked;
    }
    if (s_flip_vbl && v - s_flip_vbl > sl_field_vblanks(s_flip_field)) {
        s_late_flips++;
        s_late_vblanks += v - s_flip_vbl - sl_field_vblanks(s_flip_field);
    }
    s_flip_vbl = v;
    s_flip_field = field;
    if (s_probe && atomic_fetch_add(&s_presents, 1) % 150 == 149)
        fprintf(stderr, "[flip] present fields 0:%u 1:%u 2:%u 3:%u other:%u, lock vblanks %llu, spin waits %u, guest "
                "vblanks %llu, late flips %llu (%llu vblanks), held for 59.94 Hz %llu\n",
                s_hist[0], s_hist[1], s_hist[2], s_hist[3], s_hist[4] + s_hist[5] + s_hist[6] + s_hist[7],
                (unsigned long long)atomic_load(&s_vblanks), atomic_load(&s_spin_waits), (unsigned long long)v,
                (unsigned long long)s_late_flips, (unsigned long long)s_late_vblanks, (unsigned long long)s_held);
    return field;
}

/* The frame clocks: the GUI loop's accumulator and the race loop's stopwatch (the table's gui_site / race_site, the
 * timer tick's caller) are read once per loop iteration, and each iteration presents once. Under the
 * lock each such read advances the counter by the title's present interval, as on an Xbox that never misses a vblank:
 * the frame is the game loop's own, so no other thread (the GPU executor, a render thread) can shift it. A repeat read
 * in the same iteration (the loop's own wait for 10 ms) gets the next interval, which on the Xbox is the next flip. */
static int frame_site(uint32_t caller)
{
    return caller == A->gui_site || caller == A->race_site;
}

/* The present interval in vblanks as D3D's Swap builds it from the present word (bit 0: 1, bit 1: 2, bit 2: 4; 0 = 1). */
static uint32_t present_vblanks(void)
{
    uint32_t flags = MEM32(A->present_word), field = 0;
    if (!flags)
        flags = 1;
    if (flags & 1)
        field |= 1;
    if (flags & 2)
        field |= 2;
    if (flags & 4)
        field |= 3;
    return sl_field_vblanks(field);
}

static uint64_t s_v0;                         /* vblank origin of the counter (the race start resets it) */

static uint64_t virtual_tsc(void)
{
    return s_base_tsc + sl_vblank_tsc(atomic_load(&s_vblanks) - s_v0);
}

static uint32_t s_interval_seen;
static int s_interval_changed;      /* the word is ours, not the title's */

/* 60 fps (<P>_FPS60=1, the overlay's Tweaks row): the title creates its device with D3DPRESENT_INTERVAL_TWO (device
 * create copies the presentation interval to the present word, which the present functions read at every present).
 * Asking for one vblank instead doubles the game loop's frames; the physics keeps its fixed solver steps. Applied at
 * the game loop's own frame read, on the game thread. */
volatile int sl_fps60 = -1;
volatile int sl_fps60_want = -1;              /* the overlay's choice; taken over outside a race */
static void fps60_apply(uint32_t caller)
{
    uint32_t w = MEM32(A->present_word);            /* e.g. 0x80000002: a flag bit and the vblank count */
    if (sl_fps60_want < 0) {
        const char *e = getenv(ENV("FPS60"));
        sl_fps60_want = e && *e == '1';
    }
    if (sl_fps60 < 0 || (A->in_race ? !A->in_race() : caller == A->gui_site))  /* taken over in the menus only: a race keeps its rate */
        sl_fps60 = sl_fps60_want;
    if ((w & 0x7u) == 2u && !s_interval_changed)
        s_interval_seen = w;                    /* the title's own interval word */
    if (!s_interval_seen)
        return;
    if (sl_fps60 && w != ((s_interval_seen & ~0x7u) | 1u)) {
        static int said;
        if (!said++)
            fprintf(stderr, "[lock] 60 fps: present interval 1 instead of the title's 2\n");
        MEM32(A->present_word) = (s_interval_seen & ~0x7u) | 1u;
        s_interval_changed = 1;
    } else if (!sl_fps60 && s_interval_changed) {
        MEM32(A->present_word) = s_interval_seen;   /* the switch turned off again: the title's own word, once */
        s_interval_changed = 0;
    }
}

/* D3D's Swap: marks that the title still presents, for the real-time fallback. */
static unsigned s_swaps;   /* the title's frames: its presents (D3D Swap) and its loop's clock reads, game thread */
unsigned sl_swap_count(void)
{
    return s_swaps;
}

uint64_t sl_lock_vblanks(void)
{
    return atomic_load(&s_vblanks);
}

void sl_lock_swap(void)
{
    s_swaps++;
    if (sl_lock_on()) {
        if (A->swap_frames)
            atomic_fetch_add(&s_vblanks, present_vblanks());   /* the pass's present is its frame */
        atomic_store(&s_last_present_us, now_us());
    }
}

/* A present that is no frame of the game (a loading screen's own thread, decided by the title): no vblank, but it
 * still counts as a present for the 2 s rule below, so a long load does not follow real time either. */
void sl_lock_swap_untimed(void)
{
    s_swaps++;
    if (sl_lock_on())
        atomic_store(&s_last_present_us, now_us());
}

void sl_lock_add_vblanks(uint64_t n)
{
    if (sl_lock_on())
        atomic_fetch_add(&s_vblanks, n);
}

int  xbox_gil_suspend(void);
void xbox_gil_resume(int depth);

void sl_lock_wait_read(void)
{
    static int said;
    struct timespec d = { 0, 16683333L };   /* one NTSC vblank */
    int depth;
    if (!sl_lock_on())
        return;
    if (!said++)
        fprintf(stderr, "[lock] the game waits on the clock: a vblank a read, the host sleeping as long\n");
    atomic_fetch_add(&s_vblanks, present_vblanks());
    depth = xbox_gil_suspend();             /* the other guest threads run meanwhile, as beside a busy loop */
    nanosleep(&d, NULL);
    xbox_gil_resume(depth);
    atomic_store(&s_last_present_us, now_us());
}

int sl_lock_qpc(uint32_t ret, uint32_t timer_caller, uint64_t *out)
{
    static uint32_t follows;
    uint64_t t, last, rest;
    if (!sl_lock_on() || (ret != A->qpc_tick_ret && ret != A->qpc_start_ret && ret != A->qpc_reset_ret &&
                             (!A->qpc_extra_ret || ret != A->qpc_extra_ret)))
        return 0;
    if (ret == A->qpc_tick_ret && frame_site(timer_caller)) {
        s_swaps++;                            /* the game loop's frame (some titles present outside the Swap hook) */
        fps60_apply(timer_caller);
        atomic_fetch_add(&s_vblanks, present_vblanks());
        atomic_fetch_add(&s_spin_waits, 1);
        atomic_store(&s_last_present_us, now_us());
    }
    t = now_us();
    if (!s_base_tsc) {
        s_base_tsc = xbox_ReadTimeStampCounter();
        atomic_store(&s_last_present_us, t);
    }
    last = atomic_load(&s_last_present_us);
    if (t > last && t - last > 2000000u) {   /* 2 s without a present or a wait above: follow real time */
        uint64_t from = s_follow_us > last ? s_follow_us : last;
        uint64_t n = sl_us_vblanks(t - from, &rest);
        if (n) {
            atomic_fetch_add(&s_vblanks, n);
            s_follow_us = t - rest;
            if (follows++ < 20)
                fprintf(stderr, "[lock] no present for %.1f s: the timers follow real time (+%llu vblanks)\n",
                        (t - last) / 1e6, (unsigned long long)n);
        }
    }
    *out = virtual_tsc();
    return 1;
}

/* Race start: the counter's vblank arithmetic restarts here, and the race timer's (table: race_timer; 0 = none) carry is cleared and its
 * last reading set to now, so every race sees the same sequence of 33/34 ms frames whatever came before. */
static void lock_race_start(void)
{
    uint64_t now;
    if (!sl_lock_on() || !s_base_tsc)
        return;
    now = virtual_tsc();
    s_base_tsc = now;
    s_v0 = atomic_load(&s_vblanks);
    {
        uint32_t timer = A->race_timer ? A->race_timer : A->race_timer_ptr ? MEM32(A->race_timer_ptr) : 0;
        if (!timer)
            return;
        MEM32(timer) = (uint32_t)now;
        MEM32(timer + 4) = (uint32_t)(now >> 32);
        MEM32(timer + 8) = 0;
        MEM32(timer + 12) = 0;
    }
}

/* ---- proof tools ------------------------------------------------------------------------------------------------ */

#define CARS_MAX 16
static uint64_t s_frame;
static long s_race_frame = -1;
static long s_race_no;                        /* race starts so far */
static long s_polls = -1;                     /* pad reads since this race's first batch (pad_by_poll) */
static int s_ticked;                          /* the level ran its first world tick (pad_by_poll) */

long sl_race_steps(void)
{
    return s_race_frame;
}

/* <P>_PAD_FROM: the pad tools work from that race start on (unset: always). */
static int pad_tools_on(void)
{
    static long from = -2;
    if (from == -2) {
        const char *e = getenv(ENV("PAD_FROM"));
        from = e && *e ? strtol(e, NULL, 10) : 0;
    }
    return from <= 0 || s_race_no >= from;
}
static uint32_t s_cars[CARS_MAX], s_ncars;

/* A car's state hash: every word except those that look like guest heap pointers (0x00010000-0x07FFFFFF, aligned),
 * which differ with the render's allocations (4x moves them by 4 KB) while the physics is identical. */
static uint32_t car_hash(uint32_t car)
{
    uint32_t h = 2166136261u, i, w;
    for (i = 0; i < A->car_hash_bytes; i += 4) {
        w = MEM32(car + i);
        if (w >= 0x00010000u && w < 0x08000000u && (w & 3) == 0)
            continue;
        h = (h ^ w) * 16777619u;
    }
    return h;
}

static uint32_t fnv(uint32_t h, const uint8_t *p, size_t n)
{
    while (n--)
        h = (h ^ *p++) * 16777619u;
    return h;
}

void sl_race_start(void)
{
    lock_race_start();
    s_race_frame = 0;
    s_ticked = 0;
    s_polls = -1;
    s_ncars = 0;
    s_race_no++;
    if (getenv(ENV("PAD_FROM")) || getenv(ENV("STEP_LOG")))
        fprintf(stderr, "[lock] race start #%ld\n", s_race_no);
}

void sl_car_seen(uint32_t car)
{
    uint32_t i;
    for (i = 0; i < s_ncars; i++)
        if (s_cars[i] == car)
            return;
    if (s_ncars < CARS_MAX)
        s_cars[s_ncars++] = car;
    else {
        static int said;
        if (!said++)
            fprintf(stderr, "[lock] more than %d cars: the step log keeps the first %d\n", CARS_MAX, CARS_MAX);
    }
}

void sl_world_update(uint32_t dt_bits)
{
    (void)dt_bits;
    s_frame++;
}

void nv2a_mtl_shot(const char *stem);

void sl_race_batch(uint32_t world)
{
    static FILE *log;
    static int on = -1;
    uint32_t i;
    if (on < 0) {
        const char *f = getenv(ENV("STEP_LOG"));
        log = f && *f ? fopen(f, "w") : NULL;
        on = log != NULL;
        if (on)
            fprintf(stderr, "[lock] step log to %s\n", f);
    }
    if (s_race_frame < 0)
        return;
    s_ticked = 1;
    if (A->race_batch_hook)
        A->race_batch_hook();
    {
        static long stall_at = -2, stall_ms;
        if (stall_at == -2) {
            const char *e = getenv(ENV("STALL"));
            stall_at = e && *e ? strtol(e, NULL, 10) : -1;
            stall_ms = e && strchr(e, ':') ? strtol(strchr(e, ':') + 1, NULL, 10) : 0;
        }
        if (s_race_frame == stall_at) {
            struct timespec d = { stall_ms / 1000, (stall_ms % 1000) * 1000000L };
            fprintf(stderr, "[lock] stall: %ld ms after race batch %ld\n", stall_ms, stall_at);
            nanosleep(&d, NULL);
        }
    }
    {   /* <P>_SHOT_STEPS=<b1,b2,...> with <P>_SHOT_DIR: a picture of the frame drawn after each listed race batch
         * (<dir>/b<batch>.bmp), so two runs can be compared at the same race step */
        const char *list = getenv(ENV("SHOT_STEPS")), *dir = getenv(ENV("SHOT_DIR"));
        if (list && dir) {
            const char *p = list;
            while (*p) {
                char *end;
                long b = strtol(p, &end, 10);
                if (end == p)
                    break;
                if (b == s_race_frame) {
                    char stem[600];
                    snprintf(stem, sizeof stem, "%s/b%05ld", dir, b);
                    nv2a_mtl_shot(stem);
                }
                p = *end == ',' ? end + 1 : end;
            }
        }
    }
    {   /* <P>_CAR_DUMP=<batch>:<file>: the first car's car_hash_bytes after that batch (diagnostic) */
        const char *e = getenv(ENV("CAR_DUMP"));
        if (e && s_ncars && strtol(e, NULL, 10) == s_race_frame && strchr(e, ':')) {
            FILE *f = fopen(strchr(e, ':') + 1, "wb");
            if (f) {
                fwrite((const void *)XBOX_PTR(s_cars[0]), 1, A->car_hash_bytes, f);
                fclose(f);
            }
        }
    }
    if (on && A->step_fields) {
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        fprintf(log, "%ld ", s_race_frame);
        A->step_fields(log);
        fprintf(log, " | %llu %llu %.3f\n", (unsigned long long)s_frame, (unsigned long long)(atomic_load(&s_vblanks) - s_v0),
                t.tv_sec + t.tv_nsec * 1e-9);
        fflush(log);   /* whole lines on disk: a replay can be stopped at any point and compared */
    } else if (on) {
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        fprintf(log, "%ld %u %d %u %08x", s_race_frame, MEM32(world + A->world_batch), (int)MEM32(world + A->world_clock),
                MEM32(A->mt_index), fnv(2166136261u, (const uint8_t *)XBOX_PTR(A->mt_state), 2496));
        for (i = 0; i < s_ncars; i++)
            fprintf(log, " %08x:%08x,%08x,%08x:%08x", s_cars[i], MEM32(s_cars[i] + A->car_pos), MEM32(s_cars[i] + A->car_pos + 4),
                    MEM32(s_cars[i] + A->car_pos + 8), car_hash(s_cars[i]));
        fprintf(log, " | %llu %llu %.3f\n", (unsigned long long)s_frame, (unsigned long long)(atomic_load(&s_vblanks) - s_v0),
                t.tv_sec + t.tv_nsec * 1e-9);
        fflush(log);   /* whole lines on disk: a replay can be stopped at any point and compared */
    }
    s_race_frame++;
}

/* pad by race frame */
#define PAD_STEPS_MAX 64
typedef struct { long at, hold; uint16_t digital; uint8_t analog; int16_t lx, ly; } PadStep;
static PadStep s_pad[PAD_STEPS_MAX];
static int s_pad_n = -1;

static void pad_parse(void)
{
    static const struct { const char *name; uint16_t digital; uint8_t analog; int16_t lx, ly; } names[] = {
        { "up", 0x01, 0, 0, 0 }, { "down", 0x02, 0, 0, 0 }, { "left", 0x04, 0, 0, 0 }, { "right", 0x08, 0, 0, 0 },
        { "start", 0x10, 0, 0, 0 }, { "back", 0x20, 0, 0, 0 }, { "lthumb", 0x40, 0, 0, 0 }, { "rthumb", 0x80, 0, 0, 0 },
        { "a", 0, 0x01, 0, 0 }, { "b", 0, 0x02, 0, 0 }, { "x", 0, 0x04, 0, 0 }, { "y", 0, 0x08, 0, 0 },
        { "black", 0, 0x10, 0, 0 }, { "white", 0, 0x20, 0, 0 }, { "lt", 0, 0x40, 0, 0 }, { "rt", 0, 0x80, 0, 0 },
        { "sl", 0, 0, -32767, 0 }, { "sr", 0, 0, 32767, 0 }, { "su", 0, 0, 0, 32767 }, { "sd", 0, 0, 0, -32767 },
    };
    const char *p = getenv(ENV("PAD_STEPS"));
    s_pad_n = 0;
    while (p && *p && s_pad_n < PAD_STEPS_MAX) {
        PadStep *st = &s_pad[s_pad_n];
        char *end;
        size_t k, len;
        st->at = strtol(p, &end, 10);
        st->digital = st->analog = 0;
        st->lx = st->ly = 0;
        if (*end != ':')
            break;
        for (p = end + 1; *p && *p != ':'; p += *p == '+') {
            len = strcspn(p, "+:");
            for (k = 0; k < sizeof names / sizeof names[0]; k++)
                if (strlen(names[k].name) == len && !strncmp(names[k].name, p, len)) {
                    st->digital |= names[k].digital;
                    st->analog |= names[k].analog;
                    if (names[k].lx)
                        st->lx = names[k].lx;
                    if (names[k].ly)
                        st->ly = names[k].ly;
                }
            p += len;
        }
        if (*p != ':')
            break;
        st->hold = strtol(p + 1, &end, 10);
        s_pad_n++;
        p = *end == ',' ? end + 1 : end + strlen(end);
    }
    if (s_pad_n)
        fprintf(stderr, "[lock] pad script by race frame: %d entries\n", s_pad_n);
}

/* record / replay */
typedef struct { unsigned long long frame; long race, race_no; uint8_t pad[18]; } PadRec;
static PadRec *s_play;
static size_t s_play_n, s_play_i, s_play_cap;
static int s_play_on = -1;

static void replay_load(void)
{
    const char *f = getenv(ENV("PAD_REPLAY"));
    FILE *in = f && *f ? fopen(f, "r") : NULL;
    char line[256];
    size_t lineno = 0;
    int cut = 0;
    s_play_on = 0;
    if (!in)
        return;
    /* A replay is worth something only while it is the recording: a bad row (it would shift every later change,
     * the next one applied early), a row longer than a row, a read error or running out of memory drops the whole
     * replay and says so. A last row with no line end -- a recording cut off mid-write -- is left out even when
     * it parses (its race number may be cut short). */
    while (fgets(line, sizeof line, in)) {
        PadRec r;
        size_t len = strlen(line);
        int whole = len && line[len - 1] == '\n';
        lineno++;
        if (!whole && !feof(in)) {
            fprintf(stderr, "[lock] pad replay %s: line %zu is too long; replay off\n", f, lineno);
            s_play_n = 0;
            break;
        }
        if (line[strspn(line, " \t\r\n")] == '\0')
            continue;                          /* blank */
        if (!whole) {
            cut = 1;                           /* the last bytes, cut off */
            break;
        }
        if (!sl_pad_row(line, &r.frame, &r.race, &r.race_no, r.pad)) {
            fprintf(stderr, "[lock] pad replay %s: line %zu is not a pad row; replay off\n", f, lineno);
            s_play_n = 0;
            break;
        }
        if (s_play_n == s_play_cap) {          /* doubling, and the old array kept if the system says no */
            size_t cap = s_play_cap ? 2 * s_play_cap : 1024;
            PadRec *grown = cap <= SIZE_MAX / sizeof *s_play ? realloc(s_play, cap * sizeof *s_play) : NULL;
            if (!grown) {
                fprintf(stderr, "[lock] pad replay: out of memory after %zu changes; replay off\n", s_play_n);
                s_play_n = 0;
                break;
            }
            s_play = grown;
            s_play_cap = cap;
        }
        s_play[s_play_n++] = r;
    }
    if (ferror(in)) {
        fprintf(stderr, "[lock] pad replay %s: read error; replay off\n", f);
        s_play_n = 0;
    }
    fclose(in);
    if (!s_play_n) {
        free(s_play);
        s_play = NULL;
        s_play_cap = 0;
    }
    s_play_on = s_play_n > 0;
    fprintf(stderr, "[lock] pad replay %s: %zu changes%s\n", f, s_play_n,
            cut && s_play_n ? " (a cut-off last row left out)" : "");
}

static int s_held_read;                       /* sl_pad_state_held: this read is not counted */
static uint8_t s_counted_pad[18];             /* what the last counted read gave the title, and its packet number */
static uint32_t s_counted_packet;

/* A read that is no read of the game's frame (a loading screen's thread, decided by the title): it gets the pad as
 * the last counted read left it, is neither counted nor recorded, so it is the same in a recording and its replays. */
void sl_pad_state_held(uint32_t state)
{
    s_held_read = 1;
    sl_pad_state(state);
    s_held_read = 0;
}

void sl_pad_skip_reads(long n)
{
    if (s_polls >= 0)
        s_polls += n;
}

/* XINPUT_GAMEPAD at state+4: +0 buttons (word), +2 eight analog buttons, +10 four sticks (short). */
void sl_pad_state(uint32_t state)
{
    static FILE *rec;
    static int rec_on = -1;
    static uint8_t last[18];
    static uint32_t packet = 0x40000000u;
    uint8_t *x = (uint8_t *)XBOX_PTR(state + 4);
    int i, changed = 0, counted = !A->pad_by_poll || s_ticked;   /* reads while a level loads do not count */

    if (!pad_tools_on())
        return;
    if (s_held_read) {
        memcpy(x, s_counted_pad, 18);
        MEM32(state) = s_counted_packet;
        return;
    }
    if (counted)
        s_polls++;
    if (s_pad_n < 0)
        pad_parse();
    if (s_play_on < 0)
        replay_load();
    if (s_play_on) {
        /* the newest change at or before now: by race frame in a race, else by frame */
        long at = A->pad_by_poll ? s_polls : s_race_frame;
        const PadRec *nx;
        while (counted && s_play_i + 1 < s_play_n &&
               ((nx = &s_play[s_play_i + 1]), A->pad_by_poll
                    ? nx->race_no < s_race_no || (nx->race_no == s_race_no && nx->race <= at)
                    : (nx->race >= 0 && at >= 0 ? nx->race <= at : nx->frame <= s_frame)))
            s_play_i++;
        memcpy(x, s_play[s_play_i].pad, 18);
        changed = 1;
    } else if (s_pad_n > 0 && s_race_frame >= 0) {
        static int by_ms = -1;
        long now;
        if (by_ms < 0)
            by_ms = getenv(ENV("PAD_MS")) && *getenv(ENV("PAD_MS")) == '1';
        now = by_ms ? (long)((atomic_load(&s_vblanks) - s_v0) * 1001u / 60u) : s_race_frame;
        memset(x, 0, 18);
        for (i = 0; i < s_pad_n; i++)
            if (now >= s_pad[i].at && now < s_pad[i].at + s_pad[i].hold) {
                uint16_t w = (uint16_t)(x[0] | x[1] << 8 | s_pad[i].digital);
                int b;
                x[0] = (uint8_t)w;
                x[1] = (uint8_t)(w >> 8);
                for (b = 0; b < 8; b++)
                    if (s_pad[i].analog & (1u << b))
                        x[2 + b] = 0xFF;
                if (s_pad[i].lx) {
                    x[10] = (uint8_t)s_pad[i].lx;
                    x[11] = (uint8_t)((uint16_t)s_pad[i].lx >> 8);
                }
                if (s_pad[i].ly) {
                    x[12] = (uint8_t)s_pad[i].ly;
                    x[13] = (uint8_t)((uint16_t)s_pad[i].ly >> 8);
                }
            }
        changed = 1;
    }
    if (changed) {
        static uint8_t sent[18];
        if (memcmp(sent, x, 18)) {
            memcpy(sent, x, 18);
            packet++;
        }
        MEM32(state) = packet;
    }
    if (rec_on < 0) {
        const char *f = getenv(ENV("PAD_RECORD"));
        rec = f && *f ? fopen(f, "w") : NULL;
        rec_on = rec != NULL;
        memset(last, 0xFF, sizeof last);
        if (rec_on)
            fprintf(stderr, "[lock] recording pad 1 to %s\n", f);
    }
    if (counted) {
        memcpy(s_counted_pad, x, 18);
        s_counted_packet = MEM32(state);
    }
    if (rec_on && counted && memcmp(x, last, 18)) {
        memcpy(last, x, 18);
        fprintf(rec, "%llu %ld ", (unsigned long long)s_frame, A->pad_by_poll ? s_polls : s_race_frame);
        for (i = 0; i < 18; i++)
            fprintf(rec, "%02x", x[i]);
        if (A->pad_by_poll)
            fprintf(rec, " %ld", s_race_no);
        fputc('\n', rec);
        fflush(rec);
    }
}

/* The title's own MT19937 init: 624 words at mt_state, index [mt_index] = 1, ready flag byte [mt_ready]. */
void sl_race_load(void)
{
    static int on = -1;
    static uint32_t seed;
    uint32_t i, x;
    if (on < 0) {
        const char *e = getenv(ENV("SEED"));
        on = e && *e;
        if (on)
            seed = (uint32_t)strtoul(e, NULL, 16);
    }
    if (!on)
        return;
    if (A->seed) {
        A->seed(seed);
        fprintf(stderr, "[lock] race load: the game's generators seeded with %08x\n", seed);
        return;
    }
    x = seed;
    MEM32(A->mt_state) = x;
    for (i = 1; i < 624; i++) {
        x = (x ^ (x >> 30)) * 0x6C078965u + i;
        MEM32(A->mt_state + 4 * i) = x;
    }
    MEM32(A->mt_index) = 1;
    MEM8(A->mt_ready) = 1;
    fprintf(stderr, "[lock] race load: twister seeded with %08x\n", seed);
}
