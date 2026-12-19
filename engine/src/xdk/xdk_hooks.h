/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * xdk_hooks.h -- bodies for the XDK 5849 library functions every game of this repo must replace or wrap. The XDK code
 * is the same in each game; only its addresses differ (tools/sigmatch.py finds them). A game's hooks.c gives the
 * addresses (XdkAddrs) and calls these from its own `void sub_XXXXXXXX(void)`:
 *
 *   CRT memmove (cdecl)                       xdk_memmove_cdecl()
 *   D3D: wait for a fence (stdcall)           xdk_d3d_fence(&addrs, sub_X_gen)
 *   D3D: vblank handler (thiscall)            xdk_d3d_vblank(sub_X_gen)
 *   D3D: PGRAPH software method (thiscall)    xdk_d3d_pgraph(sub_X_gen)
 *   DirectSound: post a command to the DSP    xdk_dsound_dsp_post(sub_X_gen)
 *   AC'97 channel reset (thiscall)            xdk_ac97_reset(&addrs)
 *   D3D: load the video DAC's palette        xdk_d3d_dac_palette(sub_X_gen)
 */
#ifndef XDK_HOOKS_H
#define XDK_HOOKS_H

#include <stdint.h>

typedef struct {
    uint32_t d3d_device_ptr;    /* the global holding the D3D device: +0x2C fence written, +0x30 GPU semaphore */
    uint32_t ac97_nabm_table;   /* a channel's NABM block offset by its index */
    void (*ds_lock)(void);      /* DirectSound lock / unlock (thiscall on a frame word) */
    void (*ds_unlock)(void);
    void (*ac97_rearm)(void);   /* AC'97 channel re-arm (thiscall, 4 args) */
    uint32_t ac97_reset_va;     /* the reset function itself: its return addresses are this + offsets below */
    uint32_t ac97_ret_lock, ac97_ret_rearm, ac97_ret_unlock;   /* offsets of the three return addresses */
} XdkAddrs;

void xdk_memmove_cdecl(void);
void xdk_d3d_fence(const XdkAddrs *a, void (*gen)(void));
void xdk_d3d_vblank(void (*gen)(void));
void xdk_d3d_pgraph(void (*gen)(void));
void xdk_dsound_dsp_post(void (*gen)(void));
void xdk_ac97_reset(const XdkAddrs *a);
/* D3D's palette load (thiscall, one stdcall argument: red[256], green[256], blue[256]), called by SetGammaRamp at once
 * or from the vblank handler: it writes the video DAC's palette (PRMDIO 0x6813C8/C9), which the Xbox applies to every
 * pixel at scan-out. The ramp goes to the renderer (kernel/video_gamma.h), which applies it at present. */
void xdk_d3d_dac_palette(void (*gen)(void));

/* Step-lock seam (game_api.h's game_steplock_on() decides): called by xdk_d3d_vblank and on each Present. */
void game_steplock_vblank(void);
unsigned game_steplock_flip(unsigned asked_interval);

#endif
