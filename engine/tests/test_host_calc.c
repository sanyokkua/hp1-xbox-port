// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// The Mac host's pure parts (src/apple/host_calc.c): env values, percentiles, stutters, the busiest-threads pick.
#include "apple/host_calc.h"

#include <math.h>
#include <stdio.h>

static int fails;

#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);          \
            fails++;                                                     \
        }                                                                \
    } while (0)

static int near(double a, double b) { return fabs(a - b) < 1e-9; }

static void env_values(void)
{
    int w = 7, h = 9;
    CHECK(hc_flag(NULL, 1) == 1 && hc_flag("", 0) == 0);
    CHECK(hc_flag("0", 1) == 0 && hc_flag("1", 0) == 1 && hc_flag("yes", 0) == 1 && hc_flag("00", 1) == 0);

    CHECK(hc_number_in("75", 1, 600) == 75);
    CHECK(hc_number_in("600", 1, 600) == 600 && hc_number_in("1", 1, 600) == 1);
    CHECK(hc_number_in("0", 1, 600) == 0 && hc_number_in("601", 1, 600) == 0 && hc_number_in("-5", 1, 600) == 0);
    CHECK(hc_number_in("12s", 1, 600) == 0 && hc_number_in("", 1, 600) == 0 && hc_number_in(NULL, 1, 600) == 0);
    CHECK(hc_number_in("x", 1, 600) == 0 && hc_number_in("99999999999999999999", 1, 600) == 0);

    CHECK(hc_window_size("1280x720", &w, &h) == 1 && w == 1280 && h == 720);
    CHECK(hc_window_size("800X600", &w, &h) == 1 && w == 800 && h == 600);
    CHECK(hc_window_size("1024*768", &w, &h) == 1 && w == 1024 && h == 768);
    w = h = 5;
    CHECK(hc_window_size("1280", &w, &h) == 0 && w == 5 && h == 5);
    CHECK(hc_window_size("1280x", &w, &h) == 0 && hc_window_size("x720", &w, &h) == 0);
    CHECK(hc_window_size("0x720", &w, &h) == 0 && hc_window_size("1280x99999", &w, &h) == 0);
    CHECK(hc_window_size("1280x720junk", &w, &h) == 0 && hc_window_size(NULL, &w, &h) == 0 && w == 5);

    CHECK(near(hc_target_ms(NULL, NULL), 1000.0 / 60));
    CHECK(near(hc_target_ms("60", NULL), 1000.0 / 60));
    CHECK(near(hc_target_ms("30", NULL), 1000.0 / 30));
    CHECK(near(hc_target_ms(NULL, "24"), 1000.0 / 24));
    CHECK(near(hc_target_ms("30", "45"), 1000.0 / 30));      // a limit above the cap changes nothing
    CHECK(near(hc_target_ms(NULL, "120"), 1000.0 / 60));
    CHECK(near(hc_target_ms(NULL, "0"), 1000.0 / 60));        // 0 = off
}

