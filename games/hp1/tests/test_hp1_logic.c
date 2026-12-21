/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
#include <stdio.h>
#include "hp1_logic.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
    /* logos: the two boot movies, any language, case ignored; the menu's background and the trailer are kept */
    CHECK(hp1_logo_movie("movies/splashwb.thp"));
    CHECK(hp1_logo_movie("movies/ea_english.thp"));
    CHECK(hp1_logo_movie("MOVIES/EA_Swedish.thp"));
    CHECK(!hp1_logo_movie("movies/frontend.thp"));
    CHECK(!hp1_logo_movie("movies/ps_trail.thp"));
    CHECK(!hp1_logo_movie("movies/splashwb.thp2"));
    CHECK(!hp1_logo_movie("movies/ea"));
    CHECK(!hp1_logo_movie(""));
    CHECK(!hp1_logo_movie(NULL));

    /* the storage message's wait, as at 0x5141E: sub eax,ebx / add esp,4 / cmp eax,500 / jbe -0x18 */
    {
        const uint8_t loop500[20] = { 0x2B, 0xC3, 0x83, 0xC4, 0x04, 0x3D, 0xF4, 0x01, 0, 0, 0x76, 0xE8 };
        const uint8_t loop750_mem[20] = { 0x2B, 0x05, 0x94, 0xE4, 0x32, 0x00, 0x83, 0xC4, 0x04, 0x3D, 0xEE, 0x02, 0, 0,
                                          0x76, 0xD0 };
        const uint8_t loop400[20] = { 0x2B, 0xC3, 0x83, 0xC4, 0x04, 0x3D, 0x90, 0x01, 0, 0, 0x76, 0xE8 };
        const uint8_t forward[20] = { 0x2B, 0xC3, 0x83, 0xC4, 0x04, 0x3D, 0xF4, 0x01, 0, 0, 0x76, 0x18 };
        /* 0x2B580: sub eax,[0x32E494] / add esp,8 / cmp eax,500 / ja +0x20: a one-off test, not a wait */
        const uint8_t once[20] = { 0x2B, 0x05, 0x94, 0xE4, 0x32, 0x00, 0x83, 0xC4, 0x08, 0x3D, 0xF4, 0x01, 0, 0, 0x77,
                                   0x20 };
        const uint8_t other[20] = { 0x8B, 0x0D, 0xB0, 0x65, 0x35, 0x00 };   /* the main loop's read, 0x141AEF */
        CHECK(hp1_min_wait_loop(loop500));
        CHECK(hp1_min_wait_loop(loop750_mem));
        CHECK(!hp1_min_wait_loop(loop400));
        CHECK(!hp1_min_wait_loop(forward));
        CHECK(!hp1_min_wait_loop(once));
        CHECK(!hp1_min_wait_loop(other));
    }

    /* the engine generator's boot fill from 0xFFFFFFFF (values from the xorshift by hand) */
    {
        uint32_t w[11], z[11];
        hp1_engine_fill(0xFFFFFFFFu, w);
        CHECK(w[0] == 0x0003E01Fu && w[1] == 0xFC07FDFFu && w[2] == 0x74BB9843u && w[10] == 0xE43AF8EFu);
        hp1_engine_fill(0, z);
        CHECK(!memcmp(w, z, sizeof w));      /* 0 means the game's own start */
        hp1_engine_fill(0x1234u, w);
        CHECK(w[0] == 0x4A94F1F7u);
    }

    /* load sync at a resource poll (0x1686B0): wait for the loader only while holding no guest lock (owner-rec1,
     * level 6, tick 6883: the frame held 0x35A93C and the loader needed it -> deadlock); otherwise not loaded this
     * pass and the wait at the present; a deferred request answers not loaded until then */
    CHECK(hp1_poll_plan(0, 1, 0, 0) == HP1_POLL_GAME);     /* normal play: the game as it is */
    CHECK(hp1_poll_plan(0, 1, 1, 1) == HP1_POLL_GAME);
    CHECK(hp1_poll_plan(1, 2, 0, 0) == HP1_POLL_GAME);     /* loaded */
    CHECK(hp1_poll_plan(1, 0, 1, 0) == HP1_POLL_GAME);     /* not requested */
    CHECK(hp1_poll_plan(1, 3, 1, 0) == HP1_POLL_GAME);
    CHECK(hp1_poll_plan(1, 1, 0, 0) == HP1_POLL_WAIT);     /* queued or loading, no lock held */
    CHECK(hp1_poll_plan(1, 1, 1, 0) == HP1_POLL_LATER);    /* queued or loading, a lock held */
    CHECK(hp1_poll_plan(1, 1, 3, 0) == HP1_POLL_LATER);
    CHECK(hp1_poll_plan(1, 2, 0, 1) == HP1_POLL_LATER);    /* deferred this pass: loaded or not, the same answer */
    CHECK(hp1_poll_plan(1, 1, 0, 1) == HP1_POLL_LATER);

    CHECK(hp1_fnv(2166136261u, "", 0) == 2166136261u);
    CHECK(hp1_fnv(2166136261u, "a", 1) == 0xE40C292Cu);   /* FNV-1a 32 of "a" */

    CHECK(hp1_ff_repeat(2, 100, 0));        /* in play: the fast-forward's next game tick */
    CHECK(!hp1_ff_repeat(9, 100, 0));       /* a cut started in the last tick (the Dark Arts class's dada cut) */
    CHECK(!hp1_ff_repeat(5, 100, 0));       /* a help message */
    CHECK(!hp1_ff_repeat(3, 100, 0));       /* the pause menu */
    CHECK(!hp1_ff_repeat(0, 100, 0));       /* a level load */
    CHECK(hp1_ff_repeat(9, 93275, 93276));  /* HP1_FF_OLD_UNTIL: 0.2.0's repeats before the cut-over frame */
    CHECK(!hp1_ff_repeat(9, 93276, 93276)); /* and the fix from it on */
    CHECK(hp1_ff_repeat(2, 93276, 93276));

    /* a loading screen inside a level (owner6, 2026-12-21): its thread's presents are not the game's time in proof runs */
    CHECK(hp1_present_timed(0, 1, 0));      /* normal play: every present is a vblank, as before */
    CHECK(hp1_present_timed(1, 1, 1));      /* proof run, the game thread's own present */
    CHECK(!hp1_present_timed(1, 1, 0));     /* proof run, another thread's present in a level: not counted */
    CHECK(hp1_present_timed(1, 0, 0));      /* before the level's first tick (its load): as before */

    /* HP1_LOAD_VBLANKS: the n-th loading screen's vblanks, 1-based; 0 when the list has no such entry */
    CHECK(hp1_list_nth("13", 1) == 13);
    CHECK(hp1_list_nth("13", 2) == 0);
    CHECK(hp1_list_nth("13,0,40", 3) == 40);
    CHECK(hp1_list_nth("13,0,40", 2) == 0);
    CHECK(hp1_list_nth("", 1) == 0);
    CHECK(hp1_list_nth(NULL, 1) == 0);
    CHECK(hp1_list_nth("7", 0) == 0);
    if (fails)
        return 1;
    printf("hp1 logic ok\n");
    return 0;
}
