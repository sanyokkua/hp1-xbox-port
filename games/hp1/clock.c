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
 * drawing while it loads, as on the console.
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
#include "recomp_funcs.h"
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

int hp1_sync_loads_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("HP1_SYNC_LOADS");
        on = e ? atoi(e) != 0 : getenv("HP1_SEED") != NULL;
        if (on)
            fprintf(stderr, "[sync] the cut start waits for its loads (replay runs the same in every run)\n");
    }
    return on;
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
