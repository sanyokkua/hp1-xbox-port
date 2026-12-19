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
#include "recomp_funcs.h"
#include "devtools.h"
#include "tweaks.h"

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
        fprintf(stderr, "[script] %7.2f s game %8.2f ctx %08X held at #%u %.32s (letterbox %u, speech %u)\n",
                t.tv_sec + t.tv_nsec / 1e9, (double)MEMF(GAME_TIME), ctx, idx, (const char *)XBOX_PTR(entry),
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

void hp1_devtools_frame(void)
{
    static unsigned pass;
    pass++;
    memsnap(pass);
    peek(pass);
}
