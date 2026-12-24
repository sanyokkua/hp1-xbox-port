/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/* xapi_devices.h: a title that ignores XGetDevices's result still hears of a pad that was there before the call.
 * The three library functions below do to the device type's words what XDK 5849's do (read from its code).
 * Plain C; exit code 0 = pass. */
#include "xdk/xapi_devices.h"

#include <stdio.h>

static int failures;
#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

/* The USB driver, when a device's enumeration ends or the device goes. */
static void driver_change(uint32_t *t, uint32_t bit, int present)
{
    t[XAPI_DEV_CHANGED] |= bit;
    if (present) t[XAPI_DEV_CURRENT] |= bit;
    else         t[XAPI_DEV_CURRENT] &= ~bit;
}

static uint32_t get_devices(uint32_t *t)
{
    t[XAPI_DEV_CHANGED] = 0;
    return t[XAPI_DEV_REPORTED] = t[XAPI_DEV_CURRENT];
}

static int get_changes(uint32_t *t, uint32_t *in, uint32_t *out)
{
    uint32_t cur = t[XAPI_DEV_CURRENT], rep = t[XAPI_DEV_REPORTED], both = t[XAPI_DEV_CHANGED] & rep & cur;
    *in = *out = 0;
    if (!t[XAPI_DEV_CHANGED])
        return 0;
    *in  = (cur & ~rep) | both;
    *out = (rep & ~cur) | both;
    t[XAPI_DEV_CHANGED] = 0;
    t[XAPI_DEV_REPORTED] = cur;
    return (*in | *out) != 0;
}

/* The title's start: XGetDevices with its result thrown away, wrapped as the hook does. */
static void title_get_devices(uint32_t *t)
{
    xapi_devices_report_again(t, get_devices(t));
}

int main(void)
{
    const uint32_t pad = 1u << 2, pad2 = 1u << 3;
    uint32_t in, out;

    {   /* The pad is enumerated before XGetDevices: the next XGetDeviceChanges reports it, once. */
        uint32_t t[3] = { 0, 0, 0 };
        driver_change(t, pad, 1);
        title_get_devices(t);
        CHECK(get_changes(t, &in, &out) && in == pad && out == 0);
        CHECK(!get_changes(t, &in, &out) && in == 0 && out == 0);
    }
    {   /* Enumerated after it, the usual order: nothing is different. */
        uint32_t t[3] = { 0, 0, 0 };
        title_get_devices(t);
        CHECK(t[0] == 0 && t[1] == 0 && t[2] == 0);
        CHECK(!get_changes(t, &in, &out));
        driver_change(t, pad, 1);
        CHECK(get_changes(t, &in, &out) && in == pad && out == 0);
    }
    {   /* Gone again before the title asks: it never knew of the pad, so nothing is reported. */
        uint32_t t[3] = { 0, 0, 0 };
        driver_change(t, pad, 1);
        title_get_devices(t);
        driver_change(t, pad, 0);
        CHECK(!get_changes(t, &in, &out) && in == 0 && out == 0);
    }
    {   /* A second pad arrives in between: both, as insertions only. */
        uint32_t t[3] = { 0, 0, 0 };
        driver_change(t, pad, 1);
        title_get_devices(t);
        driver_change(t, pad2, 1);
        CHECK(get_changes(t, &in, &out) && in == (pad | pad2) && out == 0);
    }
    {   /* No pad at the call, and one arrives before the hook's own update: its pending change is kept. */
        uint32_t t[3] = { 0, 0, 0 }, devices = get_devices(t);
        driver_change(t, pad, 1);
        xapi_devices_report_again(t, devices);
        CHECK(get_changes(t, &in, &out) && in == pad && out == 0);
    }
    if (!failures)
        printf("xapi_devices: ok\n");
    return failures != 0;
}
