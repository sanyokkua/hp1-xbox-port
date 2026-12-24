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
#include "hp1_logic.h"
#include "devtools.h"
#include "pause.h"
#include "tweaks.h"
#include "view.h"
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
    if (ret == 0x00162BFBu || ret == 0x00162B9Eu || ret == 0x00162C5Eu)   /* the stopwatches: the lock's time */
        hp1_lock_event();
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
    hp1_load_settle("stopwatch read", 0);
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
    hp1_load_settle("present", 1);
    if (hp1_present_is_frame())
        sl_lock_swap();
    else
        sl_lock_swap_untimed();
    sl_world_update(0);
    hp1_present_probe();
    hp1_devtools_frame();
    sub_0019E3B0_gen();
}

/* The level init (no arguments; the level [0x356CE4] is set): a new level for the step log and the pad tools. The
 * title plays the story's opening cut hpm01 (level 32) as its intro, before New Game and as long as the host takes to
 * get there: in proof runs (HP1_SYNC_LOADS) that one is not a level of the run, so the step log and the pad tools
 * start at New Game's first level whatever the front end did. */
extern void sub_00140410_gen(void);
void sub_00140410(void)
{
    static int played;
    if (MEM32(0x00356CE4u) == 32 && !played && hp1_sync_loads_on())
        fprintf(stderr, "[lock] the title's intro (level 32): not a race start\n");
    else {
        played = 1;
        hp1_level_init();
        sl_race_start();
    }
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
    hp1_load_settle("tick start", 0);
    if (ret == 0x00141B56u || ret == 0x00141246u) {
        hp1_world_tick();
        sl_race_batch(0);
    }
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
        if (hp1_pad_read_held()) {
            sl_pad_state_held(state);   /* a loading screen's read (proof runs): the pad as before the load */
            return;
        }
        hp1_pause_pad(state);   /* first: the settings menu's pause press is recorded and replayed with the pad */
        sl_pad_state(state);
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
 * repeats while the game is still in play. */
extern void sub_00140CE0_gen(void);
void sub_00140CE0(void)
{
    int k;
    hp1_start_level_tick();
    for (k = hp1_ff_ticks(); k > 0; k--) {
        uint32_t sp = esp;
        sub_00140CE0_gen();
        if (k == 1 || !hp1_ff_repeat_now())
            break;      /* the game left play (a cut, a message, a load): no more ticks this call (hp1_logic.h) */
        esp = sp;       /* the return address again, for the next repeat */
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


/* Speech lines (0x164C10 polls, 0x165220 starts, 0x1651B0 closes): in proof runs a line is over in the lock's
 * virtual time (clock.c). The cut frame's poll before its next shot (0xD478C) is traced with HP1_CUT_TRACE.
 *
 * The cut start gate in 0xD47C9..0xD47F8: the cut object idle (0x180EE0 returns 0), its speech stream primed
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
    if (MEM32(esp) != 0x000D47E5u || !hp1_sync_loads_on()) {   /* every poll but the cut start gate's */
        uint32_t stream = MEM32(esp + 4), ret = MEM32(esp);
        hp1_line_prime_wait(stream);
        sub_00164C10_gen();
        eax = hp1_line_answer(stream, eax);
        if (ret == 0x000D4791u)
            hp1_cut_trace_line(stream, eax);
        return;
    }
    {
        uint32_t sp = esp;
        int n = 0;
        for (;;) {
            sub_00164C10_gen();
            if (eax == 3 || !hp1_sync_wait(n++, "speech stream"))
                return;
            esp = sp;
        }
    }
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
 * every poll waits so, and objects that wait for a resource (pickups, models) come in on the same pass in every run;
 * but not while the game thread holds a guest lock (hp1_poll_plan): then "not loaded" and the wait at its next
 * lock-free point (clock.c). */
long xbox_cs_held(void);
extern void sub_001686B0_gen(void);
void sub_001686B0(void)
{
    uint32_t req = MEM32(esp + 4);
    switch (hp1_poll_plan(hp1_sync_loads_on(), MEM8(req + 0x18), xbox_cs_held(), hp1_load_deferred(req))) {
    case HP1_POLL_WAIT: {
        static int said;
        if (said++ < 5)
            fprintf(stderr, "[sync] waiting for a resource load (request %08X)\n", req);
        MEM8(esp + 8) = 1;
        break;
    }
    case HP1_POLL_LATER:
        if (hp1_load_defer(req)) {
            eax = 0;          /* the game's answer while the load is not done: 0x1686F4 */
            esp += 4;         /* ret */
            return;
        }
        break;
    default:
        break;
    }
    sub_001686B0_gen();
}

extern void sub_00165220_gen(void);
void sub_00165220(void)
{
    uint32_t stream = MEM32(esp + 4);
    sub_00165220_gen();
    hp1_line_start(stream);
}

extern void sub_001651B0_gen(void);
void sub_001651B0(void)
{
    hp1_line_stop(MEM32(esp + 4));
    sub_001651B0_gen();
}

/* Sound voices (clock.c): the start (cdecl: voice, loop), the replay of an active one (cdecl: voice), the release
 * (cdecl: voice) and the sweep's IDirectSoundBuffer_GetStatus (stdcall: buffer, status*). */
extern void sub_00163220_gen(void);
void sub_00163220(void)
{
    uint32_t voice = MEM32(esp + 4);
    int had = voice && MEM8(voice + 0x1D);
    sub_00163220_gen();
    if (!had && voice && MEM8(voice + 0x1D))
        hp1_voice_played(voice);
}

extern void sub_00163B00_gen(void);
void sub_00163B00(void)
{
    uint32_t voice = MEM32(esp + 4);
    int replay = voice && MEM32(voice + 0x14) && MEM8(voice + 0x1D) && MEM32(voice + 0x88);
    sub_00163B00_gen();
    if (replay)
        hp1_voice_played(voice);
}

extern void sub_00163C00_gen(void);
void sub_00163C00(void)
{
    hp1_voice_released(MEM32(esp + 4));
    sub_00163C00_gen();
}

extern void sub_001A6EA2_gen(void);
void sub_001A6EA2(void)
{
    uint32_t ret = MEM32(esp), buffer = MEM32(esp + 4), status = MEM32(esp + 8);
    sub_001A6EA2_gen();
    if (ret == 0x00164027u)
        hp1_voice_status(buffer, status);
}

/* The cut watch (cdecl: cut, shot): from the cut frame 0xD4660 at 0xD473D, al = the shot still runs. */
extern void sub_00180F60_gen(void);
void sub_00180F60(void)
{
    uint32_t ret = MEM32(esp);
    sub_00180F60_gen();
    if (ret == 0x000D4742u)
        hp1_cut_trace_watch(eax & 0xFFu);
}

/* The cut's next shot (no arguments), from 0xD47AA. */
extern void sub_000D42F0_gen(void);
void sub_000D42F0(void)
{
    hp1_cut_trace_next(MEM32(esp));
    sub_000D42F0_gen();
}

/* The engine's second generator (no arguments, the draw in eax): HP1_ENG_TRACE. */
extern void sub_001597A0_gen(void);
void sub_001597A0(void)
{
    hp1_eng_trace(MEM32(esp));
    sub_001597A0_gen();
}

/* ---- Picture 16:9 / Screen and Detail Distance (view.c) ---------------------------------------------------------- */

/* XGetVideoFlags (no arguments): the title is told it has a 4:3 TV (the widescreen bit off). */
extern void sub_0018DD0B_gen(void);
void sub_0018DD0B(void)
{
    sub_0018DD0B_gen();
    eax = hp1_view_video_flags(eax);
}

/* The scene render (cdecl, camera): the world in play (returns 0x141970, 0x141995) and the cut frame (0x1410E2) open
 * the wide pass; their sorted list 0x177C60 (returns 0x1419B1, 0x1410FB) closes it. */
extern void sub_00178440_gen(void);
void sub_00178440(void)
{
    uint32_t ret = MEM32(esp);
    if (ret == 0x00141970u || ret == 0x00141995u || ret == 0x001410E2u)
        hp1_view_open(MEM32(esp + 4));
    sub_00178440_gen();
}

extern void sub_00177C60_gen(void);
void sub_00177C60(void)
{
    uint32_t ret = MEM32(esp);
    sub_00177C60_gen();
    if (ret == 0x001419B1u || ret == 0x001410FBu)
        hp1_view_close();
}

/* The scene render with its sorted list (cdecl, camera): wide for the menus' 3D and the world behind a UI screen
 * (0xCC716); the mirrors and the render-to-texture views stay 4:3. */
extern void sub_00178880_gen(void);
void sub_00178880(void)
{
    uint32_t ret = MEM32(esp);
    int wide = ret == 0x000384F7u || ret == 0x00039ECBu || ret == 0x0003A99Fu || ret == 0x0003B5C0u
               || ret == 0x0003D25Eu || ret == 0x00042EC0u || ret == 0x0004391Bu || ret == 0x000CC716u;
    if (wide)
        hp1_view_open(MEM32(esp + 4));
    sub_00178880_gen();
    if (wide)
        hp1_view_close();
}

/* The two readers of the camera's scale that are game logic: they must see the stock 4:3 value. */
extern void sub_00153080_gen(void);
void sub_00153080(void)
{
    hp1_view_logic("the spell lock-on 0x153080");
    sub_00153080_gen();
}

extern void sub_000BDF70_gen(void);
void sub_000BDF70(void)
{
    hp1_view_logic("the boss slot pick 0xBDF70");
    sub_000BDF70_gen();
}

/* The in-play HUD (no arguments, from the frame 0x141A08..0x141A17) and the Remembrall icon (0x52400, from 0x1419D4):
 * their 2D goes to the picture's edges. */
extern void sub_00151D50_gen(void);
void sub_00151D50(void) { hp1_view_hud_fn(0x00151D50u); hp1_view_hud(1); sub_00151D50_gen(); hp1_view_hud(0); }
extern void sub_00011A00_gen(void);
void sub_00011A00(void) { hp1_view_hud_fn(0x00011A00u); hp1_view_hud(1); sub_00011A00_gen(); hp1_view_hud(0); }
extern void sub_0001A630_gen(void);
void sub_0001A630(void) { hp1_view_hud_fn(0x0001A630u); hp1_view_hud(1); sub_0001A630_gen(); hp1_view_hud(0); }
extern void sub_00052400_gen(void);
void sub_00052400(void) { hp1_view_hud_fn(0x00052400u); hp1_view_hud(1); sub_00052400_gen(); hp1_view_hud(0); }
extern void sub_0014FB70_gen(void);
void sub_0014FB70(void) { hp1_view_hud_fn(0x0014FB70u); hp1_view_hud(1); sub_0014FB70_gen(); hp1_view_hud(0); }

/* The 2D stream's flush (no arguments): each 2D element keeps its 4:3 shape. */
extern void sub_001655F0_gen(void);
void sub_001655F0(void)
{
    hp1_view_flush();
    sub_001655F0_gen();
}

/* A 2D rect (cdecl, 8 arguments): the movie frame (from 0x164413) and the loading screen's picture (from 0x147CB8)
 * are 4:3 pictures. */
extern void sub_00169FC0_gen(void);
void sub_00169FC0(void)
{
    int movie = MEM32(esp) == 0x00164418u || MEM32(esp) == 0x00147CBDu;
    hp1_view_rect_log(MEM32(esp), MEMF(esp + 4), MEMF(esp + 8), MEMF(esp + 12), MEMF(esp + 16));
    if (movie)
        hp1_view_movie(1);
    sub_00169FC0_gen();
    if (movie)
        hp1_view_movie(0);
}

/* Characters hidden for the render beyond 3000 (0x145380) and their stand-ins to 8000 (0x1456D0), both no arguments. */
extern void sub_00145380_gen(void);
void sub_00145380(void)
{
    float stock = hp1_detail_begin(0);
    sub_00145380_gen();
    hp1_detail_end(0, stock);
}

extern void sub_001456D0_gen(void);
void sub_001456D0(void)
{
    float stock = hp1_detail_begin(1);
    sub_001456D0_gen();
    hp1_detail_end(1, stock);
}

/* D3D GetDisplayFieldStatus (stdcall: D3DFIELD_STATUS*; +0 Field, +4 VBlankCount), called only by the XMV movie
 * library (0x1C44B9): its pictures are due by the vblank count (hp1_field_status). */
extern void sub_001934E0_gen(void);
void sub_001934E0(void)
{
    uint32_t status = MEM32(esp + 4);
    sub_001934E0_gen();
    hp1_field_status(status);
}
