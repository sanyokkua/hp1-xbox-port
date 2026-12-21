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
 * the wrap once the slot had published exactly 0 (read as "never written"). Now the writers pass the host's 64-bit
 * millisecond count (GetTickCount64) and the state is kept beside the slot: a "written" flag and the last published
 * 64-bit count. A sample moves it only forward, by any amount (no wrap to tell apart, so a real gap of 2^31 ms or more
 * is forward too); the slot gets the low 32 bits, so the guest's 49.7-day wrap goes through 0 like the console's, and 0
 * is a value like any other. The check and the store happen under a small lock (it yields while another writer holds
 * it), so two writers cannot store out of order. Pure. */
#ifndef KE_TICK_H
#define KE_TICK_H

#include <stdint.h>
#if defined(_WIN32)
#include <windows.h>
#define KE_TICK_YIELD() SwitchToThread()
#else
#include <sched.h>
#define KE_TICK_YIELD() sched_yield()
#endif

typedef struct KeTick {
    uint32_t lock;        /* over the rest and the slot's store */
    uint32_t written;     /* a sample has been published */
    uint64_t last;        /* the last published host count, ms */
} KeTick;

extern KeTick g_ke_tick;  /* the guest's KeTickCount (xbox_memory_layout.c) */

static inline void ke_tick_publish(KeTick *k, volatile uint32_t *slot, uint64_t now)
{
    while (__atomic_exchange_n(&k->lock, 1u, __ATOMIC_ACQUIRE))
        KE_TICK_YIELD();                 /* the holder may be preempted: do not spin its time slice away */
    if (!k->written || now > k->last) {
        k->last = now;
        k->written = 1;
        __atomic_store_n(slot, (uint32_t)now, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&k->lock, 0u, __ATOMIC_RELEASE);
}

#endif
