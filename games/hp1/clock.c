/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * clock.c -- the step lock's addresses for this game (engine/src/common/steplock.c), on by default; HP1_STEPLOCK=0
 * turns it off for comparisons.
 *
 * The world runs fixed 25 Hz ticks (dt 0.04 s, [0x21B7DC], never written by the game). The in-game frame 0x141770
 * draws, presents (D3D Swap 0x19E3B0), reads the 250 Hz main stopwatch [0x356C7C] once (0x162BE0 at 0x141AEA) and
 * runs the ticks owed (0..11, catch-up with a rebase past 10) before the render fraction; the cut and special-level
 * frame 0x140F50 does the same with its read at 0x1411D3. Stopwatches (create 0x162B80, read 0x162BE0, set 0x162C50)
 * read the TSC through XAPI's QueryPerformanceCounter 0x18DDA3 at the console's 733,333,333 Hz.
 *
 * With the lock those three QueryPerformanceCounter calls (returns 0x162B9E, 0x162BFB, 0x162C5E) read a virtual
 * counter that moves one NTSC vblank (733,333,333 * 1001 / 60000 = 12,234,444.4 cycles, the fraction kept) per loop
 * pass, at its present (D3D Swap: every mode presents once a pass, the in-game and cut frames before their frame
 * read at 0x141AEA / 0x1411D3; loading screens drawn by their own threads present too). Every stopwatch the
 * game makes takes this time: the main one, the cuts' own 1 kHz watch ([cut+0xC4], 0x180F60, so a cut plays the
 * same frames in a replay) and the menu timers. The game asks for a flip on every vblank (FullScreen_
 * PresentationInterval [0x35A6A8] = ONE, set at 0x56A4A), so one pass is one vblank, as on the Xbox; the flips are
 * paced to 59.94 Hz (a 60.00 Hz host vblank shows about one frame in a thousand twice). 2 s without a pass the
 * counter follows real time (loads). A storage message's minimum wait (a busy loop with no frame, tweaks.c) gets a
 * vblank per read while the host sleeps one: 2 s or 3 s as on the console, the same in every run.
 *
 * Pad tools: pad 1's reads (hooks.c) are recorded and replayed by their count since HP1_PAD_FROM's level start.
 *
 * Load sync (HP1_SYNC_LOADS, on by default only with HP1_SEED): two worker threads, the resource loader (0x168B30:
 * request state [+0x18] 1 -> 2) and the speech stream worker (0x164F60: [stream+0x90]), finish on host time, and the
 * game polls them each pass: a cut starts (gate 0xD47C9..0xD47F8, then 0x181660 rebases the cut watch) and objects
 * waiting for a model come in on whichever pass first sees them done, so replays drifted by a tick about one run in
 * three. With the sync the gate checks wait until they pass and every resource poll takes the game's own blocking
 * path (0x1686B0's wait flag), so the pass is the same in every run. Off in normal play: there the game keeps
 * drawing while it loads, as on the console. The same switch makes sound endings follow the lock's virtual time
 * (speech lines and voices, below): their ends come from the host's audio clock, and cut shots, the script's
 * WaitForSpeech and objects that wait for a sound moved by a tick between runs.
 *
 * Step log and seed: one line per world tick (at its start, 0x177620(T) from 0x141B51 or 0x141241): tick T
 * [0x3565B0], game ticks [0x3565C4], level [0x356CE4], mode [0x3566E0], the LCG [0x3566D8], a hash of the engine
 * generator ([0x35A008] k, [0x35A010] j, the 11 words [0x35A014..], ready byte [0x35A040]), and Harry ([0x3565D0],
 * his transform [+0x28]): position +0x70/+0x74/+0x78 as hex and a hash of the 64 bytes from +0x40. HP1_SEED=<hex>
 * at the level init 0x140410, right after its LCG seed (0x140706, the call to 0xF4E50 at 0x140710): the LCG is set
 * to the seed and the engine generator refilled from it as its own boot fill 0x1598E0 does (hp1_logic.h). */
#define RECOMP_GENERATED_CODE 1
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <pthread.h>
#include "recomp_funcs.h"
#include "../common/movie_clock.h"
#include "common/steplock.h"
#include "hp1_logic.h"
#include "clock.h"

#define HARRY      0x003565D0u
#define LCG        0x003566D8u
#define ENG_K      0x0035A008u
#define ENG_J      0x0035A010u
#define ENG_W      0x0035A014u
#define ENG_READY  0x0035A040u

static int guest_heap(uint32_t va)
{
    return (va >= 0x00010000u && va < 0x08000000u) || (va >= 0x80000000u && va < 0x84000000u);
}

static void hp1_step_fields(FILE *log)
{
    uint32_t h = 2166136261u, harry = MEM32(HARRY), xf = guest_heap(harry) ? MEM32(harry + 0x28) : 0;
    h = hp1_fnv(h, (const void *)XBOX_PTR(ENG_K), 4);
    h = hp1_fnv(h, (const void *)XBOX_PTR(ENG_J), ENG_READY + 1 - ENG_J);
    fprintf(log, "T%u g%u lv%u m%u lcg%08x eng%08x", MEM32(0x003565B0u), MEM32(0x003565C4u), MEM32(0x00356CE4u),
            MEM32(0x003566E0u), MEM32(LCG), h);
    if (guest_heap(xf))
        fprintf(log, " harry %08x,%08x,%08x:%08x", MEM32(xf + 0x70), MEM32(xf + 0x74), MEM32(xf + 0x78),
                hp1_fnv(2166136261u, (const void *)XBOX_PTR(xf + 0x40), 0x40));
}

static void hp1_seed(uint32_t seed)
{
    uint32_t w[11], i;
    hp1_engine_fill(seed, w);
    MEM32(LCG) = seed;
    for (i = 0; i < 11; i++)
        MEM32(ENG_W + 4 * i) = w[i];
    MEM32(ENG_J) = 0;
    MEM32(ENG_K) = 7;
    MEM8(ENG_READY) = 1;
}

const StepLockAddrs game_steplock_addrs = {
    .qpc_tick_ret = 0x00162BFBu, .qpc_start_ret = 0x00162B9Eu, .qpc_reset_ret = 0x00162C5Eu,
    .present_word = 0x0035A6A8u,
    .locked_rate = 61, .swap_frames = 1, .pace_ntsc = 1, .pad_by_poll = 1,
    .step_fields = hp1_step_fields, .seed = hp1_seed,
};

void hp1_present_probe(void)
{
    static uint32_t last = 0xFFFFFFFFu;
    if (MEM32(0x0035A6A8u) != last) {
        last = MEM32(0x0035A6A8u);
        fprintf(stderr, "[lock] the game's present interval [0x35A6A8] = 0x%08X\n", last);
    }
}

int  xbox_gil_suspend(void);
void xbox_gil_resume(int depth);

/* HP1_SYNC_LOADS_UNTIL=<tick> (a test tool): the sync ends for good at that world tick [0x3565B0] in play (mode 2), so
 * a replay follows the recording up to a spot and then runs it as normal play does. */
int hp1_sync_loads_on(void)
{
    static int on = -1;
    static long until = -1;
    if (on < 0) {
        const char *e = getenv("HP1_SYNC_LOADS");
        on = e ? atoi(e) != 0 : getenv("HP1_SEED") != NULL;
        e = getenv("HP1_SYNC_LOADS_UNTIL");
        until = e ? atol(e) : 0;
        if (on)
            fprintf(stderr, "[sync] the cut start waits for its loads (replay runs the same in every run)\n");
    }
    if (on && until > 0 && MEM32(0x003566E0u) == 2 && MEM32(0x003565B0u) >= (uint32_t)until) {
        on = 0;
        fprintf(stderr, "[sync] off from tick %u (HP1_SYNC_LOADS_UNTIL): normal play from here\n", MEM32(0x003565B0u));
    }
    return on;
}

/* Loading screens inside a level (hp1_logic.h hp1_present_timed). The game thread is the one that runs the world
 * ticks; another thread's presents and pad reads after the level's first tick, in mode 0, are a loading screen's
 * (the game thread waits in 0x147890 meanwhile). In proof runs a present moves no vblank and a pad read is held (the
 * pad as the last counted read left it, not counted): both came once a present, as fast as the host loads. Each run
 * of them is logged at the game thread's next lock event (its present, a stopwatch read or its pad read).
 * HP1_LOAD_VBLANKS=<n1,n2,...> (a proof tool, for recordings made before this, 2026-12-21, whose loading screens
 * took host time): at the end of the k-th run since the start the counter moves n_k vblanks and the pad tools count
 * n_k reads, as in the recording (one read a present), so such a recording replays past its loads. */
#include <stdatomic.h>
static pthread_t        s_game_thread;
static _Atomic int      s_game_known, s_in_level;
static _Atomic unsigned s_run_presents;
static unsigned         s_runs;

void hp1_world_tick(void)
{
    if (!atomic_load(&s_game_known)) {
        s_game_thread = pthread_self();
        atomic_store(&s_game_known, 1);
    }
    if (sl_race_steps() >= 0)          /* a level of the run, not the title's intro cut before the menus */
        atomic_store(&s_in_level, 1);
}

void hp1_level_init(void)
{
    atomic_store(&s_in_level, 0);
}

static int on_game_thread(void)
{
    return atomic_load(&s_game_known) && pthread_equal(pthread_self(), s_game_thread);
}

void hp1_lock_event(void)
{
    unsigned n, extra;
    if (!atomic_load(&s_run_presents) || !on_game_thread())
        return;
    n = atomic_exchange(&s_run_presents, 0);
    extra = hp1_list_nth(getenv("HP1_LOAD_VBLANKS"), ++s_runs);
    if (extra) {
        sl_lock_add_vblanks(extra);
        sl_pad_skip_reads((long)extra);
    }
    if (s_runs <= 20)
        fprintf(stderr, "[lock] loading screen %u in play (tick %u): %u presents, %u vblanks%s\n", s_runs,
                MEM32(0x003565B0u), n, extra, extra ? " (HP1_LOAD_VBLANKS)" : " (proof runs: the load takes no game time)");
}

/* 1: the calling thread is a loading screen's inside a level, in a proof run */
static int loading_screen(int *game)
{
    *game = on_game_thread();
    /* in a level, mode [0x3566E0] 0 only while 0x147660's loading screen is up (0x147890 sets 2 at its end) */
    return !hp1_present_timed(hp1_sync_loads_on(), atomic_load(&s_in_level) && MEM32(0x003566E0u) == 0, *game);
}

int hp1_present_is_frame(void)
{
    int game;
    if (loading_screen(&game)) {
        atomic_fetch_add(&s_run_presents, 1);
        return 0;
    }
    if (game)
        hp1_lock_event();
    return 1;
}

int hp1_pad_read_held(void)
{
    int game;
    if (loading_screen(&game))
        return 1;
    if (game)
        hp1_lock_event();
    return 0;
}

int hp1_sync_wait(int n, const char *what)
{
    struct timespec d = { 0, 1000000L };
    int depth;
    if (n >= 1500) {
        fprintf(stderr, "[sync] %s not ready after 1.5 s: the game polls it\n", what);
        return 0;
    }
    if (n == 0)
        fprintf(stderr, "[sync] waiting for the %s\n", what);
    depth = xbox_gil_suspend();
    nanosleep(&d, NULL);
    xbox_gil_resume(depth);
    return 1;
}

/* Deferred resource polls (hp1_poll_plan): the game thread polled a queued or loading request while it held a guest
 * lock the loader may need (0x35A93C: the loader's 0x18EFE0 takes it), so the poll answered "not loaded". The next
 * point of that thread that holds no guest lock (a stopwatch read, a world tick's start; the present still holds one)
 * waits for each such load, and later polls see it loaded: the same point in every run, and no thread waits for a
 * lock its waiter holds. Traced 2026-12-19 (owner-rec1): every deferral settled at the next stopwatch read. If no
 * such point comes in 3 presents the game's own polls take over (logged). */
long xbox_cs_held(void);
static uint32_t  s_later[32];
static int       s_nlater;
static pthread_t s_later_thread;

int hp1_load_deferred(uint32_t req)
{
    int k;
    if (!s_nlater || !pthread_equal(pthread_self(), s_later_thread))
        return 0;
    for (k = 0; k < s_nlater; k++)
        if (s_later[k] == req)
            return 1;
    return 0;
}

int hp1_load_defer(uint32_t req)
{
    static int said;
    if (hp1_load_deferred(req))
        return 1;
    if (s_nlater && !pthread_equal(pthread_self(), s_later_thread))
        return 0;
    if (s_nlater == (int)(sizeof s_later / sizeof s_later[0])) {
        if (!said++)
            fprintf(stderr, "[sync] more than 32 deferred loads in a pass: the rest poll as the game does\n");
        return 0;
    }
    if (!s_nlater)
        s_later_thread = pthread_self();
    s_later[s_nlater++] = req;
    if (said++ < 10)
        fprintf(stderr, "[sync] resource load %08X polled with %ld guest lock(s) held: not loaded until a "
                        "lock-free point (tick %u)\n", req, xbox_cs_held(), MEM32(0x003565B0u));
    return 1;
}

void hp1_load_settle(const char *site, int present)
{
    static int said, given_up;
    static unsigned presents;
    int k, n;
    if (!s_nlater || !pthread_equal(pthread_self(), s_later_thread))
        return;
    if (xbox_cs_held() > 0) {
        if (present && ++presents >= 3) {   /* no lock-free point in 3 passes: back to the game's own polls */
            if (given_up++ < 5)
                fprintf(stderr, "[sync] no lock-free point for the deferred loads in 3 passes: the game polls them\n");
            s_nlater = 0;
            presents = 0;
        }
        return;
    }
    if (said++ < 10)
        fprintf(stderr, "[sync] %d deferred load(s) waited for at the %s (tick %u)\n", s_nlater, site,
                MEM32(0x003565B0u));
    for (k = 0; k < s_nlater; k++)
        for (n = 0; MEM8(s_later[k] + 0x18) == 1 && hp1_sync_wait(n, "deferred resource load"); n++)
            ;
    s_nlater = 0;
    presents = 0;
}

/* Speech lines. The stream module (0x164xxx-0x165xxx) plays a line from a .hog file as stereo Xbox ADPCM (0x164820:
 * the file's rate [[stream+0xC]+8], 72 bytes per 64 samples, [[stream+0xC]+0x20] bytes) through a DirectSound
 * stream: 0x165220(stream) starts it (raw state [stream+0x90] 2 -> 4 at once, or from 0 a priming 1 first that plays
 * when primed), its worker 0x164F60 marks it over (0) once DirectSound returned every packet, and the game polls
 * 0x164C10(stream) (0 playing, 1 over or idle, 3 primed, 4 priming): the cut frame before its next shot (0xD478C),
 * the level's speech 0x50C70 (0x50C96, 0x50DAC) and 0x2F97C. Packets come back on the host's audio time, so the pass
 * that first sees a line over moved by a tick or more between runs. In proof runs a line is over in the lock's virtual
 * time instead: playing until its length plus a margin (HP1_SOUND_MARGIN_MS, default 250) has passed since its start,
 * then over, even when the host still plays its last part (logged; then the game closes or follows it as after any
 * line; traced 2026-12-19: one line in four ended on the host 0.1-0.4 s after its length, the stream starved while a
 * cut loaded). A priming poll waits for the worker (it reads the file; no frame needed). */
static int sound_margin_ms(void)
{
    static int ms = -1;
    if (ms < 0) {
        const char *e = getenv("HP1_SOUND_MARGIN_MS");
        ms = e ? atoi(e) : 250;
    }
    return ms;
}

typedef struct { uint32_t stream; uint64_t end; int seen; } Hp1Line;
static Hp1Line s_lines[8];

static Hp1Line *line_of(uint32_t stream)
{
    int k;
    for (k = 0; k < 8; k++)
        if (s_lines[k].stream == stream)
            return &s_lines[k];
    return NULL;
}

void hp1_line_prime_wait(uint32_t stream)
{
    int n = 0;
    while (stream && hp1_sync_loads_on() && MEM32(stream + 0x90) == 1 && hp1_sync_wait(n++, "speech line to prime"))
        ;
}

void hp1_line_start(uint32_t stream)
{
    static int margin_ms = -1;
    uint32_t info, bytes, rate;
    uint64_t vbl;
    Hp1Line *l;
    if (!stream || !hp1_sync_loads_on())
        return;
    if (margin_ms < 0) {
        margin_ms = sound_margin_ms();
    }
    hp1_line_prime_wait(stream);
    info = MEM32(stream + 0xC);
    bytes = info ? MEM32(info + 0x20) : 0;
    rate = info ? MEM32(info + 8) : 0;
    if (MEM32(stream + 0x90) != 4 || !rate) {
        fprintf(stderr, "[sync] speech line %08X not followed (state %u, rate %u)\n", stream, MEM32(stream + 0x90), rate);
        return;
    }
    /* vblanks = samples / rate * 60000 / 1001, rounded up, plus the margin */
    vbl = ((uint64_t)bytes / 72u * 64u * 60000u + (uint64_t)rate * 1001u - 1u) / ((uint64_t)rate * 1001u) +
          (uint64_t)margin_ms * 60u / 1001u;
    if (!(l = line_of(stream)) && !(l = line_of(0))) {
        l = &s_lines[0];
        fprintf(stderr, "[sync] more than 8 speech lines at once: the oldest is dropped\n");
    }
    l->stream = stream;
    l->end = sl_lock_vblanks() + vbl;
    l->seen = 0;
    {
        static int said;
        if (said++ < 40)
            fprintf(stderr, "[sync] speech line %08X: %u bytes at %u Hz, over after %llu vblanks\n", stream, bytes,
                    rate, (unsigned long long)vbl);
    }
}

void hp1_line_stop(uint32_t stream)
{
    Hp1Line *l = stream ? line_of(stream) : NULL;
    if (l)
        l->stream = 0;
}

uint32_t hp1_line_answer(uint32_t stream, uint32_t st)
{
    Hp1Line *l;
    uint64_t now;
    if (!stream || !hp1_sync_loads_on())
        return st;
    if (!(l = line_of(stream)))
        return st;
    now = sl_lock_vblanks();
    if (st != 0 && !l->seen++) {
        static int said;
        if (said++ < 40)
            fprintf(stderr, "[sync] speech line %08X over on the host %lld vblanks before its virtual end\n", stream,
                    (long long)(l->end - now));
    }
    if (now < l->end)
        return st == 0 || st == 1 ? 0 : st;
    if (st == 0) {   /* still playing on the host: over all the same, the same pass in every run */
        static int said;
        if (said++ < 40)
            fprintf(stderr, "[sync] speech line %08X over at its virtual end while the host still plays it\n", stream);
        st = 1;
    }
    if (getenv("HP1_CUT_TRACE"))
        fprintf(stderr, "[sync] speech line %08X over at tick %u (pass %u)\n", stream, MEM32(0x003565B0u), sl_swap_count());
    l->stream = 0;
    return st;
}

/* Sound voices (the game's voice objects, 0x163xxx): 0x163220(voice) gives a voice its DirectSound buffer
 * [voice+0x88] and plays it ([voice+0x1D] = 1), 0x163B00(voice) plays an active one again. Once a pass the sweep
 * 0x163FE0 asks each active voice's buffer IDirectSoundBuffer_GetStatus (0x1A6EA2, returning to 0x164027) and
 * releases the voice (0x163C00: [voice+0x1E] = 0, which 0x163D60 and so the game logic read, e.g. the script's
 * WaitForSpeech) once DSBSTATUS_PLAYING (bit 0) is clear. The APU clears it on the host's audio time, so the release
 * moved by a tick between runs (traced 2026-12-19: WaitForSpeech in level 6 ended at tick 3109 or 3110). In proof runs a
 * non-looping voice ([voice+0x24] != 1) plays in the lock's virtual time instead: its sample [voice+0x20] (bytes +8,
 * Xbox ADPCM if byte +4, mono: 36 bytes per 64 frames, else 16-bit PCM) at [voice+0x68] Hz, plus the margin; that
 * sweep sees bit 0 set until then and clear from then on (the release then stops a buffer the host still plays).
 * Pitch changes after the start (Doppler) and paused voices are not followed. */
typedef struct { uint32_t buffer; uint64_t end; } Hp1Voice;
static Hp1Voice s_voices[128];

static Hp1Voice *voice_of(uint32_t buffer)
{
    int k;
    for (k = 0; k < 128; k++)
        if (s_voices[k].buffer == buffer)
            return &s_voices[k];
    return NULL;
}

void hp1_voice_played(uint32_t voice)
{
    uint32_t buffer, sample, bytes, hz, frames;
    Hp1Voice *v;
    if (!voice || !hp1_sync_loads_on())
        return;
    buffer = MEM32(voice + 0x88);
    sample = MEM32(voice + 0x20);
    if (!buffer || !sample)
        return;
    if (!(v = voice_of(buffer)) && !(v = voice_of(0))) {
        static int said;
        if (!said++)
            fprintf(stderr, "[sync] more than 128 sounds at once: the rest follow the host\n");
        return;
    }
    bytes = MEM32(sample + 8);
    hz = MEM32(voice + 0x68);
    if (hz < 1000u || hz > 200000u)
        hz = MEM32(sample + 0xC);
    if (MEM32(voice + 0x24) == 1u || hz < 1000u || hz > 200000u) {
        v->buffer = 0;   /* looping, or no rate: the host decides */
        return;
    }
    frames = MEM8(sample + 4) ? bytes / 36u * 64u : bytes / 2u;
    v->buffer = buffer;
    v->end = sl_lock_vblanks() + ((uint64_t)frames * 60000u + (uint64_t)hz * 1001u - 1u) / ((uint64_t)hz * 1001u) +
             (uint64_t)sound_margin_ms() * 60u / 1001u;
}

void hp1_voice_released(uint32_t voice)
{
    Hp1Voice *v = voice && MEM32(voice + 0x88) ? voice_of(MEM32(voice + 0x88)) : NULL;
    if (v)
        v->buffer = 0;
}

void hp1_voice_status(uint32_t buffer, uint32_t status_ptr)
{
    Hp1Voice *v;
    if (!buffer || !status_ptr || !hp1_sync_loads_on() || !(v = voice_of(buffer)))
        return;
    if (sl_lock_vblanks() < v->end)
        MEM32(status_ptr) |= 1u;
    else {
        MEM32(status_ptr) &= ~1u;
        v->buffer = 0;
    }
}

/* The movie's vblank count and field (games/common/movie_clock.h), on the clock behind rdtsc. Proof runs (HP1_SEED)
 * keep D3D's own, so recordings replay as before. */
void hp1_field_status(uint32_t status)
{
    static MovieClock movie;
    static uint32_t last;
    struct timespec t;
    uint32_t v;
    int first = !movie.started;
    if (getenv("HP1_SEED"))
        return;
    clock_gettime(CLOCK_MONOTONIC, &t);
    v = movie_clock_count(&movie, (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u, MEM32(status + 4));
    MEM32(status) = movie_clock_field(MEM32(status), first ? v : last, v);
    MEM32(status + 4) = v;
    last = v;
}
