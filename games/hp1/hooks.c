/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * hooks.c -- Harry Potter and the Sorcerer's Stone's overrides of lifted functions. engine/tools/regen.sh passes this
 * file to the lifter: a `void sub_XXXXXXXX(void)` here replaces the lifted function, `extern void
 * sub_XXXXXXXX_gen(void);` keeps the lifted body under that name so a wrapper can call it. */
#define RECOMP_GENERATED_CODE 1   /* the register names (eax, esp, ...) */
#include "recomp_funcs.h"
#include "xdk/xdk_hooks.h"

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

/* Guest addresses the game's own C code answers for indirect calls (none). */
recomp_func_t recomp_lookup_manual(uint32_t va)
{
    (void)va;
    return (recomp_func_t)0;
}
