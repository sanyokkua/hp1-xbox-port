// SPDX-License-Identifier: MIT
/*
 * xbox_devbus.c - what a device model needs from the runtime, and no more:
 * interrupt lines and the contiguous arena's physical range.
 *
 * Its own library (CMake target xbox_devbus) so a device model (the APU, the
 * USB host controller) links without the kernel bridge, which pulls in the
 * title's dispatch table.
 */

#include "kernel.h"
#include "xbox_memory_layout.h"
#include "xbox_phys_tag.h"

/* ---- Interrupt lines --------------------------------------------------------
 *
 * Level-triggered, one bit per vector. A raised line stays up until the device
 * lowers it, which it does when the ISR acknowledges in the device's own status
 * register; the timer thread calls the connected ISR on every pass meanwhile.
 * Raising wakes the timer thread at once. */

static volatile LONG s_irq_lines;
static HANDLE        s_irq_wake;
static INIT_ONCE     s_irq_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK irq_init(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;
    s_irq_wake = CreateEventW(NULL, FALSE, FALSE, NULL);   /* auto-reset */
    return TRUE;
}

HANDLE xbox_irq_wake_event(void)
{
    InitOnceExecuteOnce(&s_irq_once, irq_init, NULL, NULL);
    return s_irq_wake;
}

void xbox_set_irq_line(uint32_t vector, int level)
{
    if (vector >= 32)
        return;
    if (level) {
        InterlockedOr(&s_irq_lines, (LONG)(1u << vector));
        SetEvent(xbox_irq_wake_event());
    } else {
        InterlockedAnd(&s_irq_lines, (LONG)~(1u << vector));
    }
}

uint32_t xbox_irq_pending_mask(void)
{
    return (uint32_t)InterlockedOr(&s_irq_lines, 0);
}

/* ---- Contiguous arena: the physical range handed out so far -----------------
 *
 * Only grows: a device may still hold the physical address of a block the
 * title has freed. Physical = VA - XBOX_CONTIG_BASE. */

static volatile LONG s_phys_lo, s_phys_hi;

void xbox_contig_publish_range(uint32_t lo, uint32_t hi)
{
    LONG cur;

    InterlockedCompareExchange(&s_phys_lo, (LONG)lo, 0);   /* the start is fixed once */
    do {
        cur = InterlockedCompareExchange(&s_phys_hi, 0, 0);
        if ((uint32_t)cur >= hi)
            return;
    } while (InterlockedCompareExchange(&s_phys_hi, (LONG)hi, cur) != cur);
}

int xbox_ContiguousIsPhysical(uint32_t phys)
{
    uint32_t lo = (uint32_t)InterlockedCompareExchange(&s_phys_lo, 0, 0);
    uint32_t hi = (uint32_t)InterlockedCompareExchange(&s_phys_hi, 0, 0);
    return hi > lo && phys >= lo && phys < hi;
}

/* Where a device finds physical address P: ordinary RAM when tagged
 * (xbox_phys_tag.h), the arena window when the arena handed P out, else P. */
uint32_t xbox_phys_to_guest(uint32_t phys)
{
    if (xbox_phys_is_lowram(phys))
        return xbox_phys_lowram_va(phys);
    if (xbox_ContiguousIsPhysical(phys))
        return XBOX_CONTIG_BASE + phys;
    return phys;
}
