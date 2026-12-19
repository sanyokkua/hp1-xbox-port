/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * ke_shadow_map.h -- the Ke shadow table's map from a guest object's address to its host handle (kernel_bridge.c,
 * ke_shadow_*), hashed with linear probing.
 *
 * Every event a title references through ObReferenceObjectByHandle gets a shadow, and a title may leak one per call
 * (HP1 creates an event for every rumble and never closes it). The table was 4096 slots searched in turn on every Ke
 * call: after about 4000 rumbles a new shadow was dropped, KeSetEvent no longer reached the host event and the title's
 * wait on it never returned. Sized for every handle the bridge can hand out and found in a few probes.
 *
 * Pure: no locks (the caller holds its lock), no allocation. */
#ifndef KE_SHADOW_MAP_H
#define KE_SHADOW_MAP_H

#include <stdint.h>

enum { KSM_EMPTY = 0, KSM_USED = 1, KSM_GONE = 2 };   /* GONE: removed, the probe goes on past it */

typedef struct {
    uint32_t va;
    uint32_t state;
    void    *host;
} KeShadowSlot;

typedef struct {
    KeShadowSlot *slot;
    uint32_t cap;        /* a power of two */
    uint32_t filled;     /* USED + GONE: one EMPTY always stays, so a search ends */
} KeShadowMap;

static inline uint32_t ksm_home(const KeShadowMap *m, uint32_t va)
{
    uint32_t x = va;                                   /* every bit counts (murmur3's finaliser) */

    x ^= x >> 16;
    x *= 0x85EBCA6Bu;
    x ^= x >> 13;
    x *= 0xC2B2AE35u;
    x ^= x >> 16;
    return x & (m->cap - 1);
}

/* The slot holding va, or -1. */
static inline int ksm_find(const KeShadowMap *m, uint32_t va)
{
    uint32_t i = ksm_home(m, va), n;

    for (n = 0; n < m->cap; n++, i = (i + 1) & (m->cap - 1)) {
        if (m->slot[i].state == KSM_EMPTY)
            return -1;
        if (m->slot[i].state == KSM_USED && m->slot[i].va == va)
            return (int)i;
    }
    return -1;
}

/* The slot for va: its own if present (*fresh = 0), else a new one with va stored and host NULL (*fresh = 1); -1 when
 * the table is full. */
static inline int ksm_put(KeShadowMap *m, uint32_t va, int *fresh)
{
    int at = ksm_find(m, va);
    uint32_t i, n;

    *fresh = 0;
    if (at >= 0)
        return at;
    for (i = ksm_home(m, va), n = 0; n < m->cap; n++, i = (i + 1) & (m->cap - 1)) {
        if (m->slot[i].state == KSM_GONE)
            break;                                    /* reuse it: filled stays */
        if (m->slot[i].state == KSM_EMPTY) {
            if (m->filled + 1 >= m->cap)
                return -1;
            m->filled++;
            break;
        }
    }
    if (n == m->cap)
        return -1;
    m->slot[i].state = KSM_USED;
    m->slot[i].va = va;
    m->slot[i].host = 0;
    *fresh = 1;
    return (int)i;
}

/* Removed slots stay GONE while a probe may pass them; a run of them that ends in an EMPTY slot becomes EMPTY again,
 * so removals do not use up the table. */
static inline void ksm_remove(KeShadowMap *m, int i)
{
    uint32_t k = (uint32_t)i;

    m->slot[k].state = KSM_GONE;
    m->slot[k].va = 0;
    m->slot[k].host = 0;
    if (m->slot[(k + 1) & (m->cap - 1)].state != KSM_EMPTY)
        return;
    while (m->slot[k].state == KSM_GONE) {
        m->slot[k].state = KSM_EMPTY;
        m->filled--;
        k = (k - 1) & (m->cap - 1);
    }
}

#endif
