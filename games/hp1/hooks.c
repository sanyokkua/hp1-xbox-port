/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * hooks.c -- Harry Potter and the Sorcerer's Stone's overrides of lifted functions. engine/tools/regen.sh passes this
 * file to the lifter: a `void sub_XXXXXXXX(void)` here replaces the lifted function, `extern void
 * sub_XXXXXXXX_gen(void);` keeps the lifted body under that name so a wrapper can call it. */
#define RECOMP_GENERATED_CODE 1   /* the register names (eax, esp, ...) */
#include "recomp_funcs.h"
#include "xdk/xdk_hooks.h"
#include "common/steplock.h"
#include "clock.h"
#include "devtools.h"
#include "pause.h"
#include "tweaks.h"
#include <stdio.h>
#include <stdlib.h>

/* ---- XDK library (bodies in engine/src/xdk) ----------------------------------------------------------------------
 * The title is built with XDK 5659, the bodies were written for 5849. Each address was found with tools/sigmatch.py
 * from the NFSU2 XBE (one match each) and the function compared instruction by instruction with NFSU2's: the same code
 * in both builds, only absolute addresses moved (checked 2026-12-19). So the 5849 bodies
 * apply as they are: device pointer +0x2C / +0x30, the D3D block's +0x1BC flip count, the DSP scratch
 * [[[ecx+8]+0x10]] + 0x810, and the AC'97 reset's call layout (return offsets 0x14, 0x67, 0x6F). */
extern void sub_00195DB0_gen(void);   /* D3D: wait for a fence (D3D_BlockOnTime) */
extern void sub_00198BA0_gen(void);   /* D3D: vblank handler */
extern void sub_00199110_gen(void);   /* D3D: PGRAPH software-method handler */
extern void sub_00196B0D_gen(void);   /* D3D: load the DAC palette */
extern void sub_001A9612_gen(void);   /* DirectSound: post a command to the DSP */

static const XdkAddrs k_xdk = {
    .d3d_device_ptr = 0x001A13F8u,
    .ac97_nabm_table = 0x001C2F40u,
    .ds_lock = sub_001A5D30,
    .ds_unlock = sub_001A5D52,
    .ac97_rearm = sub_001AFAFA,
    .ac97_reset_va = 0x001AFCF0u,
    .ac97_ret_lock = 0x14, .ac97_ret_rearm = 0x67, .ac97_ret_unlock = 0x6F,
};

void sub_00186D70(void) { xdk_memmove_cdecl(); }   /* the C runtime's memmove (memcpy is the same code), linked once */
void sub_00195DB0(void) { xdk_d3d_fence(&k_xdk, sub_00195DB0_gen); }
void sub_00198BA0(void) { xdk_d3d_vblank(sub_00198BA0_gen); }
void sub_00199110(void) { xdk_d3d_pgraph(sub_00199110_gen); }
void sub_00196B0D(void) { xdk_d3d_dac_palette(sub_00196B0D_gen); }
void sub_001A9612(void) { xdk_dsound_dsp_post(sub_001A9612_gen); }
void sub_001AFCF0(void) { xdk_ac97_reset(&k_xdk); }

/* ---- the step lock (clock.c, engine/src/common/steplock.c) ------------------------------------------------------ */

/* XAPI QueryPerformanceCounter (stdcall: one LARGE_INTEGER*, returns TRUE): a bare rdtsc. The stopwatches' three
 * calls get the lock's counter; every other caller (the C runtime's cookie, D3D, the movie library) the real one. In
 * the stopwatch read (0x162BF6) the read's own caller is 28 bytes up: 8 bytes of locals, esi, ebx, edi, the
 * argument and this call's return. */
extern void sub_0018DDA3_gen(void);
void sub_0018DDA3(void)
{
    uint64_t v;
    uint32_t ret = MEM32(esp);
    if (sl_lock_qpc(ret, ret == 0x00162BFBu ? MEM32(esp + 28) : 0, &v)) {
        uint32_t p = MEM32(esp + 4);
        MEM32(p) = (uint32_t)v;
        MEM32(p + 4) = (uint32_t)(v >> 32);
        eax = 1;
        esp += 8;
        return;
    }
    sub_0018DDA3_gen();
}

