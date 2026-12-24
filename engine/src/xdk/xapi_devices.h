/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * xapi_devices.h -- XAPI's record of one device type (three words, a bit per port), for a title that ignores what
 * XGetDevices returns.
 *
 * XGetDevices returns the devices present and marks them as reported, so XGetDeviceChanges never names them again. A
 * title that drops the result opens a pad only if the pad's enumeration (about 130 ms after XInitDevices) ends after
 * the call. A slow start of the host's renderer in between (a cold shader cache, as on a first launch) turns the order
 * round, and the title has no pad for the session. The hook gives such devices back as not yet reported: the next
 * XGetDeviceChanges has them as insertions. With no device present at the call it changes nothing. */
#ifndef XAPI_DEVICES_H
#define XAPI_DEVICES_H

#include <stdint.h>

/* The device type's words: present now; changed since the last report; present at the last report. */
enum { XAPI_DEV_CURRENT, XAPI_DEV_CHANGED, XAPI_DEV_REPORTED };

/* After XGetDevices on `type` returned `devices`. The caller holds the guest lock, so no driver code runs beside it. */
static inline void xapi_devices_report_again(uint32_t *type, uint32_t devices)
{
    type[XAPI_DEV_REPORTED] &= ~devices;
    type[XAPI_DEV_CHANGED] |= devices;
}

#endif
