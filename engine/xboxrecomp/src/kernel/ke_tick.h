/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * ke_tick.h -- publish KeTickCount without ever moving it back.
 *
 * Two host threads write the guest's KeTickCount: the NV2A ack pass and the 1 ms tick thread. Each samples
 * GetTickCount() and stores it; a thread preempted between the two stored an older value over a newer one, and the
 * guest saw its millisecond clock step back.
 *
 * A first fix compared the sample with the slot itself (forward modulo 2^32, a sample up to a minute behind refused,
 * a zero slot taking anything): a sample held up for more than a minute still went back, and so did one from before
 * the wrap once the slot had published exactly 0 (read as "never written"). Now the state is kept beside the slot:
 * a "written" flag and the published count extended to 64 bits. A sample moves it only by a positive step, taken
 * modulo 2^32 from the last published value (so the 49.7-day wrap is forward, and 0 is a value like any other); a
 * sample at or behind it, of any age up to 2^31 ms, is refused. The check and the store happen under a small spin
 * lock, so two writers cannot store out of order. Pure. */
#ifndef KE_TICK_H
#define KE_TICK_H

#include <stdint.h>

typedef struct KeTick {
    uint32_t lock;        /* spin lock over the rest and the slot's store */
    uint32_t written;     /* a sample has been published */
    uint64_t last;        /* the published count, past the 2^32 ms wraps */
} KeTick;

extern KeTick g_ke_tick;  /* the guest's KeTickCount (xbox_memory_layout.c) */

static inline void ke_tick_publish(KeTick *k, volatile uint32_t *slot, uint32_t now)
{
    while (__atomic_exchange_n(&k->lock, 1u, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&k->lock, __ATOMIC_RELAXED))
            ;
    int32_t step = (int32_t)(now - (uint32_t)k->last);
    if (!k->written || step > 0) {
        k->last = k->written ? k->last + (uint32_t)step : now;
        k->written = 1;
        __atomic_store_n(slot, (uint32_t)k->last, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&k->lock, 0u, __ATOMIC_RELEASE);
}

#endif
