// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// host_calc.h: the Mac host's pure parts (no SDL, no AppKit, no globals), so they can be unit tested:
// environment value parsing, the frame-time statistics of the [perf] frames line, and the busiest-threads pick.
#ifndef HOST_CALC_H
#define HOST_CALC_H

#include <stdint.h>

// ---- environment values ----

// A switch: unset or empty -> dflt; otherwise on unless it starts with '0' (the renderer reads its switches the same way).
int hc_flag(const char *value, int dflt);

// A whole decimal number in [lo, hi] with nothing after it; anything else (unset, junk, out of range) -> 0.
long hc_number_in(const char *value, long lo, long hi);

// "WxH" (or "W*H"), each 1..16384. 1 and *w, *h set when well formed; 0 and both untouched otherwise.
int hc_window_size(const char *value, int *w, int *h);

// The flip interval the game aims at, in ms: 60 fps, or 30 with RECOMP_FPS_CAP=30; a host limit (RECOMP_FPS_LIMIT,
// 1..1000) below that rate wins.
double hc_target_ms(const char *fps_cap, const char *fps_limit);

// The picture's shape (width / height) for the Picture row (RECOMP_SCREEN): "4:3" the Xbox's own, "screen" the
// display's (disp_w x disp_h), limited to 4:3 .. 16:9; anything else (unset, "fit", the old "crop") 16:9.
double hc_picture_aspect(const char *screen, int disp_w, int disp_h);

// ---- frame times ----

typedef struct {
    unsigned frames;              // intervals in the window
    double fps;                   // frames / window seconds
    double p50, p95, p99, max;    // ms
    unsigned stutters;            // intervals longer than 2 x target
} HcFrameStats;

// Nearest-rank percentile of n sorted values: the value at rank ceil(q * n) (1-based). n == 0 -> 0.
uint32_t hc_percentile(const uint32_t *sorted, unsigned n, double q);

// Statistics of n flip intervals in microseconds over window_s seconds. Sorts us[] in place.
void hc_frame_stats(uint32_t *us, unsigned n, double window_s, double target_ms, HcFrameStats *out);

// ---- the hitch profiler (RECOMP_HITCH_PROF) ----

// Its limits for a flip period of target_ms (60 fps when 0 or less): it samples the threads while no flip has come
// for 1.5 periods and keeps a hitch of 3 periods or more: 25 and 50 ms at 60 fps, 50 and 100 ms at 30 fps (fixed 25 and
// 50 ms sampled every frame at 30 fps).
void hc_hitch_limits(double target_ms, uint64_t *start_us, uint64_t *report_us);

// The flips written since the profiler last looked (seen of them before, written now, stamps by flip index in
// ring[k % ring_n], the last seen flip's stamp *last_us): the stacks it took belong to the wait for the FIRST new
// flip, so that one's interval goes to *iv_us and its number (1-based) is returned; *last_us becomes the newest
// flip's stamp. Two flips in one look used to be one hitch from the older stamp to the newer. 0 when nothing is new.
uint64_t hc_hitch_next(const uint64_t *ring, unsigned ring_n, uint64_t seen, uint64_t written, uint64_t *last_us,
                       uint64_t *iv_us);

// ---- threads ----

// Indices of the k largest values (largest first; ties keep the lower index first), k <= n. Returns how many.
int hc_top(const uint64_t *values, int n, int k, int *out);

#endif
