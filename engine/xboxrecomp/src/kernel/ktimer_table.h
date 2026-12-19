// SPDX-License-Identifier: MIT
/*
 * ktimer_table.h - the kernel timer table, without locks or guest memory.
 *
 * The entry layout and the 256-slot size come from sp00nz xboxrecomp
 * (kernel_bridge.c, MIT); the helpers are ours. The caller holds its timer lock
 * around every call and does the signalling itself, in this order:
 *
 *   set:    reset the timer's signal, then ktimer_arm()   (both under the lock)
 *   expire: ktimer_take_due(), then signal it              (both under the lock)
 *           and run the returned DPC after the lock is released.
 *
 * Signalling after the lock is released loses a one-shot that expires between
 * a set-timer's reset and its publish. engine/tests/test_kernel_parts.c (test_timer_signal_order) checks this.
 */
#ifndef KTIMER_TABLE_H
#define KTIMER_TABLE_H

#include <stdint.h>

#define XBOX_MAX_TIMERS 256   /* 128 here first; 256 as the CoS port (after HP-COS-Xbox-Recomp) */

typedef struct {
    uint32_t timer_va;      /* the guest KTIMER, 0 for a free slot */
    uint32_t dpc_va;
    long long due_ms;       /* host tick when it fires */
    long      period_ms;    /* 0 for one-shot */
} XboxTimer;

/* Arm (or re-arm) timer_va. Returns its slot, or -1 when every slot is armed.
 * *was_set says whether it was armed already. */
static inline int ktimer_arm(XboxTimer *t, int n, uint32_t timer_va, uint32_t dpc_va,
                             long long due_ms, long period_ms, int *was_set)
{
    int i, slot = -1;

    *was_set = 0;
    for (i = 0; i < n; i++) {
        if (t[i].timer_va == timer_va) { slot = i; *was_set = 1; break; }
        if (!t[i].timer_va && slot < 0) slot = i;
    }
    if (slot >= 0) {
        t[slot].timer_va  = timer_va;
        t[slot].dpc_va    = dpc_va;
        t[slot].due_ms    = due_ms;
        t[slot].period_ms = period_ms;
    }
    return slot;
}

/* Slot i, if it is due at `now`: returns its timer (0 if not due) and its DPC,
 * then reschedules a periodic timer from now or frees a one-shot. */
static inline uint32_t ktimer_take_due(XboxTimer *t, long long now, uint32_t *dpc_va)
{
    uint32_t va = t->timer_va;

    if (!va || now < t->due_ms)
        return 0;
    *dpc_va = t->dpc_va;
    if (t->period_ms > 0)
        t->due_ms = now + t->period_ms;
    else
        t->timer_va = 0;
    return va;
}

/* Disarm every entry for timer_va. Returns whether one was armed. */
static inline int ktimer_cancel(XboxTimer *t, int n, uint32_t timer_va)
{
    int i, was_set = 0;
    for (i = 0; i < n; i++)
        if (t[i].timer_va == timer_va) {
            t[i].timer_va = 0;
            was_set = 1;
        }
    return was_set;
}

/* The armed entry for timer_va, or NULL. */
static inline const XboxTimer *ktimer_find(const XboxTimer *t, int n, uint32_t timer_va)
{
    int i;
    for (i = 0; i < n; i++)
        if (t[i].timer_va == timer_va)
            return &t[i];
    return 0;
}

#endif
