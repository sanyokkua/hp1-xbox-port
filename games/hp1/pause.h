/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
#ifndef HP1_PAUSE_H
#define HP1_PAUSE_H
#include <stdint.h>
void hp1_pause_pad(uint32_t state);   /* after XInputGetState: presses Start for the settings menu's pause */
#endif
