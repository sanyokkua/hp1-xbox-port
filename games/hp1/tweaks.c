/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * tweaks.c -- the three Tweaks rows (options.cpp), each off by default.
 *
 * Skip Logo Movies (HP1_SKIP_LOGOS, read at start). The boot sequence 0x23D50 sets the byte [0x3253CC] to 1 and
 * plays movies/splashwb.thp and movies/ea_<language>.thp with the movie player 0x164460 (cdecl: name, 0, 0, 0x1C330;
 * the callers ignore its result). A button press that skips a movie clears that byte; not playing the movie leaves
 * it at 1, as if it ran to its end, so what follows is the same. Other movies (the menu's background, cut scenes)
 * play.
 *
 * Skip Cutscenes (HP1_SKIP_CUTSCENES, live). Story scenes come two ways.
 * - Cuts (cut/hpmNN.hog sub-levels) have the game's own skip, 0xD1550, asked by the cut update 0xD4660: with either
 *   of two pad actions held ([0x356C04], [0x356C34]) and the cut allowed by the byte [0x329DB4 + cut id] (cuts seen
 *   before), it sets the byte [0x33FF34] and the cut ends at its next update (0xD42F0). The answer here is "pressed
 *   and allowed" once per cut, cut 0x28 (the arrival: boats, sorting, Great Hall) included, which the game never
 *   lets a player skip; the flag is set first, or that cut's fade restarts on every answer (90 s of black). Each
 *   "pressed" restarts the cut's 0.5 s fade-out (0xDC7B0), so the answer holds for the rest of the game tick it was
 *   given in ([0x3565C4] counts ticks): cut 0x28's update asks twice in one tick (0xD46BF, 0xD46FF).
 * - Scenes inside a level are level scripts with the letterbox up ([0x32E224]: 2 bars coming in, 1 in; script
 *   command setletterbox 0x4CAD0). They have no skip, so they are fast-forwarded: their commands hold on game time,
 *   on speech ([0x331798] != 0) or on animations, all advanced by the game tick 0x140CE0 (once per 25 Hz world
 *   tick). While such a scene plays each call of the tick runs it 8 times (HP1_FF_TICKS), the sound is muted and a
 *   line of speech is stopped with the game's own stop (0x4F5F0: frees the stream and the sound, the state to 0).
 *   A 15 s scene passes in about 2 s. The wand shuffle in Ollivanders (script command muddlewands, 0x4CB30) steps
 *   its three boxes once a drawn frame (0xD5760 -> 0xD4EF0(box)) by the step size [0x21B7DC] (0.04 s; the game only
 *   reads it): while fast-forwarding that one call sees it 8 times longer, and the word is put back after the call.
 *   Running everything else per frame 8 times sent the game to the title at the end of Diagon Alley: not done.
 *
 * Skip Save Messages (HP1_SKIP_SAVE_MESSAGES, live). Around saving, loading and New Game the game shows its
 * storage messages for a minimum time: a busy loop on the 250 Hz main stopwatch (0x162BE0), 2 s or 3 s (500 or
 * 750 units), drawing nothing (17 loops: 0x2B5A0.., 0x5141E, 0x5186F, 0x51AF0). With the row on, a read whose return
 * address is that loop's shape (hp1_logic.h) answers "long past"; every other stopwatch read keeps its time. */
#define RECOMP_GENERATED_CODE 1   /* the register names (eax, esp, ...) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "recomp_funcs.h"
#include "hp1_logic.h"
#include "tweaks.h"

void xa2_set_mute(int on);   /* apu_xaudio2.h */

#define CUT_ID        0x0033FF14u
#define CUT_SKIP_FLAG 0x0033FF34u
#define TICKS         0x003565C4u
#define LETTERBOX     0x0032E224u
#define SPEECH        0x00331798u
#define SCRIPT_TABLE  0x00356FB0u

/* hp1_skip_cutscenes, hp1_skip_save_messages: defined with the rows (options.cpp). */

static int env_on(const char *name)
{
    const char *e = getenv(name);
    return e && *e == '1';
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* ---- Skip Logo Movies ---------------------------------------------------------------------------------------- */

int hp1_skip_logo(uint32_t name_va)
{
    static int on = -1;
    const char *name;
    if (on < 0)
        on = env_on("HP1_SKIP_LOGOS");
    if (!on || name_va < 0x10000u)
        return 0;
    name = (const char *)XBOX_PTR(name_va);
    if (!hp1_logo_movie(name))
        return 0;
    fprintf(stderr, "[logos] %.40s not played (Skip Logo Movies)\n", name);
    return 1;
}

/* ---- Skip Save Messages -------------------------------------------------------------------------------------- */

int hp1_skip_save_messages_on(void)
{
    if (hp1_skip_save_messages < 0)
        hp1_skip_save_messages = env_on("HP1_SKIP_SAVE_MESSAGES");
    return hp1_skip_save_messages;
}

int hp1_save_wait(uint32_t ret)
{
    if (ret < 0x00011000u || ret >= 0x001F0000u)     /* the game's own code, not the libraries */
        return 0;
    return hp1_min_wait_loop((const uint8_t *)XBOX_PTR(ret));
}

/* ---- Skip Cutscenes ------------------------------------------------------------------------------------------ */

static int skip_cutscenes_on(void)
{
    if (hp1_skip_cutscenes < 0)
        hp1_skip_cutscenes = env_on("HP1_SKIP_CUTSCENES");
    return hp1_skip_cutscenes;
}

int hp1_cut_skip(void)
{
    static uint32_t pressed_tick = 0xFFFFFFFFu, told = 0xFFFFFFFFu;
    if (!skip_cutscenes_on())
        return 0;
    if (MEM8(CUT_SKIP_FLAG))
        return pressed_tick == MEM32(TICKS);   /* the rest of the tick it was given in */
    pressed_tick = MEM32(TICKS);
    MEM8(CUT_SKIP_FLAG) = 1;
    if (told != MEM32(CUT_ID)) {
        told = MEM32(CUT_ID);
        fprintf(stderr, "[cutscene] cut %u skipped (Skip Cutscenes)\n", told);
    }
    return 1;
}

static int s_ff;                         /* a letterboxed scene is being fast-forwarded */
static unsigned s_ff_gen;                /* a new fast-forward: the hold timers start again */
static double s_ff_hold_max;
static char s_ff_hold_name[33];

int hp1_fast_forward(void)
{
    return s_ff;
}

int hp1_ff_ticks(void)
{
    static int n = -1;
    if (!s_ff)
        return 1;
    if (n < 0) {
        const char *e = getenv("HP1_FF_TICKS");
        n = e && atoi(e) > 0 && atoi(e) <= 32 ? atoi(e) : 8;
    }
    return n;
}

/* The game's own stop of a line of speech (0x4F5F0, no arguments), the registers kept. */
static void stop_speech(void)
{
    uint32_t sa = eax, sc = ecx, sd = edx, sb = ebx, ss = esi, sdi = edi, ssp = esp;
    PUSH32(esp, 0x0004F5F0u);   /* a return address for the callee to pop */
    sub_0004F5F0();
    eax = sa; ecx = sc; edx = sd; ebx = sb; esi = ss; edi = sdi; esp = ssp;
}

void hp1_tweaks_frame(void)
{
    static double t_on;
    uint32_t lb = MEM32(LETTERBOX);
    int want = skip_cutscenes_on() && (lb == 1 || lb == 2);
    if (want != s_ff) {
        s_ff = want;
        xa2_set_mute(want);
        if (want) {
            t_on = now_s();
            s_ff_gen++;
            s_ff_hold_max = 0;
            s_ff_hold_name[0] = 0;
            fprintf(stderr, "[cutscene] fast-forward (Skip Cutscenes)\n");
        } else if (now_s() - t_on > 4.0 && s_ff_hold_name[0])
            fprintf(stderr, "[cutscene] back to normal speed after %.1f s; slowest: %s held %.1f s\n", now_s() - t_on,
                    s_ff_hold_name, s_ff_hold_max);
        else
            fprintf(stderr, "[cutscene] back to normal speed after %.1f s\n", now_s() - t_on);
    }
    if (s_ff && MEM32(SPEECH) != 0u) {
        static int told;
        if (told++ < 50)
            fprintf(stderr, "[cutscene] line of speech stopped\n");
        stop_speech();
    }
}

/* The script runner 0x14D790(ctx): commands in order from index [ctx+0x18] of the script [ctx+0x10] (count word at
 * +6, the command list at [+0x28], 8 bytes each, the table index the first word); the command table [0x356FB0] has
 * 0x48-byte entries, the name at +0. While fast-forwarding: the command that held a script longest (wall time),
 * reported if the scene still took over 4 s (what the fast-forward does not speed up). */
void hp1_ff_note_hold(uint32_t ctx)
{
    static uint32_t c_ctx[16], c_cmd[16];
    static double c_t0[16];
    static unsigned gen;
    uint32_t scr, idx, k, slot = 16, key, entry;
    const char *name;
    if (!s_ff || !ctx)
        return;
    if (gen != s_ff_gen) {
        gen = s_ff_gen;
        memset(c_ctx, 0, sizeof c_ctx);
    }
    scr = MEM32(ctx + 0x10);
    idx = MEM32(ctx + 0x18);
    if (!scr || idx >= MEM16(scr + 6))
        return;
    key = idx << 16 | MEM16(MEM32(scr + 0x28) + idx * 8u);
    for (k = 0; k < 16; k++)
        if (c_ctx[k] == ctx || !c_ctx[k]) {
            slot = k;
            break;
        }
    if (slot == 16)
        slot = ctx % 16u;
    if (c_ctx[slot] != ctx || c_cmd[slot] != key) {
        c_ctx[slot] = ctx;
        c_cmd[slot] = key;
        c_t0[slot] = now_s();
        return;
    }
    if (now_s() - c_t0[slot] <= s_ff_hold_max)
        return;
    entry = MEM32(SCRIPT_TABLE) + (key & 0xFFFFu) * 0x48u;
    name = (const char *)XBOX_PTR(entry);
    if (!strncmp(name, "WaitLoadRoom", 12) || !strncmp(name, "WaitCutEnd", 10))
        return;                          /* the level's master script, through every scene */
    s_ff_hold_max = now_s() - c_t0[slot];
    snprintf(s_ff_hold_name, sizeof s_ff_hold_name, "%.32s", name);
}
