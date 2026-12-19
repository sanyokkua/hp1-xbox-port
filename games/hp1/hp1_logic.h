/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * hp1_logic.h -- the game layer's pure parts (games/hp1/tests/test_hp1_logic.c): which movies are logos, which
 * stopwatch reads are a storage message's minimum wait, the engine generator's refill, the step log's hash. */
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

#endif
