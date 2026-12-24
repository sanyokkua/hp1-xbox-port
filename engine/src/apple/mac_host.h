// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// mac_host.h: what the files of the Mac host give each other.
//
//   mac_main.c      main(): boot order, the game thread, the event loop, full screen, the Metal layer, the quit path
//   mac_perf.m      RECOMP_FPS_LOG=1 [perf] lines (threads, thermal, APU, audio, frame times), RECOMP_FRAME_CSV
//   host_calc.c     the pure parts (env values, percentiles, stutters), unit tested
//   apple_window.m  the full-panel window, activation, pads in the background
//   apple_menu.m    the Settings... menu item (apple_menu.h: apple_set_fullscreen, apple_is_fullscreen)
//   apple_player.c  the player folder, the log file, the game files check
#ifndef MAC_HOST_H
#define MAC_HOST_H

// apple_player.c
void apple_player_setup(void);
int apple_player_has_game(void);

// apple_window.m
void apple_pads_background(void);
void apple_no_app_nap(void);
void apple_window_full_panel(void *nswindow);
int apple_window_notch_on(void);
void apple_window_restore(void *nswindow);
void apple_window_resize(void *nswindow, int width_pt, int height_pt);
int apple_display_native_pixels(void *nswindow, int *width, int *height);
/* Hides the mouse pointer now, until the mouse moves (0), or lets it show (1). Main thread. */
void apple_cursor_show(int shown);

// mac_perf.m (main thread unless said otherwise)
// Reads RECOMP_FPS_LOG, RECOMP_FRAME_CSV and the frame target (RECOMP_FPS_CAP, RECOMP_FPS_LIMIT): after the settings load.
// Returns 1 when flips must be timed (then the renderer's overlay hook is mac_perf_flip).
int mac_perf_init(void);
void mac_perf_start(void);                                // the "perf" thread, when init returned 1 or the log is on
void mac_perf_flip(void *command_buffer, void *texture);  // render thread: time the flip, then draw the overlay
void mac_perf_quit(void);                                 // quit: the last CSV lines out

// src/overlay (C++ with C linkage)
void game_pad_setup(void);
void game_settings_flush(void);

#endif