static void percentiles(void)
{
    uint32_t one[] = { 42 };
    uint32_t ten[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
    uint32_t hundred[100];
    for (int i = 0; i < 100; i++)
        hundred[i] = (uint32_t)(i + 1);
    CHECK(hc_percentile(one, 0, 0.5) == 0);
    CHECK(hc_percentile(one, 1, 0.5) == 42 && hc_percentile(one, 1, 0.99) == 42 && hc_percentile(one, 1, 0.0) == 42);
    CHECK(hc_percentile(ten, 10, 0.50) == 5);    // rank ceil(5) = 5
    CHECK(hc_percentile(ten, 10, 0.95) == 10);   // rank ceil(9.5) = 10
    CHECK(hc_percentile(ten, 10, 0.91) == 10 && hc_percentile(ten, 10, 0.90) == 9);
    CHECK(hc_percentile(hundred, 100, 0.50) == 50);
    CHECK(hc_percentile(hundred, 100, 0.95) == 95);
    CHECK(hc_percentile(hundred, 100, 0.99) == 99);
    CHECK(hc_percentile(hundred, 100, 1.0) == 100);
}

static void frame_stats(void)
{
    HcFrameStats s;
    // 600 flips in 10 s at 60: 593 at 16.667 ms, 4 at 25 ms (not a stutter), 3 at 40 ms (stutters: > 33.33 ms)
    static uint32_t iv[600];
    for (int i = 0; i < 600; i++)
        iv[i] = 16667;
    iv[10] = iv[200] = iv[400] = iv[500] = 25000;
    iv[11] = iv[300] = iv[599] = 40000;
    hc_frame_stats(iv, 600, 10.0, 1000.0 / 60, &s);
    CHECK(s.frames == 600 && near(s.fps, 60.0));
    CHECK(near(s.p50, 16.667) && near(s.p95, 16.667));
    CHECK(near(s.p99, 25.0));           // rank 594 of 600: the 4 x 25 ms are ranks 594..597
    CHECK(near(s.max, 40.0));
    CHECK(s.stutters == 3);
    CHECK(iv[0] == 16667 && iv[599] == 40000);    // sorted in place

    // exactly 2 x target is not a stutter; one microsecond over is
    {
        uint32_t edge[] = { 33333, 33334, 66666, 66668 };
        hc_frame_stats(edge, 2, 1.0, 1000.0 / 60, &s);
        CHECK(s.stutters == 1);
        hc_frame_stats(edge + 2, 2, 1.0, 1000.0 / 30, &s);
        CHECK(s.stutters == 1 && near(s.fps, 2.0));
    }
    hc_frame_stats(iv, 0, 10.0, 1000.0 / 60, &s);
    CHECK(s.frames == 0 && s.fps == 0 && s.p50 == 0 && s.p99 == 0 && s.max == 0 && s.stutters == 0);
    hc_frame_stats(iv, 5, 0.0, 1000.0 / 60, &s);
    CHECK(s.fps == 0);
}

static void picture_shape(void)
{
    const double w169 = 16.0 / 9.0, w43 = 4.0 / 3.0;
    /* 4:3 is the Xbox's own shape; 16:9 (and the old "fit", and unset) the default */
    CHECK(near(hc_picture_aspect("4:3", 1728, 1117), w43));
    CHECK(near(hc_picture_aspect("fit", 1728, 1117), w169));
    CHECK(near(hc_picture_aspect(NULL, 1728, 1117), w169));
    CHECK(near(hc_picture_aspect("crop", 1728, 1117), w169));   /* the removed Fill: whole picture again */
    CHECK(near(hc_picture_aspect("junk", 1728, 1117), w169));
    /* Screen: the display's own shape (a 16:10 MacBook with its notch rows) */
    CHECK(near(hc_picture_aspect("screen", 1728, 1117), 1728.0 / 1117.0));
    CHECK(near(hc_picture_aspect("screen", 1920, 1200), 1.6));
    CHECK(near(hc_picture_aspect("screen", 1920, 1080), w169));
    /* limited to 4:3 .. 16:9: a wider screen gets 16:9 with bars, a narrower 4:3 */
    CHECK(near(hc_picture_aspect("screen", 3440, 1440), w169));
    CHECK(near(hc_picture_aspect("screen", 1024, 1280), w43));
    CHECK(near(hc_picture_aspect("screen", 0, 0), w169));      /* display unknown */
}

static void top(void)
{
    uint64_t v[] = { 5, 90, 0, 90, 30, 7, 100, 1 };
    int idx[8], n;
    n = hc_top(v, 8, 3, idx);
    CHECK(n == 3 && idx[0] == 6 && idx[1] == 1 && idx[2] == 3);
    n = hc_top(v, 8, 6, idx);
    CHECK(n == 6 && idx[3] == 4 && idx[4] == 5 && idx[5] == 0);
    n = hc_top(v, 2, 6, idx);
    CHECK(n == 2 && idx[0] == 1 && idx[1] == 0);
    n = hc_top(v, 0, 6, idx);
    CHECK(n == 0);
}

/* The hitch profiler: limits relative to the flip period, and two flips seen in one look are two intervals. */
static void hitch(void)
{
    uint64_t start, report, last, iv, ring[8] = { 0 };
    hc_hitch_limits(1000.0 / 60.0, &start, &report);
    CHECK(start == 25000 && report == 50000);
    hc_hitch_limits(1001.0 / 30.0, &start, &report);
    CHECK(start == 50050 && report == 100100);          /* 30 fps: a normal 33 ms frame is not sampled */
    hc_hitch_limits(0, &start, &report);
    CHECK(start == 25000 && report == 50000);
    ring[3] = 1000000;                                  /* flip index 3 (the 4th) at 1.000 s */
    ring[4] = 1080000;                                  /* a late one: 80 ms */
    ring[5] = 1081000;                                  /* and one right after, in the same look */
    last = ring[3];
    CHECK(hc_hitch_next(ring, 8, 4, 6, &last, &iv) == 5);
    CHECK(iv == 80000 && last == 1081000);              /* the 80 ms wait, not 81 ms joined over two flips */
    CHECK(hc_hitch_next(ring, 8, 6, 6, &last, &iv) == 0 && iv == 0 && last == 1081000);
    ring[6 % 8] = 1100000;
    CHECK(hc_hitch_next(ring, 8, 6, 7, &last, &iv) == 7 && iv == 19000);
    ring[9 % 8] = 1300000;                              /* the ring wraps */
    ring[7 % 8] = 1120000;
    CHECK(hc_hitch_next(ring, 8, 7, 10, &last, &iv) == 8 && iv == 20000 && last == 1300000);
}

int main(void)
{
    hitch();
    env_values();
    percentiles();
    frame_stats();
    top();
    picture_shape();
    if (fails)
        return 1;
    printf("host_calc: OK\n");
    return 0;
}
