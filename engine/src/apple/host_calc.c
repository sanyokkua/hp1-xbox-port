// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// host_calc.c: see host_calc.h.
#include "host_calc.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

int hc_flag(const char *value, int dflt)
{
    if (!value || !*value)
        return dflt;
    return value[0] != '0';
}

long hc_number_in(const char *value, long lo, long hi)
{
    char *end;
    long v;
    if (!value || !*value)
        return 0;
    errno = 0;
    v = strtol(value, &end, 10);
    if (errno || end == value || *end || v < lo || v > hi)
        return 0;
    return v;
}

int hc_window_size(const char *value, int *w, int *h)
{
    char *end;
    long a, b;
    if (!value || !*value)
        return 0;
    a = strtol(value, &end, 10);
    if (end == value || (*end != 'x' && *end != 'X' && *end != '*'))
        return 0;
    value = end + 1;
    b = strtol(value, &end, 10);
    if (end == value || *end || a < 1 || a > 16384 || b < 1 || b > 16384)
        return 0;
    *w = (int)a;
    *h = (int)b;
    return 1;
}

double hc_target_ms(const char *fps_cap, const char *fps_limit)
{
    double fps = hc_number_in(fps_cap, 30, 30) ? 30.0 : 60.0;
    long limit = hc_number_in(fps_limit, 1, 1000);
    if (limit && limit < fps)
        fps = (double)limit;
    return 1000.0 / fps;
}

double hc_picture_aspect(const char *screen, int disp_w, int disp_h)
{
    const double narrowest = 4.0 / 3.0, widest = 16.0 / 9.0;
    double a;
    if (screen && !strcmp(screen, "4:3"))
        return narrowest;
    if (!screen || strcmp(screen, "screen") || disp_w < 1 || disp_h < 1)
        return widest;
    a = (double)disp_w / disp_h;
    return a < narrowest ? narrowest : a > widest ? widest : a;
}

uint32_t hc_percentile(const uint32_t *sorted, unsigned n, double q)
{
    double rank;
    unsigned i;
    if (!n)
        return 0;
    rank = ceil(q * (double)n);
    i = rank < 1.0 ? 0 : (unsigned)rank - 1;
    return sorted[i < n ? i : n - 1];
}

static int by_value(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

void hc_frame_stats(uint32_t *us, unsigned n, double window_s, double target_ms, HcFrameStats *out)
{
    double limit_us = 2.0 * target_ms * 1000.0;
    out->frames = n;
    out->fps = window_s > 0 ? n / window_s : 0.0;
    out->stutters = 0;
    for (unsigned i = 0; i < n; i++)
        if (us[i] > limit_us)
            out->stutters++;
    qsort(us, n, sizeof *us, by_value);
    out->p50 = hc_percentile(us, n, 0.50) / 1000.0;
    out->p95 = hc_percentile(us, n, 0.95) / 1000.0;
    out->p99 = hc_percentile(us, n, 0.99) / 1000.0;
    out->max = n ? us[n - 1] / 1000.0 : 0.0;
}

int hc_top(const uint64_t *values, int n, int k, int *out)
{
    int count = 0;
    if (k > n)
        k = n;
    // Insertion into a short sorted list: k is small (6) and n a few dozen threads.
    for (int i = 0; i < n; i++) {
        int at = count;
        while (at > 0 && values[out[at - 1]] < values[i])
            at--;
        if (at >= k)
            continue;
        for (int j = (count < k ? count : k - 1); j > at; j--)
            out[j] = out[j - 1];
        out[at] = i;
        if (count < k)
            count++;
    }
    return count;
}

void hc_hitch_limits(double target_ms, uint64_t *start_us, uint64_t *report_us)
{
    double us = (target_ms > 0 ? target_ms : 1000.0 / 60.0) * 1000.0;
    *start_us = (uint64_t)(us * 1.5 + 0.5);
    *report_us = (uint64_t)(us * 3.0 + 0.5);
}

uint64_t hc_hitch_next(const uint64_t *ring, unsigned ring_n, uint64_t seen, uint64_t written, uint64_t *last_us,
                       uint64_t *iv_us)
{
    uint64_t first;
    *iv_us = 0;
    if (written <= seen || !ring_n)
        return 0;
    first = ring[seen % ring_n];
    *iv_us = first > *last_us ? first - *last_us : 0;
    *last_us = ring[(written - 1) % ring_n];
    return seen + 1;
}