/* Stopwatch read (cdecl: the watch; units since it was made). A storage message's minimum wait (tweaks.c): with Skip
 * Save Messages it answers "long past" (minus any start, past 750); without, each read of the wait is a vblank. */
extern void sub_00162BE0_gen(void);
void sub_00162BE0(void)
{
    int wait = hp1_save_wait(MEM32(esp));
    if (wait && !hp1_skip_save_messages_on())
        sl_lock_wait_read();
    sub_00162BE0_gen();
    if (wait && hp1_skip_save_messages_on()) {
        static int told;
        if (!told++)
            fprintf(stderr, "[save] storage message wait skipped (Skip Save Messages)\n");
        eax = 0x7FFFFFFFu;
    }
}

/* D3D Swap (from the present 0x15A0D0, once a loop pass): the lock's frame in modes without a frame read, and the
 * once-a-pass tools. */
extern void sub_0019E3B0_gen(void);
void sub_0019E3B0(void)
{
    sl_lock_swap();
    sl_world_update(0);
    hp1_present_probe();
    hp1_devtools_frame();
    sub_0019E3B0_gen();
}

/* The level init (no arguments): a new level for the step log and the pad tools. */
extern void sub_00140410_gen(void);
void sub_00140410(void)
{
    sl_race_start();
    sub_00140410_gen();
}

/* 0xF4E50, first called by the level init at 0x140710, right after its LCG seed: HP1_SEED's point. */
extern void sub_000F4E50_gen(void);
void sub_000F4E50(void)
{
    if (MEM32(esp) == 0x00140715u)
        sl_race_load();
    sub_000F4E50_gen();
}

/* The engine clock's tick (cdecl, T): each world tick starts with it in the in-game and the cut frame's tick loops
 * (returns 0x141B56, 0x141246): the step log's line, the stall and the shots, before the tick. */
extern void sub_00177620_gen(void);
void sub_00177620(void)
{
    uint32_t ret = MEM32(esp);
    if (ret == 0x00141B56u || ret == 0x00141246u)
        sl_race_batch(0);
    sub_00177620_gen();
}

/* XInputGetState (stdcall: handle, XINPUT_STATE*), from the pad poll 0x1678E0 for each connected port: pad 1's
 * (state buffer 0x369674, seen in a run: the first port the poll reads) feeds the pad tools and the settings menu's
 * pause; the fast-forward's check runs once a poll. Each new buffer is logged once. */
extern void sub_001F523C_gen(void);
void sub_001F523C(void)
{
    static uint32_t seen[4];
    uint32_t state = MEM32(esp + 8), k;
    sub_001F523C_gen();
    for (k = 0; k < 4 && seen[k] != state; k++)
        if (!seen[k]) {
            seen[k] = state;
            fprintf(stderr, "[pad] XInputGetState: state buffer %08X, result %u\n", state, eax);
            break;
        }
    hp1_tweaks_frame();
    if (eax == 0 && state == 0x00369674u) {
        sl_pad_state(state);
        hp1_pause_pad(state);
    }
}

/* ---- tweaks (tweaks.c) and research switches (devtools.c) ---------------------------------------------------- */

/* The movie player (cdecl: name, 0, 0, 0x1C330; the callers ignore the result). */
extern void sub_00164460_gen(void);
void sub_00164460(void)
{
    if (hp1_skip_logo(MEM32(esp + 4))) {
        eax = 0;
        esp += 4;
        return;
    }
    sub_00164460_gen();
}

/* The cut's skip query (no arguments, the answer in al). */
extern void sub_000D1550_gen(void);
void sub_000D1550(void)
{
    if (hp1_cut_skip()) {
        eax = (eax & ~0xFFu) | 1u;
        esp += 4;
        return;
    }
    sub_000D1550_gen();
}

