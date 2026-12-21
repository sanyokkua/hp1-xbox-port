/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * hp1_logic.h -- the game layer's pure parts (games/hp1/tests/test_hp1_logic.c): which movies are logos, which
 * stopwatch reads are a storage message's minimum wait, the engine generator's refill, the step log's hash, the load
 * sync's plan at a resource poll. */
#ifndef HP1_LOGIC_H
#define HP1_LOGIC_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The boot sequence (0x23D50) plays movies/splashwb.thp and movies/ea_<language>.thp through the movie player
 * 0x164460; movies/frontend.thp (the menu's background) and movies/ps_trail.thp are not logos. Case ignored. */
static inline int hp1_logo_movie(const char *name)
{
    static const char *const logos[] = { "movies/splashwb.thp", "movies/ea_" };
    size_t k, i;
    if (!name)
        return 0;
    for (k = 0; k < sizeof logos / sizeof logos[0]; k++) {
        const char *l = logos[k];
        for (i = 0; l[i]; i++) {
            char c = name[i];
            if (c >= 'A' && c <= 'Z')
                c = (char)(c - 'A' + 'a');
            if (c != l[i])
                break;
        }
        if (!l[i] && (k == 1 || !name[i]))
            return 1;
    }
    return 0;
}

/* A storage message's minimum time: right after the stopwatch read 0x162BE0 the caller runs
 *     sub eax, <start> / add esp, 4 / cmp eax, 500|750 / jbe <back>
 * (500 and 750 units of the 250 Hz watch: 2 s and 3 s), drawing nothing. `c` = the 20 code bytes at the return
 * address. */
static inline int hp1_min_wait_loop(const uint8_t *c)
{
    uint32_t k, imm;
    if (c[0] != 0x2B)                          /* sub eax, r/m32 */
        return 0;
    for (k = 2; k < 8; k++)                    /* past its operand (a register or [disp32]) */
        if (c[k] == 0x83 && c[k + 1] == 0xC4 && c[k + 2] == 0x04 && c[k + 3] == 0x3D) {
            memcpy(&imm, c + k + 4, 4);
            return (imm == 500u || imm == 750u) && c[k + 8] == 0x76 && (int8_t)c[k + 9] < 0;
        }
    return 0;
}

/* The engine generator's fill (0x1598E0, once at boot): 11 words by xorshift 13/17/5 from 0xFFFFFFFF; the game then
 * sets j = 0, k = 7 and its ready byte. The same fill from another start word reseeds it (0 would give zeros: the
 * game's own start word is used then). */
static inline void hp1_engine_fill(uint32_t seed, uint32_t w[11])
{
    uint32_t x = seed ? seed : 0xFFFFFFFFu;
    int i;
    for (i = 0; i < 11; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        w[i] = x;
    }
}

static inline uint32_t hp1_fnv(uint32_t h, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    while (n--)
        h = (h ^ *b++) * 16777619u;
    return h;
}

/* The load sync (proof runs, clock.c) at a resource poll 0x1686B0 (request state 1: queued or loading). The game polls
 * there with its wait flag off from inside its frame, where it may hold guest locks: the loader thread takes the
 * engine lock 0x35A93C to finish some loads (0x18EFE0), so blocking the game thread while it holds that lock never
 * ends (owner-rec1, level 6, tick 6883). So: wait for the loader only while holding no guest lock; otherwise answer
 * "not loaded" (what the game sees whenever a load is not done) and wait at the thread's next point that holds no
 * lock (clock.c hp1_load_settle); until then every poll of that request gets the same answer. */
enum { HP1_POLL_GAME, HP1_POLL_WAIT, HP1_POLL_LATER };

static inline int hp1_poll_plan(int sync, uint8_t state, long locks_held, int deferred)
{
    if (!sync)
        return HP1_POLL_GAME;
    if (deferred)
        return HP1_POLL_LATER;
    if (state != 1)
        return HP1_POLL_GAME;
    return locks_held > 0 ? HP1_POLL_LATER : HP1_POLL_WAIT;
}

/* Skip Cutscenes' fast-forward runs the game tick 0x140CE0 up to 8 times a call. The game itself calls that tick only
 * in play (mode [0x3566E0] 2: the mode switch at 0x141CE4 and a cut's end at 0x140FA0), so a repeat runs only while the
 * mode is still 2. A tick whose script started a cut (mode 9) and then went on ticking reached the next script command
 * inside the cut: in the Dark Arts class a help message (mode 5, 0x29190) took over the cut, its end (0x140E70) went
 * straight back to play without the cut's fade-in (0x140F8A), and the screen stayed faded out: no world drawn.
 * old_until (HP1_FF_OLD_UNTIL, a proof tool, 0 = off): before that title frame the repeats go on as in 0.2.0. */
static inline int hp1_ff_repeat(uint32_t mode, unsigned long frame, unsigned long old_until)
{
    return mode == 2u || frame < old_until;
}

/* A loading screen inside a level (a script's room load 0x147890 / 0x1476E0: the game thread loads while the thread
 * 0x1474C0, started by 0x147660, draws a blinking sign and presents until [0x356A74] is set). Its presents come as
 * fast as the host loads, and each one moved the lock's counter a vblank: the world then caught up that host time
 * (0..10 ticks at the game thread's next frame read) and the generators drawn per frame split (owner6, level 8, tick
 * 9777). In proof runs (sync) a present of another thread than the game's, after the level's first tick, is no
 * vblank: the load takes no game time, the same in every run. Normal play and the level loads stay as they were. */
static inline int hp1_present_timed(int sync, int in_level, int game_thread)
{
    return !sync || !in_level || game_thread;
}

/* The n-th (1-based) number of a comma list ("13,0,40"); 0 when there is none (HP1_LOAD_VBLANKS). */
static inline unsigned hp1_list_nth(const char *list, unsigned n)
{
    unsigned k = 1, v = 0;
    if (!list || !n)
        return 0;
    for (; *list; list++) {
        if (*list == ',') {
            if (k++ == n)
                return v;
            v = 0;
        } else if (*list >= '0' && *list <= '9')
            v = v * 10u + (unsigned)(*list - '0');
    }
    return k == n ? v : 0;
}

#endif
