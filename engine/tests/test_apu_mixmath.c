/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
/* The APU mix's limiter and interpolator (apu_mixmath.h).
 *
 * The limiter must leave every sample below its knee exactly as it is (the old full-range tanh took 0.7 dB off a
 * half-scale sample and bent all loud sound), stay continuous and rising, and never pass its ceiling.
 * The interpolator must pass through the samples, reproduce straight lines, and track a pitched-up sound more
 * closely than linear interpolation (the rasp that moves with an engine's revs). */
#include "apu_mixmath.h"

#include <math.h>
#include <stdio.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void limiter(void)
{
    const float knee = 0.5f, ceil = 1.0f;
    float prev = -INFINITY;
    for (float x = -4.0f; x <= 4.0f; x += 0.001f) {
        float y = apu_soft_limit(x, knee, ceil);
        if (fabsf(x) <= knee) CHECK(y == x);
        CHECK(fabsf(y) <= ceil);
        CHECK(y >= prev);                                   /* rising */
        CHECK(fabsf(y - prev) < 0.0011f || prev == -INFINITY); /* continuous, slope <= 1 */
        CHECK((y < 0) == (x < 0) || y == 0);
        prev = y;
    }
    CHECK(apu_soft_limit(NAN, knee, ceil) == 0.0f);
    for (float x = 0; x < 3e5f; x += 7.0f)                    /* the output stage's knee and ceiling */
        CHECK(apu_soft_limit(x, 0.8f * 32767.0f, 32767.0f) <= 32767.0f);
    CHECK(apu_soft_limit(2.0f, 1.0f, 1.0f) == 1.0f);          /* no room: hard clamp */
    CHECK(apu_soft_limit(-2.0f, 1.0f, 1.0f) == -1.0f);
}

/* Upsamples a sine at 22,050 Hz played 1.8x faster to 48 kHz; returns the RMS error against the true sine. */
static double resample_err(double tone, int cubic)
{
    const double in_rate = 22050.0, step = 1.8 * in_rate / 48000.0;
    double err = 0.0;
    int n = 0;
    for (double pos = 2.0; pos < 4000.0; pos += step, n++) {
        int i = (int)pos;
        float t = (float)(pos - i);
        float p[4];
        for (int k = 0; k < 4; k++) p[k] = (float)sin(2 * M_PI * tone * (i - 1 + k) / in_rate);
        float y = cubic ? apu_hermite4(p[0], p[1], p[2], p[3], t) : p[1] + (p[2] - p[1]) * t;
        double e = y - sin(2 * M_PI * tone * pos / in_rate);
        err += e * e;
    }
    return sqrt(err / n);
}

static void hermite(void)
{
    CHECK(apu_hermite4(3, 5, -2, 7, 0.0f) == 5.0f);
    CHECK(fabsf(apu_hermite4(3, 5, -2, 7, 1.0f) - -2.0f) < 1e-6f);
    for (float t = 0; t <= 1.0f; t += 0.125f)                 /* a straight line stays straight */
        CHECK(fabsf(apu_hermite4(1, 2, 3, 4, t) - (2 + t)) < 1e-6f);
    for (double tone = 1000; tone <= 6000; tone += 1000) {
        double lin = resample_err(tone, 0), cub = resample_err(tone, 1);
        if (!(cub < lin * 0.5)) fprintf(stderr, "tone %.0f Hz: linear %.4f, cubic %.4f\n", tone, lin, cub);
        CHECK(cub < lin * 0.5);
    }
}

int main(void)
{
    limiter();
    hermite();
    if (fails) { fprintf(stderr, "%d failed\n", fails); return 1; }
    puts("apu_mixmath: ok");
    return 0;
}
