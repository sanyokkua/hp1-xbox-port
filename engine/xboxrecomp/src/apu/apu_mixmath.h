/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
/* Small sample-math helpers of the APU mix, kept pure so tests can reach them.
 *
 * apu_soft_limit: exactly linear up to `knee`, then bends smoothly (tanh, matching slope 1 at the knee) towards
 * `ceiling`, which it never reaches. A plain tanh over the whole range (the old stages) already takes 0.7 dB off a
 * half-scale sample and squashes every loud sound, which adds harmonics and makes it sound harsh and loud.
 *
 * apu_hermite4: 4-point, 3rd-order Hermite (Catmull-Rom) between p1 (t = 0) and p2 (t = 1). It passes through the
 * samples and reproduces straight lines exactly, like linear interpolation, but leaves far weaker mirror images of a
 * low-rate sample's top octave when it is pitched up and played at 48 kHz. */
#ifndef APU_MIXMATH_H
#define APU_MIXMATH_H

#include <math.h>

static inline float apu_soft_limit(float x, float knee, float ceiling)
{
    float a = fabsf(x), room = ceiling - knee;
    if (x != x)
        return 0.0f;                        /* NaN: silence, never an undefined int conversion */
    if (room <= 0.0f)
        return x < -ceiling ? -ceiling : x > ceiling ? ceiling : x;
    if (a <= knee)
        return x;
    a = knee + room * tanhf((a - knee) / room);
    return x < 0.0f ? -a : a;
}

static inline float apu_hermite4(float p0, float p1, float p2, float p3, float t)
{
    float c1 = 0.5f * (p2 - p0);
    float c2 = p0 - 2.5f * p1 + 2.0f * p2 - 0.5f * p3;
    float c3 = 0.5f * (p3 - p0) + 1.5f * (p1 - p2);
    return ((c3 * t + c2) * t + c1) * t + p1;
}

#endif
