// SPDX-License-Identifier: MIT
/*
 * jmp_slots.h - which armed setjmp buffers are dead.
 *
 * The runtime keeps a native jmp_buf for each guest setjmp buffer
 * (xbox_memory_layout.c, recomp_setjmp_slot). The CRT's setjmp leaves no mark
 * when its frame returns normally, but a buffer on the stack below the current
 * esp belongs to a frame that has been popped. Without dropping those, every
 * Lua protected call at a new depth took a slot until the table was full, and
 * then the newest buffer overwrote the last live one: FlatOut's first Lua
 * error found no slot and jumped into the middle of a function.
 *
 * Only buffers within JMP_SLOTS_STACK_SPAN below esp are judged: one far
 * below is on another stack or in the heap.
 */
#ifndef JMP_SLOTS_H
#define JMP_SLOTS_H

#include <stdint.h>

#define JMP_SLOTS_STACK_SPAN 0x00100000u   /* 1 MB: deeper than any guest thread stack here */

/* Keep, in order, the buffers that may still be live; returns how many. `bufs` is read as guest addresses. */
static inline int jmp_slots_live(uint32_t buf, uint32_t esp)
{
    return !(buf < esp && esp - buf < JMP_SLOTS_STACK_SPAN);
}

static inline int jmp_slots_prune(uint32_t *bufs, int used, uint32_t esp)
{
    int i, n = 0;
    for (i = 0; i < used; i++)
        if (jmp_slots_live(bufs[i], esp))
            bufs[n++] = bufs[i];
    return n;
}

#endif
