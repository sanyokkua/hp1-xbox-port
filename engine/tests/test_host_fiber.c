/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * test_host_fiber.c -- host_fiber: a new fiber starts in its entry on its own stack, switches resume where they left,
 * a forgotten key starts fresh, deep C frames (lifted code) stay alive on a fiber's stack while it is switched away,
 * and threads that end after using a fiber leave no slot taken. */
#include <stdio.h>
#include <string.h>

#include "xdk/host_fiber.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

enum { MAIN = 0x1000, WORKER = 0x2000 };
static char trace[64];
static int starts;
static uint32_t home = MAIN;   /* the fiber the worker switches back to */

static void put(char c) { size_t n = strlen(trace); trace[n] = c; trace[n + 1] = 0; }

/* n frames of 1 KB, all alive across the switch at the bottom; how many bytes came back changed. */
static __attribute__((noinline)) unsigned deep(unsigned n)
{
    volatile unsigned char pad[1024];
    unsigned bad = 0;
    for (unsigned i = 0; i < sizeof pad; i++)
        pad[i] = (unsigned char)(n + i);
    if (n)
        bad = deep(n - 1);
    else
        host_fiber_switch(WORKER, home, NULL, 0);
    for (unsigned i = 0; i < sizeof pad; i++)
        bad += pad[i] != (unsigned char)(n + i);
    return bad;
}

static void worker(uint32_t arg)
{
    starts++;
    for (;;) {
        put((char)arg);
        CHECK(deep(2000) == 0);   /* about 2 MB of frames */
        put('r');
    }
}

int main(void)
{
    put('m');
    CHECK(host_fiber_switch(MAIN, WORKER, worker, 'w') == 0);
    put('m');
    CHECK(host_fiber_switch(MAIN, WORKER, worker, 'x') == 0);   /* resumes: arg of a known fiber is not used again */
    put('m');
    CHECK(strcmp(trace, "mwmrwm") == 0);
    CHECK(starts == 1);
    CHECK(host_fiber_count() == 1);                             /* the worker: this thread runs, so it holds no slot */

    host_fiber_forget(WORKER);
    CHECK(host_fiber_count() == 0);
    trace[0] = 0;
    CHECK(host_fiber_switch(MAIN, WORKER, worker, 'n') == 0);   /* the same address is a new fiber now */
    CHECK(strcmp(trace, "n") == 0);
    CHECK(starts == 2);

    CHECK(host_fiber_switch(MAIN, MAIN, worker, 0) == 0);       /* to itself: nothing happens */
    for (uint32_t t = 0; t < 200; t++) {                        /* more threads than slots, each with its own key */
        home = 0x10000 + t;
        trace[0] = 0;
        CHECK(host_fiber_switch(home, WORKER, worker, 0) == 0);
    }
    CHECK(host_fiber_count() == 1);
    host_fiber_forget(0x9999);                                  /* unknown: ignored */

    if (fails)
        return 1;
    printf("host_fiber: all passed\n");
    return 0;
}
