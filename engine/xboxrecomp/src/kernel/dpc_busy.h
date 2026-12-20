/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * dpc_busy.h -- is the GPU DPC queued or running, read without a lock.
 *
 * One count of the reasons it is busy: each queue entry of it (taken at insert, under the queue lock, and given back
 * when its run ends or it is removed) and each run of it. A queued DPC is dequeued, cleared and run with its entry
 * still counted, so the count never touches zero between queued and running, and a DPC that queues itself again
 * from its own routine holds a second entry before the first is given back. The reader loads one word. (Two words --
 * the Inserted byte and a running count -- read one after the other could each be caught in the gap: Inserted read
 * clear during a run, the count read after a run that had queued itself again.) Pure. */
#ifndef DPC_BUSY_H
#define DPC_BUSY_H

#include <stdint.h>

static inline void dpc_busy_take(volatile int32_t *busy) { __atomic_add_fetch(busy, 1, __ATOMIC_SEQ_CST); }
static inline void dpc_busy_give(volatile int32_t *busy) { __atomic_sub_fetch(busy, 1, __ATOMIC_SEQ_CST); }
static inline int dpc_busy_read(const volatile int32_t *busy) { return __atomic_load_n(busy, __ATOMIC_SEQ_CST) != 0; }

#endif
