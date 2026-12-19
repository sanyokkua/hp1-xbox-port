/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * diag_logic.h -- the pure parts of diag.c (engine/tests/test_diag_logic.c): which hit of a site is reported, and
 * the table that counts hits per site.
 *
 * A site is a pair of guest addresses: (instruction, 0) for an untranslated instruction, (target, return address) for
 * an indirect call that failed. Each site is reported at its 1st, 10th, 100th ... hit, so a site that is hit later in
 * the run is never hidden behind the sites that were hit first, and a site in a loop costs a few lines. */
#ifndef DIAG_LOGIC_H
#define DIAG_LOGIC_H

#include <stdint.h>

/* 1, 10, 100, 1000 ... */
static inline int diag_report_hit(uint64_t n)
{
    if (n == 0)
        return 0;
    while (n % 10 == 0)
        n /= 10;
    return n == 1;
}

typedef struct {
    uint32_t a, b;
    uint64_t hits;
    int taken;           /* 0: a free slot */
} DiagSite;

/* The slot of (a, b) in a table of `cap` entries (a power of two), added when new; NULL when the table is full. */
static inline DiagSite *diag_site(DiagSite *t, unsigned cap, unsigned *used, uint32_t a, uint32_t b)
{
    uint32_t x = a ^ (b * 0x9E3779B1u);                 /* every bit counts (murmur3's finaliser) */
    unsigned i;

    x ^= x >> 16;
    x *= 0x85EBCA6Bu;
    x ^= x >> 13;
    x *= 0xC2B2AE35u;
    x ^= x >> 16;
    i = x & (cap - 1);
    unsigned n;

    for (n = 0; n < cap; n++, i = (i + 1) & (cap - 1)) {
        if (t[i].taken && t[i].a == a && t[i].b == b)
            return &t[i];
        if (!t[i].taken) {
            if (*used + 1 >= cap)          /* keep one slot free so a search always ends */
                return NULL;
            t[i].a = a;
            t[i].b = b;
            t[i].hits = 0;
            t[i].taken = 1;
            (*used)++;
            return &t[i];
        }
    }
    return NULL;
}

#endif
