/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/* The no-window half of xbox_video. The kernel, the pushbuffer executor and the USB pad call these; the Metal
 * renderer owns the window and the movies are played by the title itself, so nothing is drawn or played here. */
#include <stdint.h>

int xbox_VideoPlayFile(const char *p) { (void)p; return -1; }
int xbox_VideoIsPlaying(void) { return 0; }
void xbox_FramebufferWindowSet(uint32_t fb_va, uint32_t pitch) { (void)fb_va; (void)pitch; }
void xbox_FramebufferWindowPresent(uint32_t fb_va, uint32_t pitch) { (void)fb_va; (void)pitch; }
void xbox_FramebufferWindowStart(void) {}
int xbox_FramebufferKeyDown(int vk) { (void)vk; return 0; }
