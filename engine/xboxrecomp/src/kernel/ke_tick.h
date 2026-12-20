/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * ke_tick.h -- publish KeTickCount without ever moving it back.
 *
 * Two host threads write the guest's KeTickCount: the NV2A ack pass and the 1 ms tick thread. Each samples
 * GetTickCount() and stores it; a thread preempted between the two stored an older value over a newer one, and the
 * guest saw its millisecond clock step back. The store is a compare-and-swap that only moves forward (modulo 2^32,
 * so the 49.7-day wrap still counts as forward). Pure. */
#ifndef KE_TICK_H
#define KE_TICK_H

#include <stdint.h>

static inline void ke_tick_publish(volatile uint32_t *slot, uint32_t now)
{
    uint32_t old = __atomic_load_n(slot, __ATOMIC_RELAXED);
    while ((int32_t)(now - old) > 0 &&
           !__atomic_compare_exchange_n(slot, &old, now, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        ;
}

#endif
