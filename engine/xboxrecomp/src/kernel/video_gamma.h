/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * video_gamma.h -- the title's scan-out gamma ramp. On the Xbox, D3DDevice_SetGammaRamp loads the video DAC's palette
 * and every pixel sent to the TV goes through it (after the picture is drawn, so screenshots of the frame buffer do not
 * show it). The XDK hook stores the ramp here; the renderer applies it when it presents. Identity until a title sets
 * one. Any thread may set it; the renderer reads it at present. */
#ifndef VIDEO_GAMMA_H
#define VIDEO_GAMMA_H
#include <stdint.h>

/* rgb: red[256], green[256], blue[256] as in D3DGAMMARAMP; NULL = identity. Bumps the generation. */
void video_gamma_set(const uint8_t *rgb);
/* Copies the ramp to out[768]; returns the generation it belongs to (0 until the first set). */
uint32_t video_gamma_get(uint8_t *out);
uint32_t video_gamma_gen(void);
int video_gamma_is_identity(const uint8_t *rgb);
#endif
