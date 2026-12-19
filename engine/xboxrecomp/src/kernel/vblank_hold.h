// SPDX-License-Identifier: MIT
/*
 * vblank_hold.h - how long the GPU register thread leaves the vblank bits set.
 *
 * The register thread clears interrupt bits about every millisecond. D3D's
 * vblank DPC must still see them when it gets the guest lock, or its vblank
 * count stands still, a flip never retires and the game hangs at race start.
 *
 * One word, shared by the timer thread, the DPC runner and the register thread:
 *    0  not held
 *   -1  held until the vblank DPC starts
 *   >0  held until this monotonic microsecond
 * Every change is atomic; the two conditional ones are compare-and-swaps, so a
 * cancel or a new arm is never overwritten by a late release or expiry.
 */
#ifndef VBLANK_HOLD_H
#define VBLANK_HOLD_H

#define VBLANK_HOLD_GRACE_US 300   /* for the DPC to read the bits */

static inline void vblank_hold_arm(volatile long long *h)
{
    __atomic_store_n(h, -1LL, __ATOMIC_SEQ_CST);
}

static inline void vblank_hold_cancel(volatile long long *h)
{
    __atomic_store_n(h, 0LL, __ATOMIC_SEQ_CST);
}

/* The vblank DPC starts: "held" becomes "held for the grace time". */
static inline int vblank_hold_dpc_started(volatile long long *h, long long now_us)
{
    long long expect = -1;
    return __atomic_compare_exchange_n(h, &expect, now_us + VBLANK_HOLD_GRACE_US, 0,
                                       __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

/* Is it held at now_us? An expired grace time is cleared on the way. */
static inline int vblank_hold_active(volatile long long *h, long long now_us)
{
    long long v = __atomic_load_n(h, __ATOMIC_SEQ_CST);
    if (v == -1)
        return 1;
    if (v > 0) {
        if (now_us < v)
            return 1;
        __atomic_compare_exchange_n(h, &v, 0LL, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    return 0;
}

#endif
