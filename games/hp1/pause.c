/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * pause.c -- the settings menu pauses the game with its own pause menu.
 *
 * The overlay (render thread) only records the request (overlay_host_pause). On the game thread, after the game's
 * XInputGetState (0x1F523C), Start (XINPUT_GAMEPAD word 0x0010) is held until the game's mode [0x3566E0] becomes 3
 * (its pause menu), at most 12 polls, then released for one poll; each poll gets a new packet number. The game's
 * pause check 0x140B40 runs in the 25 Hz game tick, so a press must last until a tick has seen it; holding it
 * longer would close the menu again (0x30800, the same action in the list state). Only in play: mode 2, not a
 * scripted camera ([0x31F5F0] != 3, which also covers the cut/hpmNN.hog cutscenes), no letterbox scene ([0x32E224] == 0)
 * and [0x33E244] == 0 (0x140B40's own condition). Elsewhere (front end, loading, cutscenes, other screens: modes 4,
 * 5, 6, 11) nothing is pressed and the log says why. Exit Game is the overlay's own quit (overlay_host_quit); the
 * game's Quit only goes back to its title. */
#define RECOMP_GENERATED_CODE 1
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include "recomp_funcs.h"
#include "pause.h"

#define MODE       0x003566E0u
#define CAMERA     0x0031F5F0u
#define LETTERBOX  0x0032E224u
#define NO_PAUSE   0x0033E244u

static _Atomic uint32_t s_pause_gen;

void overlay_host_pause(int paused)
{
    if (paused)
        atomic_fetch_add(&s_pause_gen, 1);
}

static int in_play(void)
{
    return MEM32(MODE) == 2 && MEM32(CAMERA) != 3 && MEM32(LETTERBOX) == 0 && MEM32(NO_PAUSE) == 0;
}

void hp1_pause_pad(uint32_t state)
{
    static uint32_t done_gen, packet = 0x20000000u;
    static int phase, polls;                 /* phase 1: Start held; 2: released this poll */
    uint32_t gen = atomic_load(&s_pause_gen);

    if (phase == 0 && gen != done_gen) {
        done_gen = gen;
        fprintf(stderr, "[pause] menu opened: mode %u camera %u letterbox %u no-pause %u\n", MEM32(MODE),
                MEM32(CAMERA), MEM32(LETTERBOX), MEM32(NO_PAUSE));
        if (in_play()) {
            phase = 1;
            polls = 0;
            fprintf(stderr, "[pause] pressing the game's pause (Start)\n");
        } else
            fprintf(stderr, "[pause] not in play: the game goes on\n");
    }
    if (phase == 1) {
        if (MEM32(MODE) == 3 || ++polls > 12) {
            fprintf(stderr, MEM32(MODE) == 3 ? "[pause] the game's pause menu is up (mode 3) after %d polls\n"
                                             : "[pause] no pause menu after %d polls (mode %u)\n", polls, MEM32(MODE));
            phase = 2;
        } else {
            MEM16(state + 4) = (uint16_t)(MEM16(state + 4) | 0x0010u);
            MEM32(state) = ++packet;
            return;
        }
    }
    if (phase == 2) {
        MEM16(state + 4) = (uint16_t)(MEM16(state + 4) & ~0x0010u);
        MEM32(state) = ++packet;
        phase = 0;
    }
}
