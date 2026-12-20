/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * dpc_busy.h -- is a DPC queued or running, read without a lock.
 *
 * A DPC is queued while its Inserted byte is set and running while a counter is above zero. The drain moves it from
 * one to the other: dpc_busy_start() counts it running FIRST (a sequentially consistent increment) and only then
 * clears Inserted with a release store. The reader takes them in the opposite order -- Inserted with acquire, then
 * the counter -- so if it sees Inserted already clear it also sees the increment that came before: one of the two
 * is always seen and the DPC never looks idle between queued and running. (Read counter-then-Inserted, as before,
 * both could be missed.) The executor's clear-latch wait polls this in a loop, so it takes no lock. Pure. */
#ifndef DPC_BUSY_H
#define DPC_BUSY_H

#include <stdint.h>

static inline void dpc_busy_start(volatile uint8_t *inserted, volatile int32_t *running)
{
    __atomic_add_fetch(running, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(inserted, 0, __ATOMIC_RELEASE);
}

static inline void dpc_busy_end(volatile int32_t *running)
{
    __atomic_sub_fetch(running, 1, __ATOMIC_SEQ_CST);
}

static inline int dpc_busy_read(const volatile uint8_t *inserted, const volatile int32_t *running)
{
    if (__atomic_load_n(inserted, __ATOMIC_ACQUIRE))
        return 1;
    return __atomic_load_n(running, __ATOMIC_SEQ_CST) != 0;
}

#endif
