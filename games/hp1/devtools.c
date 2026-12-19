/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * devtools.c -- research switches, each off unless set:
 *
 *   HP1_START_LEVEL=<n>     once a level has played 3 s of game time ([0x3565B8] > 3.0) and the level in play
 *                           ([0x356CE4]) is at least 6, load level n (6..0x4B) with the game's own loader
 *                           0x145B30(level) (cdecl; what the script command StartLevel calls). Names at 0x21BB90
 *                           from index 6: 7 night0, 20 Hogwarts (Harry on the floor), 71 night0intro (the arrival
 *                           with the boats), 32.. the hpmNN cuts. Once per run.
 *   HP1_NOSKIP_AFTER_LEVEL=1 with it: Skip Cutscenes off once the level is loaded (watch its own scenes).
 *   HP1_SCRIPT_TRACE=1      after each run of a level script (0x14D790(ctx)): a line when the command a script holds
 *                           on changes (index, name, letterbox [0x32E224], speech [0x331798], game time).
 *   HP1_PEEK="addr:f|x|d,…" up to 16 guest words (float, hex, signed) every 60 loop passes, with the pass number
 *                           and the host's monotonic time.
 *   HP1_CUT_TRACE=1         the cut frame 0xD4660: a line when its shot watch (0x180F60) or its speech line check
 *                           (0x164C10 on [0x33FF08], the worker's raw [stream+0x90]) changes, and at each next shot
 *                           (0xD42F0), with the tick, the pass and the cut position [0x373D1C].
 *   HP1_ENG_TRACE=<t0>:<t1> each draw of the engine generator 0x1597A0 in ticks t0..t1 (and any off the game thread)
 *                           with its caller and the stack's code words.
 *   HP1_FF_OLD_UNTIL=<n>    a proof tool: until the title's n-th frame (the pass column of the step log) Skip Cutscenes'
 *                           fast-forward repeats the game tick 8 times even after the game left play, as 0.2.0 did
 *                           (hooks.c sub_00140CE0), so a recording made with 0.2.0 replays the same up to a spot and
 *                           then runs with the fix.
 *   HP1_MEMSNAP=<dir>       .data 0x210F20..0x375330 to <dir>/s<pass>.bin every 120 loop passes (diff the
 *                           snapshots of two game states to find a state word).
 *
 * The step lock's proof tools (HP1_STEP_LOG, HP1_PAD_*, HP1_SEED, HP1_STALL, HP1_SHOT_STEPS) are in
 * engine/src/common/steplock.c; clock.c holds this game's addresses. */
#define RECOMP_GENERATED_CODE 1   /* the register names (eax, esp, ...) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include "recomp_funcs.h"
#include "devtools.h"
#include "hp1_logic.h"
#include "tweaks.h"
#include "common/steplock.h"

#define LEVEL     0x00356CE4u
#define GAME_TIME 0x003565B8u

void hp1_start_level_tick(void)
{
    static int want = -1;
    if (want < 0) {
        const char *e = getenv("HP1_START_LEVEL");
        want = e ? (int)strtol(e, NULL, 0) : 0;
    }
    if (want >= 6 && want < 0x4C && MEM32(LEVEL) >= 6 && MEMF(GAME_TIME) > 3.0f) {
        uint32_t sa = eax, sc = ecx, sd = edx, sb = ebx, ss = esi, sdi = edi, ssp = esp;
        fprintf(stderr, "[level] loading level %d (HP1_START_LEVEL) from %u\n", want, MEM32(LEVEL));
        PUSH32(esp, (uint32_t)want);
        PUSH32(esp, 0x00145B30u);   /* a return address for the callee to pop */
        sub_00145B30();
        eax = sa; ecx = sc; edx = sd; ebx = sb; esi = ss; edi = sdi; esp = ssp;
        want = 0;
        if (getenv("HP1_NOSKIP_AFTER_LEVEL"))
            hp1_skip_cutscenes = 0;
    }
}

int hp1_ff_repeat_now(void)
{
    static long until = -1;
    if (until < 0) {
        const char *e = getenv("HP1_FF_OLD_UNTIL");
        until = e && atol(e) > 0 ? atol(e) : 0;
    }
    return hp1_ff_repeat(MEM32(0x003566E0u), sl_swap_count(), (unsigned long)until);
}

void hp1_script_trace(uint32_t ctx)
{
    static int on = -1;
    static uint32_t last_ctx[64], last_cmd[64];
    uint32_t scr, idx, k, slot = 64, ti, entry;
    if (on < 0) {
        const char *e = getenv("HP1_SCRIPT_TRACE");
        on = e && *e == '1';
    }
    if (!on || !ctx)
        return;
    scr = MEM32(ctx + 0x10);
    idx = MEM32(ctx + 0x18);
    if (!scr || idx >= MEM16(scr + 6))
        return;
    ti = MEM16(MEM32(scr + 0x28) + idx * 8u);
    entry = MEM32(0x00356FB0u) + ti * 0x48u;
    for (k = 0; k < 64; k++)
        if (last_ctx[k] == ctx || !last_ctx[k]) {
            slot = k;
            break;
        }
    if (slot < 64 && (last_ctx[slot] != ctx || last_cmd[slot] != (idx << 16 | ti))) {
        struct timespec t;
        last_ctx[slot] = ctx;
        last_cmd[slot] = idx << 16 | ti;
        clock_gettime(CLOCK_MONOTONIC, &t);
        fprintf(stderr, "[script] %7.2f s T%u game %8.2f ctx %08X held at #%u %.32s (letterbox %u, speech %u)\n",
                t.tv_sec + t.tv_nsec / 1e9, MEM32(0x003565B0u), (double)MEMF(GAME_TIME), ctx, idx, (const char *)XBOX_PTR(entry),
                MEM32(0x0032E224u), MEM32(0x00331798u));
    }
}

static void memsnap(unsigned pass)
{
    static int on = -1;
    static char dir[512];
    if (on < 0) {
        const char *e = getenv("HP1_MEMSNAP");
        on = e && *e;
        if (on)
            snprintf(dir, sizeof dir, "%s", e);
    }
    if (!on || pass % 120)
        return;
    {
        char fn[600];
        FILE *f;
        snprintf(fn, sizeof fn, "%s/s%07u.bin", dir, pass);
        if ((f = fopen(fn, "wb"))) {
            fwrite((const void *)XBOX_PTR(0x00210F20u), 1, 0x00375330u - 0x00210F20u, f);
            fclose(f);
        }
    }
}

static void peek(unsigned pass)
{
    static int on = -1, n;
    static uint32_t addr[16];
    static char kind[16];
    int k;
    if (on < 0) {
        const char *e = getenv("HP1_PEEK");
        while (e && *e && n < 16) {
            char *end;
            addr[n] = (uint32_t)strtoul(e, &end, 16);
            if (end == e)
                break;
            kind[n] = (*end == ':' && end[1]) ? end[1] : 'x';
            n++;
            e = strchr(end, ',');
            if (e)
                e++;
        }
        on = n > 0;
    }
    if (!on || pass % 60)
        return;
    {
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        fprintf(stderr, "[peek] pass %u wall %.3f", pass, t.tv_sec + t.tv_nsec / 1e9);
    }
    for (k = 0; k < n; k++) {
        if (kind[k] == 'f')
            fprintf(stderr, " %06X=%g", addr[k], (double)MEMF(addr[k]));
        else if (kind[k] == 'd')
            fprintf(stderr, " %06X=%d", addr[k], (int32_t)MEM32(addr[k]));
        else
            fprintf(stderr, " %06X=%08X", addr[k], MEM32(addr[k]));
    }
    fprintf(stderr, "\n");
}

static pthread_t s_game_thread;
static int s_game_thread_set;

/* HP1_ENG_TRACE=<t0>:<t1>: each draw of the engine generator 0x1597A0 while the tick [0x3565B0] is in t0..t1 (and
 * every draw off the game thread) with its caller. */
void hp1_eng_trace(uint32_t ret)
{
    static int on = -1;
    static unsigned t0, t1;
    unsigned t = MEM32(0x003565B0u);
    int off;
    if (on < 0) {
        const char *e = getenv("HP1_ENG_TRACE");
        on = e && *e && sscanf(e, "%u:%u", &t0, &t1) == 2;
    }
    if (!on)
        return;
    off = s_game_thread_set && !pthread_equal(pthread_self(), s_game_thread);
    if (off || (t >= t0 && t <= t1)) {
        fprintf(stderr, "[eng] T%u rf%ld pass %u from %08X%s", t, sl_race_steps(), sl_swap_count(), ret,
                off ? " (not the game thread)" : "");
        if (ret != 0x00159BC6u) {   /* the render's draw is every pass: the others with the stack's code words */
            uint32_t a, n = 0;
            for (a = esp + 4; a < esp + 0x400 && n < 14; a += 4)
                if (MEM32(a) >= 0x00011000u && MEM32(a) < 0x001F6000u) {
                    fprintf(stderr, " %06X", MEM32(a));
                    n++;
                }
        }
        fputc('\n', stderr);
    }
}

void hp1_devtools_frame(void)
{
    static unsigned pass;
    if (!s_game_thread_set) {
        s_game_thread = pthread_self();
        s_game_thread_set = 1;
    }
    pass++;
    memsnap(pass);
    peek(pass);
}

static int cut_trace_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("HP1_CUT_TRACE");
        on = e && *e == '1';
    }
    return on;
}

static uint32_t s_watch = 0xFFu;

static void cut_line(const char *what, uint32_t a, uint32_t b)
{
    fprintf(stderr, "[cut] T%u rf%ld pass %u %s %u %u (pos %.4f shot %u/%u)\n", MEM32(0x003565B0u), sl_race_steps(),
            sl_swap_count(), what, a, b, (double)MEMF(0x00373D1Cu), MEM32(0x0033FF00u), MEM32(0x0033FEFCu));
}

void hp1_cut_trace_watch(uint32_t running)
{
    if (cut_trace_on() && running != s_watch) {
        s_watch = running;
        cut_line("watch", running, 0);
    }
}

void hp1_cut_trace_line(uint32_t stream, uint32_t st)
{
    static uint32_t last = 0xFFFFFFFFu;
    if (cut_trace_on() && st != last) {
        last = st;
        cut_line("line", st, stream ? MEM32(stream + 0x90) : 0xFFFFFFFFu);
    }
}

void hp1_cut_trace_next(uint32_t ret)
{
    if (cut_trace_on())
        cut_line("next shot from", ret, s_watch);
}