/* The game tick (state 2, once a world tick; no arguments): the level loader switch, and the fast-forward's
 * repeats. */
extern void sub_00140CE0_gen(void);
void sub_00140CE0(void)
{
    int k;
    hp1_start_level_tick();
    for (k = hp1_ff_ticks(); k > 0; k--) {
        uint32_t sp = esp;
        sub_00140CE0_gen();
        if (k > 1)
            esp = sp;   /* the return address again, for the next repeat */
    }
}

/* The wand shuffle's box update (cdecl, box): the step size [0x21B7DC] times the fast-forward for this call. */
extern void sub_000D4EF0_gen(void);
void sub_000D4EF0(void)
{
    if (hp1_fast_forward()) {
        float dt = MEMF(0x0021B7DCu);
        MEMF(0x0021B7DCu) = dt * (float)hp1_ff_ticks();
        sub_000D4EF0_gen();
        MEMF(0x0021B7DCu) = dt;
        return;
    }
    sub_000D4EF0_gen();
}

/* The level script runner (cdecl, ctx). */
extern void sub_0014D790_gen(void);
void sub_0014D790(void)
{
    uint32_t ctx = MEM32(esp + 4);
    sub_0014D790_gen();
    hp1_ff_note_hold(ctx);
    hp1_script_trace(ctx);
}

/* Guest addresses the game's own C code answers for indirect calls (none). */
recomp_func_t recomp_lookup_manual(uint32_t va)
{
    (void)va;
    return (recomp_func_t)0;
}


/* The cut start gate in 0xD47C9..0xD47F8: the cut object idle (0x180EE0 returns 0), its speech stream primed
 * (0x164C10 returns 3) and 0xCED00 true. The resource loader and the stream worker threads make them so on host
 * time, so the pass that first sees them decides on which tick the cut starts. With HP1_SYNC_LOADS (clock.c) the game
 * thread waits at each check until it passes, and the cut starts on the same pass in every run. */
extern void sub_00180EE0_gen(void);
void sub_00180EE0(void)
{
    if (MEM32(esp) == 0x000D47CEu && hp1_sync_loads_on()) {
        uint32_t sp = esp;
        int n = 0;
        for (;;) {
            sub_00180EE0_gen();
            if ((eax & 0xFFu) == 0 || !hp1_sync_wait(n++, "cut object"))
                return;
            esp = sp;
        }
    }
    sub_00180EE0_gen();
}

extern void sub_00164C10_gen(void);
void sub_00164C10(void)
{
    if (MEM32(esp) == 0x000D47E5u && hp1_sync_loads_on()) {
        uint32_t sp = esp;
        int n = 0;
        for (;;) {
            sub_00164C10_gen();
            if (eax == 3 || !hp1_sync_wait(n++, "speech stream"))
                return;
            esp = sp;
        }
    }
    sub_00164C10_gen();
}

extern void sub_000CED00_gen(void);
void sub_000CED00(void)
{
    if (MEM32(esp) == 0x000D47F6u && hp1_sync_loads_on()) {
        uint32_t sp = esp;
        int n = 0;
        for (;;) {
            sub_000CED00_gen();
            if ((eax & 0xFFu) != 0 || !hp1_sync_wait(n++, "cut resources"))
                return;
            esp = sp;
        }
    }
    sub_000CED00_gen();
}

/* Resource poll (cdecl: request, wait): returns the data once the loader thread set the request's state [+0x18] to 2;
 * with wait set it first blocks on the loader's event while the state is 1 (queued or loading). With HP1_SYNC_LOADS
 * every poll waits so, and objects that wait for a resource (pickups, models) come in on the same pass in every run. */
extern void sub_001686B0_gen(void);
void sub_001686B0(void)
{
    if (hp1_sync_loads_on() && MEM8(MEM32(esp + 4) + 0x18) == 1) {
        static int said;
        if (said++ < 5)
            fprintf(stderr, "[sync] waiting for a resource load (request %08X)\n", MEM32(esp + 4));
        MEM8(esp + 8) = 1;
    }
    sub_001686B0_gen();
}
