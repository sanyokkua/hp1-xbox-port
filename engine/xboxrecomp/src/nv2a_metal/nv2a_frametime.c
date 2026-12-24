/*
 * nv2a_frametime.c -- frame-time histograms (see nv2a_frametime.h).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * Four series: flip (flip to flip), gpu (the GPU time a frame added), ready (GPU end to GPU end) and shown
 * (presentedTime to presentedTime). Samples go into 0.1 ms bins up to 100 ms plus one overflow bin;
 * a percentile is the first bin whose running count passes n * q, given as the bin's middle
 * (the series' maximum for the overflow bin).
 */
#include "nv2a_frametime.h"
#include "mtl_util.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void nv2a_post_pace_error_take(double *mean_ms, double *max_ms);   /* nv2a_post.m */

enum { SERIES_FLIP, SERIES_GPU, SERIES_READY, SERIES_SHOWN, SERIES_COUNT };
#define BINS_PER_MS 10.0
#define BIN_COUNT 1001                     /* 1000 bins of 0.1 ms, then everything from 100 ms */

typedef struct {
    uint32_t bins[BIN_COUNT];
    uint32_t count, over_frame, over_25ms;     /* > 16.7 ms, > 25 ms */
    double worst;
} Series;

static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static Series s_series[SERIES_COUNT];
static double s_gpu_busy_until, s_prev_gpu_end, s_prev_shown;
static uint32_t s_never_shown;
static int s_skip_flip;

static void series_add(Series *sr, double ms)
{
    double slot = ms * BINS_PER_MS;
    int b = slot <= 0.0 ? 0 : slot >= BIN_COUNT - 1 ? BIN_COUNT - 1 : (int)slot;
    sr->bins[b]++;
    sr->count++;
    sr->over_frame += ms > 16.7;
    sr->over_25ms += ms > 25.0;
    if (ms > sr->worst)
        sr->worst = ms;
}

static double series_pct(const Series *sr, double q)
{
    double target = sr->count * q;
    uint32_t seen = 0;
    for (int b = 0; b < BIN_COUNT; b++) {
        seen += sr->bins[b];
        if (seen > target)
            return b == BIN_COUNT - 1 ? sr->worst : b / BINS_PER_MS + 0.05;
    }
    return 0.0;
}

void nv2a_ft_dump_written(void)
{
    pthread_mutex_lock(&s_mu);
    s_skip_flip = 1;
    pthread_mutex_unlock(&s_mu);
}

void nv2a_ft_flip(double ms)
{
    pthread_mutex_lock(&s_mu);
    if (s_skip_flip)
        s_skip_flip = 0;                   /* the dump's own wait is in this interval */
    else
        series_add(&s_series[SERIES_FLIP], ms);
    pthread_mutex_unlock(&s_mu);
}

double nv2a_ft_gpu_done(double gpu_start_s, double gpu_end_s)
{
    double ms;
    pthread_mutex_lock(&s_mu);
    ms = mu_gpu_busy_ms(&s_gpu_busy_until, gpu_start_s, gpu_end_s);
    series_add(&s_series[SERIES_GPU], ms);
    if (s_prev_gpu_end > 0.0)
        series_add(&s_series[SERIES_READY], (gpu_end_s - s_prev_gpu_end) * 1000.0);
    s_prev_gpu_end = gpu_end_s;
    pthread_mutex_unlock(&s_mu);
    return ms;
}

void nv2a_ft_presented(double presented_s)
{
    pthread_mutex_lock(&s_mu);
    if (presented_s <= 0.0) {
        s_never_shown++;
    } else {
        if (s_prev_shown > 0.0 && presented_s > s_prev_shown)
            series_add(&s_series[SERIES_SHOWN], (presented_s - s_prev_shown) * 1000.0);
        s_prev_shown = presented_s;
    }
    pthread_mutex_unlock(&s_mu);
}

void nv2a_ft_report(double window_s)
{
    const Series *fl = &s_series[SERIES_FLIP], *gp = &s_series[SERIES_GPU];
    const Series *rd = &s_series[SERIES_READY], *sh = &s_series[SERIES_SHOWN];

    pthread_mutex_lock(&s_mu);
    fprintf(stderr, "[ftime] flip: %u frames, p50 %.1f p99 %.1f max %.1f ms, missed vsync %u;"
            " gpu: p50 %.1f p99 %.1f max %.1f ms, over 16.7 ms %u;"
            " ready: p99 %.1f max %.1f ms, missed vsync %u\n",
            fl->count, series_pct(fl, 0.5), series_pct(fl, 0.99), fl->worst, fl->over_25ms,
            series_pct(gp, 0.5), series_pct(gp, 0.99), gp->worst, gp->over_frame,
            series_pct(rd, 0.99), rd->worst, rd->over_25ms);
    if (sh->count || s_never_shown) {
        uint32_t quick = 0;
        double err_mean, err_max;
        for (int b = 0; b < 140; b++)          /* under 14 ms */
            quick += sh->bins[b];
        nv2a_post_pace_error_take(&err_mean, &err_max);
        fprintf(stderr, "[present] %u shown (%.1f/s), p50 %.1f p99 %.1f max %.1f ms, held > 25 ms %u,"
                " under 14 ms %u, never shown %u; vblank phase error mean %.2f max %.2f ms\n",
                sh->count, sh->count / window_s, series_pct(sh, 0.5), series_pct(sh, 0.99), sh->worst,
                sh->over_25ms, quick, s_never_shown, err_mean, err_max);
    }
    memset(s_series, 0, sizeof s_series);
    s_never_shown = 0;
    pthread_mutex_unlock(&s_mu);
}
