/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * kthread_id.h -- each guest thread's own KTHREAD (fs:[0x28]) and the thread id in it.
 *
 * XAPI's GetCurrentThreadId is "mov eax,fs:[0x28]; mov eax,[eax+0x12C]": the id lives in the KTHREAD. A thread's
 * TIB is copied from the main thread's, so without its own KTHREAD every thread reported the main thread's id, and a
 * title that keeps per-thread state by id mixed the threads up (one built a file path from another thread's empty
 * entry). The main thread is 0x100 and later threads count up by 4, as thread ids do on the console's kernel.
 * Pure. */
#ifndef KTHREAD_ID_H
#define KTHREAD_ID_H

#include <stdint.h>

#define KTHREAD_ID_OFFSET 0x12Cu   /* KTHREAD field read by GetCurrentThreadId */
#define KTHREAD_COPY_SIZE 0x140u   /* what a thread's copy holds: through the id, rounded */
#define KTHREAD_ID_MAIN   0x100u

/* The id of the n-th thread made after the main thread (n from 1). */
static inline uint32_t kthread_id_for(uint32_t n)
{
    return KTHREAD_ID_MAIN + 4u * n;
}

#endif
