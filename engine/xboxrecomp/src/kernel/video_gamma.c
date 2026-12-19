/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * video_gamma.c -- the title's scan-out gamma ramp (video_gamma.h). */
#include "video_gamma.h"
#include <pthread.h>
#include <string.h>

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t s_ramp[768];
static int s_set;                       /* 0: identity (never set, or set to NULL) */
static volatile uint32_t s_gen;

static void identity(uint8_t *out)
{
    for (int i = 0; i < 768; i++)
        out[i] = (uint8_t)(i & 0xFF);
}

void video_gamma_set(const uint8_t *rgb)
{
    pthread_mutex_lock(&s_lock);
    s_set = rgb != NULL;
    if (rgb)
        memcpy(s_ramp, rgb, sizeof s_ramp);
    s_gen++;
    pthread_mutex_unlock(&s_lock);
}

uint32_t video_gamma_get(uint8_t *out)
{
    uint32_t g;
    pthread_mutex_lock(&s_lock);
    if (s_set)
        memcpy(out, s_ramp, sizeof s_ramp);
    else
        identity(out);
    g = s_gen;
    pthread_mutex_unlock(&s_lock);
    return g;
}

uint32_t video_gamma_gen(void)
{
    return s_gen;
}

int video_gamma_is_identity(const uint8_t *rgb)
{
    for (int i = 0; i < 768; i++)
        if (rgb[i] != (uint8_t)(i & 0xFF))
            return 0;
    return 1;
}
