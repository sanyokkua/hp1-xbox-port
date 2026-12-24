/*
 * test_nv2a_flip_fence.c -- the executor tells the back end which fence each flip's Swap wrote (nv2a_pb_swap_fence),
 * also where D3D sends the flip's FLIP_STALL only later, after the next frame's first fences.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#include "kernel/nv2a_backend.h"

#include <stdio.h>

/* Provided by a generated title; this test has none and calls no guest function. */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return 0; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return 0; }

void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);

enum { RELEASE = 0x1D70, INCREMENT_WRITE = 0x012C, STALL = 0x0130 };

static uint32_t g_seen[8];
static int g_flips, g_failed;
#define CHECK(c) do { if (!(c)) { g_failed++; printf("FAIL %d: %s\n", __LINE__, #c); } } while (0)

static void on_flip(void) { if (g_flips < 8) g_seen[g_flips++] = nv2a_pb_swap_fence(); }
static void m(uint32_t method, uint32_t param) { nv2a_pb_exec_method(0, method, param); }

int main(void)
{
    static const Nv2aBackend be = { .flip = on_flip };
    nv2a_backend_register(&be);
    /* a Swap: fence, flip, fence */
    m(RELEASE, 10), m(INCREMENT_WRITE, 0), m(STALL, 0), m(RELEASE, 12);
    CHECK(g_flips == 1 && g_seen[0] == 10);
    /* the stall held back until the next frame sets its render target: still this Swap's fence */
    m(RELEASE, 14), m(INCREMENT_WRITE, 0), m(RELEASE, 16), m(RELEASE, 18), m(STALL, 0);
    CHECK(g_flips == 2 && g_seen[1] == 14);
    printf("nv2a_flip_fence: %d failed\n", g_failed);
    return g_failed != 0;
}
