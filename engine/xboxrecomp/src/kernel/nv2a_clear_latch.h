// SPDX-License-Identifier: MIT
/*
 * nv2a_clear_latch.h - the clear-value pair PGRAPH latches for its trap handler.
 *
 * On the chip SET_ZSTENCIL_CLEAR_VALUE (0x1D8C) and SET_COLOR_CLEAR_VALUE
 * (0x1D90) land in NV_PGRAPH_ZSTENCILCLEARVALUE (0x401A88) and
 * NV_PGRAPH_COLORCLEARVALUE (0x40186C). XDK D3D's PGRAPH handler reads that
 * pair on a software-method trap (NOP with parameter 6 or 7): a callback and
 * its argument (InsertCallback), or a register and its value. The executor
 * runs ahead of the guest, so the pair is kept here and written when the next
 * trap is raised; a later clear must not overwrite a pair whose trap a
 * deferred handler has not read yet.
 *
 * Executor thread only. Plain C, no locks.
 */
#ifndef NV2A_CLEAR_LATCH_H
#define NV2A_CLEAR_LATCH_H

#include <stdint.h>

#define NV2A_PGRAPH_ZSTENCILCLEARVALUE 0x401A88u
#define NV2A_PGRAPH_COLORCLEARVALUE    0x40186Cu

typedef struct {
    uint32_t val[2];   /* [0] Z/stencil, [1] colour */
    unsigned set;      /* bit 0, bit 1: a value is waiting for the next trap */
} Nv2aClearLatch;

/* A 3D-class method (subchannel 0): 1 if it is one of the pair. */
static inline int nv2a_clear_latch_note(Nv2aClearLatch *l, uint32_t method, uint32_t param)
{
    int i = method == 0x1D8Cu ? 0 : method == 0x1D90u ? 1 : -1;
    if (i < 0)
        return 0;
    l->val[i] = param;
    l->set |= 1u << i;
    return 1;
}

/* The waiting values that differ from the registers now (bit 0 Z, bit 1 colour).
 * Writing an equal value cannot change what a pending reader sees. */
static inline unsigned nv2a_clear_latch_changes(const Nv2aClearLatch *l, uint32_t z_now, uint32_t c_now)
{
    unsigned m = 0;
    if ((l->set & 1u) && l->val[0] != z_now) m |= 1u;
    if ((l->set & 2u) && l->val[1] != c_now) m |= 2u;
    return m;
}

/* Write the waiting values into the two registers and forget them. */
static inline void nv2a_clear_latch_flush(Nv2aClearLatch *l, volatile uint32_t *z, volatile uint32_t *c)
{
    if (l->set & 1u) *z = l->val[0];
    if (l->set & 2u) *c = l->val[1];
    l->set = 0;
}

#endif
