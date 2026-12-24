/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * host_fiber.h -- a native stack for each guest fiber (XAPI CreateFiber / SwitchToFiber / DeleteFiber).
 *
 * The guest's SwitchToFiber saves esp in the old fiber and loads the new fiber's esp. Lifted code keeps its frames on
 * the C stack too, so a guest stack switch alone returns into the old fiber's C frames with the new fiber's guest
 * stack. Each guest fiber therefore gets its own C stack: a coroutine (ucontext) on the calling OS thread, keyed by the
 * guest fiber's address. Only one runs at a time and only a guest SwitchToFiber switches, as on the console. */
#ifndef HOST_FIBER_H
#define HOST_FIBER_H

#include <stdint.h>

/* Leave the fiber `from` (its context is saved; a key seen for the first time is the thread's own context) and run
 * `to`. A `to` seen for the first time gets a new C stack and starts in entry(arg); entry must never return. Returns
 * when some fiber switches back to `from`. A thread's own context is known only while it is switched away, so threads
 * that end leave nothing behind. 0 on success, -1 if no stack could be made (nothing was switched). */
int host_fiber_switch(uint32_t from, uint32_t to, void (*entry)(uint32_t arg), uint32_t arg);

/* The guest deleted fiber `key`: forget its context and free its C stack (it is not running: a fiber cannot delete
 * itself). An unknown key is ignored. */
void host_fiber_forget(uint32_t key);

/* How many fibers are known (for tests and logs). */
int host_fiber_count(void);

#endif
