/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * devtools.h -- research switches (devtools.c lists them). */
#ifndef HP1_DEVTOOLS_H
#define HP1_DEVTOOLS_H
#include <stdint.h>
void hp1_start_level_tick(void);        /* the game tick's entry: HP1_START_LEVEL */
void hp1_script_trace(uint32_t ctx);    /* after a level script ran: HP1_SCRIPT_TRACE */
void hp1_devtools_frame(void);
void hp1_cut_trace_watch(uint32_t running);            /* HP1_CUT_TRACE: the cut frame's watch result */
void hp1_cut_trace_line(uint32_t stream, uint32_t st);  /* its speech line check (0x164C10's answer) */
void hp1_cut_trace_next(uint32_t ret);
int hp1_ff_repeat_now(void);   /* Skip Cutscenes: another game tick this call? (hp1_ff_repeat, HP1_FF_OLD_UNTIL) */
void hp1_eng_trace(uint32_t ret);                       /* HP1_ENG_TRACE=<t0>:<t1>: draws of 0x1597A0 */                  /* the next shot (0xD42F0) */          /* once a loop pass: HP1_PEEK, HP1_MEMSNAP */
#endif
