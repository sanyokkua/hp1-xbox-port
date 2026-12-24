/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
#ifndef RECOMP_BOOT_H
#define RECOMP_BOOT_H

/* Load <game_dir()>/default.xbe, bring up memory, APU, USB, renderer and kernel, call game_init (the game's own
 * setup: options, host helpers; may be NULL) before the kernel bridge, then run the lifted entry point. banner goes to
 * the log. Returns 0 when the guest returns, 1 on a boot failure (after a message box). */
int recomp_boot(const char *banner, void (*game_init)(void));

/* The window of a failure at start, with only the text; the caller logs. RECOMP_NO_DIALOG=1: none, a scripted run waits
 * on no window. Any thread. */
void recomp_error_box(const char *msg);

#endif
