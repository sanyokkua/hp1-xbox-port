/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * devtools.h -- research switches (devtools.c lists them). */
#ifndef HP1_DEVTOOLS_H
#define HP1_DEVTOOLS_H
#include <stdint.h>
void hp1_start_level_tick(void);        /* the game tick's entry: HP1_START_LEVEL */
void hp1_script_trace(uint32_t ctx);    /* after a level script ran: HP1_SCRIPT_TRACE */
void hp1_devtools_frame(void);          /* once a loop pass: HP1_PEEK, HP1_MEMSNAP */
#endif
