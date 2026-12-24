/*
 * ohci.c -- OHCI 1.0a host controller registers for the MCPX.
 *
 * See ohci.h for what this is and is not. The short version: enough for a
 * title's own USB driver to find a controller and a populated root hub port,
 * plus a trace of every register access, because what the driver does after
 * that decides how the rest gets built.
 */
#include "ohci.h"
#include "../platform/mmio_decode.h"
#include "../kernel/xbox_memory_layout.h"
#include "../kernel/kernel.h"
#include "usb_gamepad.h"
#include "ohci_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

/* The runtime maps guest memory at a fixed host offset. */
extern ptrdiff_t xbox_GetMemoryOffset(void);

/* Calling the title's interrupt service routine.
 *
 * A recompiled function reads its arguments off the guest stack and keeps its
 * registers in thread-local storage, so it can only be called from a thread
 * that has both. xbox_worker_stack_alloc hands out a guest stack slice for
 * exactly this -- a host thread calling recompiled code -- and recomp_lookup
 * turns a guest address into something callable.
 */
typedef void (*recomp_func_t)(void);
extern recomp_func_t recomp_lookup(uint32_t xbox_va);
extern int  xbox_worker_stack_alloc(void);
extern void xbox_worker_stack_free(int slot);
/* The ISR is guest code, and guest code runs under the runtime's one guest
 * lock (kernel_bridge.c); taking it keeps the ISR from interleaving with the
 * title's own threads. */
extern void xbox_gil_isr_begin(void);
extern void xbox_gil_isr_end(void);
/* win32_compat.c: run this thread on the guest core, as an interrupt. */
extern void xbox_guest_pin(int interrupt);
extern uint32_t xbox_GetConnectedInterrupt(uint32_t vector);

/* The guest registers (g_eax, g_esp, ..., g_fs_base) come from recomp_cpu.h
 * through xbox_memory_layout.h; thread-local, so the values below are this
 * thread's and not the guest thread's. */
extern uint32_t xbox_AllocThreadTib(void);

/* The vector XPP takes for USB0. HalGetInterruptVector(1) returns 1 here, and
 * the bus interrupt level is what the XDK passes. */
#define OHCI_VECTOR  1

/* ---- OHCI 1.0a operational registers, by byte offset ------------------- */
#define HcRevision              0x00
#define HcControl               0x04
#define HcCommandStatus         0x08
#define HcInterruptStatus       0x0C
#define HcInterruptEnable       0x10
#define HcInterruptDisable      0x14
#define HcHCCA                  0x18
#define HcPeriodCurrentED       0x1C
#define HcControlHeadED         0x20
#define HcControlCurrentED      0x24
#define HcBulkHeadED            0x28
#define HcBulkCurrentED         0x2C
#define HcDoneHead              0x30
#define HcFmInterval            0x34
#define HcFmRemaining           0x38
#define HcFmNumber              0x3C
#define HcPeriodicStart         0x40
#define HcLSThreshold           0x44
#define HcRhDescriptorA         0x48
#define HcRhDescriptorB         0x4C
#define HcRhStatus              0x50
#define HcRhPortStatus1         0x54
/* Through port 4. The root hub here reports two downstream ports, and the
 * driver reads four status registers regardless -- so the file has to cover
 * them or the last one falls outside the array and is answered by the
 * not-a-register path instead of by an empty port. Same value either way,
 * reached honestly. */
#define OHCI_REG_MAX            0x64

/* HcCommandStatus */
#define CS_HCR                  0x00000001u   /* host controller reset       */

/* HcInterruptStatus / Enable */
#define INTR_SO                 0x00000001u   /* scheduling overrun          */
#define INTR_WDH                0x00000002u   /* writeback done head         */
#define INTR_SF                 0x00000004u   /* start of frame              */
#define INTR_RD                 0x00000008u   /* resume detected             */
#define INTR_UE                 0x00000010u   /* unrecoverable error         */
#define INTR_FNO                0x00000020u   /* frame number overflow       */
#define INTR_RHSC               0x00000040u   /* root hub status change      */

/* HccaFrameNumber is at +0x80 and the done head at +0x84. Declared up here
 * because the register write handler retires the done list on a WDH ack. */
#define HCCA_DONE_HEAD 0x84
static void wr32(uint32_t va, uint32_t v);
#define INTR_MIE                0x80000000u   /* master interrupt enable     */

/* HcRhPortStatus */
#define PORT_CCS                0x00000001u   /* current connect status      */
#define PORT_PES                0x00000002u   /* port enable status          */
#define PORT_PSS                0x00000004u   /* port suspend status         */
#define PORT_PPS                0x00000100u   /* port power status           */
#define PORT_LSDA               0x00000200u   /* low speed device attached   */
#define PORT_CSC                0x00010000u   /* connect status change       */
#define PORT_PESC               0x00020000u   /* enable status change        */
#define PORT_PRSC               0x00100000u   /* reset status change         */

/* Writes to HcRhPortStatus set/clear by bit position rather than by value. */
#define PORT_W_CCS_CLEAR_ENABLE 0x00000001u   /* ClearPortEnable             */
#define PORT_W_PES_SET_ENABLE   0x00000002u   /* SetPortEnable               */
#define PORT_W_PRS_SET_RESET    0x00000010u   /* SetPortReset                */
#define PORT_W_PPS_SET_POWER    0x00000100u   /* SetPortPower                */
#define PORT_W_CLEAR_POWER      0x00000200u   /* ClearPortPower              */

/* The MCPX gives each controller a small root hub. Two ports apiece covers
 * the console's four front sockets, which is what a title enumerates over. */
#define OHCI_PORTS              2

/* Passes this thread will keep an interrupt back while the guest is at
 * DISPATCH_LEVEL or above. One pass is the OHCI_TICK_MS (4 ms) loop tick, so
 * this is two seconds.
 *
 * It was 80 ms, on the reasoning that no real critical section lasts longer.
 * True of the hardware and false here: recompiled code under an emulated
 * kernel is slower than the console by a wide and variable margin, and the
 * section XAPI holds while it opens the gamepad's interrupt pipe overran it.
 * The interrupt then landed in the middle of that setup and the title faulted
 * on a half-built structure. Two seconds is still not forever -- a guest that
 * genuinely never lowers is still not allowed to switch the device off -- but
 * it is long enough that a slow critical section is not mistaken for one. */
#define OHCI_IRQ_HOLDOFF        500

/* Milliseconds per pass of the controller thread, which is also how many USB
 * frames a pass is worth.
 *
 * It was 20. A control transfer needs a pass per stage and enumeration needs
 * several transfers, so twenty milliseconds put the whole sequence in the
 * hundreds of milliseconds and left it racing the driver's own timeouts: the
 * same build would enumerate fully on one run and stop half way on the next,
 * with nothing to tell the two apart but how many register reads happened.
 * Four is close enough to a real frame to stop losing that race and still
 * cheap -- this thread does nothing but read a few guest dwords per pass. */
#define OHCI_TICK_MS            4u

typedef struct {
    uint32_t base;                      /* Xbox VA of the register block   */
    uint32_t reg[OHCI_REG_MAX / 4];
    unsigned reads, writes, decode_fail;
    int      index;
    int      periodic_seen;
    int      ple_seen;
    /* Bumped every time the driver writes HcInterruptStatus. The interrupt
     * thread watches it to tell a source nobody is servicing from one that
     * is simply busy -- see the delivery loop. */
    volatile unsigned ack_seq;
} OhciController;

static OhciController s_hc[2];
/* Which controller carries the device, and so which one this thread services.
 * XAPI numbers its four gamepad slots across both controllers, and which end
 * it starts from decides whether a pad shows up as player 1 or player 3 --
 * a mapping worth finding by measurement, not by assertion. */
static int s_device_hc;
/* Downstream ports the root hub reports in HcRhDescriptorA. Two is what the
 * MCPX's own hubs have; RECOMP_USB_NDP exists because which slot XAPI gives a
 * pad is decided somewhere in here and the mapping is worth measuring. */
static unsigned s_ndp = OHCI_PORTS;
/* The pads on the device controller's root hub, each with its own control
 * pipe. Which pad a transfer is for follows from its function address
 * (pad_for_address). */
typedef struct {
    int      port;                      /* root hub port, 0-based           */
    int      plugged;
    uint32_t reset_seq;                 /* when its last bus reset happened */
    int      polled;                    /* its report has been served       */
    int      setup_pending;             /* a SETUP awaits its data stage    */
    UsbSetup setup;
    uint8_t  ctrl_buf[64];              /* the answer, computed once        */
    int      ctrl_len;                  /* -1 = not answered yet            */
    int      ctrl_sent;
} OhciPad;
static OhciPad  s_pad[USB_GAMEPAD_MAX];
static int      s_npads = USB_GAMEPAD_MAX;
static uint32_t s_reset_count;
static void pad_bus_reset(int pad);
static int s_enabled;
static int s_trace;
/* Auto-reset. Set when the driver hands the controller work through a register: ControlListFilled or
 * BulkListFilled, or an acknowledged done list (a list held back can go). The controller thread then makes a pass at
 * once instead of at its next tick. XInput sends every rumble report as a control transfer and the title waits for it
 * (HP1 0x167A00), several times a frame; a tick per stage made a frame of 67 ms out of it (2026-12-20). */
static HANDLE s_hc_wake;

static void ohci_kick(void)
{
    if (s_hc_wake)
        SetEvent(s_hc_wake);
}

static uint32_t *reg_of(OhciController *hc, uint32_t off)
{
    return (off < OHCI_REG_MAX) ? &hc->reg[off / 4] : NULL;
}

/* ---- register semantics ------------------------------------------------ */

static uint64_t ohci_read(void *dev, uint32_t off, int size)
{
    OhciController *hc = (OhciController *)dev;
    uint32_t aligned = off & ~3u;
    uint32_t *r = reg_of(hc, aligned);
    uint32_t v = r ? *r : 0;

    hc->reads++;

    /* HcFmRemaining and HcFmNumber advance on their own. A driver that waits
     * for the frame counter to move is waiting for the controller to be
     * running, and a counter that never changes is a controller that is not.
     * Derived from the read count rather than a timer: it only has to be
     * monotonic, and a timer here would need a thread to be worth having. */
    if (aligned == HcFmNumber)
        v = (hc->reads >> 3) & 0xFFFFu;
    else if (aligned == HcFmRemaining)
        v = (hc->reads * 977u) & 0x3FFFu;

    /* Sub-dword reads take their slice of the containing register. */
    if (size < 4) {
        unsigned shift = (off & 3u) * 8u;
        v >>= shift;
        if (size == 1) v &= 0xFFu;
        else if (size == 2) v &= 0xFFFFu;
    }

    if (s_trace) {
        static unsigned n;
        if (n++ < 600)
            fprintf(stderr, "  [OHCI%d] read  +0x%02X = %08X\n",
                    hc->index, off, (uint32_t)v);
    }
    return v;
}

static void ohci_write(void *dev, uint32_t off, uint64_t val, int size)
{
    OhciController *hc = (OhciController *)dev;
    uint32_t aligned = off & ~3u;
    uint32_t *r = reg_of(hc, aligned);
    uint32_t v = (uint32_t)val;

    hc->writes++;
    if (!r)
        return;

    if (s_trace) {
        static unsigned n;
        if (n++ < 600)
            fprintf(stderr, "  [OHCI%d] write +0x%02X = %08X\n",
                    hc->index, off, v);
    }

    switch (aligned) {
    case HcRevision:                    /* read-only */
        return;

    case HcCommandStatus:
        /* HCR is self-clearing: the controller resets and drops the bit, and
         * a driver polls for exactly that. Leaving it set is a hang, and it
         * is the first thing a driver does, so it would be the only thing
         * anyone ever saw of this file. */
        *r |= v;
        if (*r & CS_HCR) {
            *r &= ~CS_HCR;
            hc->reg[HcControl / 4] &= ~0xC0u;    /* back to UsbReset state  */
            __atomic_store_n(&hc->reg[HcInterruptStatus / 4], 0u, __ATOMIC_SEQ_CST);
            hc->reg[HcInterruptEnable / 4] = 0;
        }
        if (v & 0x06u)
            ohci_kick();                /* CLF or BLF: a list has work (after a reset in the same write) */
        return;

    case HcInterruptStatus: {
        /* Acknowledging WritebackDoneHead retires the done list.
         *
         * The controller publishes the queue in HccaDoneHead and raises WDH;
         * the driver reads the list and clears WDH to say it is finished, and
         * the head must then read as zero. Leaving the old value there is a
         * stale pointer to descriptors that have already been consumed, and a
         * driver that checks the head before trusting the interrupt walks
         * them a second time. That is a plausible way to enumerate a device
         * perfectly and then stop, which is what happened here. */
        int retired = (v & INTR_WDH) && (*r & INTR_WDH);
        if (retired) {
            uint32_t hcca = hc->reg[HcHCCA / 4];
            if (hcca)
                wr32(hcca + HCCA_DONE_HEAD, 0);
            /* HcDoneHead stays: it holds what completed while the driver
             * was busy, and the controller thread hands that over next. */
        }
        ohci_reg_clear(r, v);           /* write 1 to clear; the controller
                                         * thread may be setting bits now    */
        hc->ack_seq++;
        if (retired)
            ohci_kick();                /* a held done list can go now       */
        return;
    }

    case HcInterruptEnable:
        hc->reg[HcInterruptEnable / 4] |= v;
        return;

    case HcInterruptDisable:
        hc->reg[HcInterruptEnable / 4] &= ~v;
        return;

    case HcFmNumber:
    case HcFmRemaining:
        return;                         /* driven by the controller         */

    case HcRhDescriptorA:
        /* NumberDownstreamPorts is ours; the driver may set the power and
         * over-current policy bits above it. */
        *r = (*r & 0x000000FFu) | (v & ~0x000000FFu);
        return;

    case HcRhPortStatus1:
    case HcRhPortStatus1 + 4:
    case HcRhPortStatus1 + 8:
    case HcRhPortStatus1 + 12: {
        /* Writes here are set/clear requests by bit position, not a value to
         * store. Getting that wrong looks like a port that will not enable.
         *
         * All four, not the two this root hub usually advertises. The read
         * path already answers four, because a driver reads every port
         * register whatever the descriptor says; the write path did not, so a
         * device placed on port 3 was seen, reset, and never reset-completed
         * -- the request fell through to the plain store and PRSC was never
         * raised. The driver reset it forever. A hub that reports N ports has
         * to give all N the same semantics. */
        unsigned port = (aligned - HcRhPortStatus1) / 4;
        uint32_t *ps = &hc->reg[(HcRhPortStatus1 + port * 4) / 4];

        /* Write-1-to-clear first, because the change bits a write carries
         * refer to the state BEFORE it.
         *
         * This ordering is the whole bug it once had. A driver starting a
         * fresh reset writes SetPortReset and ClearPortResetStatusChange in
         * the same word -- "acknowledge the last reset, begin another" --
         * which is both legal and what the Xbox USB stack does: DDS9 writes
         * 0x01100010. Clearing afterwards wiped the PRSC this very write had
         * just raised, so the reset never reported complete, the driver
         * reset the port again, and enumeration looped forever one step from
         * finishing. The port looked healthy the whole time: connected,
         * enabled, powered. */
        *ps &= ~(v & 0xFFFF0000u);

        if (v & PORT_W_CCS_CLEAR_ENABLE) *ps &= ~PORT_PES;
        if (v & PORT_W_PES_SET_ENABLE)   *ps |= (*ps & PORT_CCS) ? PORT_PES : 0;
        if (v & PORT_W_PPS_SET_POWER)    *ps |= PORT_PPS;
        if (v & PORT_W_CLEAR_POWER)      *ps &= ~PORT_PPS;
        if (v & PORT_W_PRS_SET_RESET) {
            /* Reset completes immediately -- there is no wire to settle -- so
             * PRS is never observed set. What matters is what the driver
             * checks afterwards: a present device comes back enabled, and the
             * reset-change bit says the reset finished.
             *
             * Only the status bit is set here. Delivering the interrupt is the
             * controller thread's job, because this runs on the guest's own
             * thread inside a fault handler, and pointing g_esp at a worker
             * stack from here would overwrite the stack pointer of the thread
             * being interrupted. */
            if (*ps & PORT_CCS)
                *ps |= PORT_PES;
            *ps |= PORT_PRSC;
            /* The device on that port sees the bus reset too. */
            if (hc->index == s_device_hc) {
                int d;
                for (d = 0; d < s_npads; d++)
                    if (s_pad[d].plugged && s_pad[d].port == (int)port)
                        pad_bus_reset(d);
            }
            ohci_reg_set(&hc->reg[HcInterruptStatus / 4], INTR_RHSC);
        }
        return;
    }

    default:
        break;
    }

    if (size == 4) {
        *r = v;
    } else {
        unsigned shift = (off & 3u) * 8u;
        uint32_t mask = ((size == 1) ? 0xFFu : 0xFFFFu) << shift;
        *r = (*r & ~mask) | ((v << shift) & mask);
    }
}

#if !defined(_WIN32)
/* The runtime's MMIO accessors (xbox_MmioRegister) come here with the access
 * size in bytes. */
static uint32_t ohci_mmio_read(void *dev, uint32_t off, unsigned size)
{
    return (uint32_t)ohci_read(dev, off, (int)size);
}
static void ohci_mmio_write(void *dev, uint32_t off, uint32_t val, unsigned size)
{
    ohci_write(dev, off, val, (int)size);
}
#endif

/* ---- the control list -------------------------------------------------- */
/*
 * A host controller is a bus master: the driver builds endpoint and transfer
 * descriptors in RAM, points HcControlHeadED at them and sets ControlListFilled,
 * and the controller walks that list itself. Nothing arrives through MMIO, so
 * none of this is visible to the register trace -- which is why the driver
 * looked idle after the port came up.
 *
 * OHCI 1.0a, section 4. An endpoint descriptor is four dwords:
 *
 *   +0  FA | EN<<7 | D<<11 | S<<13 | K<<14 | F<<15 | MPS<<16
 *   +4  TailP        queue tail, 16-byte aligned
 *   +8  HeadP        queue head, with Halted in bit 0 and toggleCarry in bit 1
 *   +C  NextED
 *
 * and a general transfer descriptor is four more:
 *
 *   +0  ... DP<<19 | DI<<21 | T<<24 | EC<<26 | CC<<28
 *   +4  CBP          current buffer pointer, 0 when the transfer moved nothing
 *   +8  NextTD
 *   +C  BE           last byte of the buffer, inclusive
 *
 * A transfer is done when HeadP reaches TailP. Completed descriptors go on the
 * done queue, newest first, and the controller publishes it in the HCCA and
 * raises WritebackDoneHead.
 */
#define ED_SKIP        (1u << 14)
#define ED_HEAD_HALT   (1u << 0)
#define ED_HEAD_TOGGLE (1u << 1)
#define ED_PTR_MASK    0xFFFFFFF0u

#define TD_DP_SETUP    0u
#define TD_DP_OUT      1u
#define TD_DP_IN       2u
#define TD_CC_NOERROR  0u
#define TD_CC_STALL    4u
#define TD_CC_NOT_RESPONDING 5u
#define TD_CC_UNDERRUN 9u
#define TD_SHORT_OK    (1u << 18)   /* bufferRounding: a short IN is fine */


/* The control transfer's data stage, across however many descriptors it takes.
 *
 * bMaxPacketSize0 is 8, so a driver asking for a 32-byte configuration
 * descriptor queues four 8-byte IN descriptors and expects successive chunks.
 * Answering each one from the top of the buffer hands it the first 8 bytes
 * four times: the descriptor it assembles is nonsense, it gives up and starts
 * again, which is exactly the loop DDS9 sat in -- GET_DESCRIPTOR, SET_ADDRESS,
 * GET_DESCRIPTOR, forever. The answer is computed once per setup packet and
 * then consumed. */
/* Kept per pad: OhciPad.ctrl_buf, ctrl_len, ctrl_sent. */

/* Every address below came out of guest memory, so none of them are trusted.
 *
 * This is not theoretical. The driver writes HcControlHeadED twice during
 * bring-up, and the second write is 0xCCCCCCCC -- MSVC's uninitialised-memory
 * fill, left there by a local that was never assigned. Following it lands far
 * outside the mapping and takes the runtime down with an access violation,
 * which is a crash the title itself would never have had. A device model
 * following a pointer a title left lying around has to check it first.
 */
/* The contiguous (physical-mirror) window. Mapped separately from main RAM
 * and far above it, so a size check against the mapped RAM size rejects it. */
#define OHCI_CONTIG_BASE 0x80000000u
#define OHCI_CONTIG_SIZE (64u * 1024u * 1024u)

static int guest_ok(uint32_t va, uint32_t bytes)
{
    size_t mapped = xbox_GetMappedSize();

    if (va == 0 || mapped == 0)
        return 0;
    /* Descriptors live where a driver puts DMA memory, and on Xbox that is
     * MmAllocateContiguousMemory -- the contiguous window, not low RAM. The
     * bound below reads as "is this in RAM", which is not the question: the
     * window is mapped too, at the same offset, and is exactly where the Xbox
     * USB stack builds its endpoint and transfer descriptors. Rejecting it
     * made every rd32 return 0 and every wr32 a no-op, so the walker looked at
     * an empty list and the driver waited forever for a done queue that could
     * not be written. DDS9's first control transfer sits at 0x80408940. */
    if (va >= OHCI_CONTIG_BASE
            && (uint64_t)va + bytes <= (uint64_t)OHCI_CONTIG_BASE
                                     + OHCI_CONTIG_SIZE)
        return 1;
    return (uint64_t)va + bytes <= (uint64_t)mapped;
}

/* Everything the driver hands the controller -- HCCA, ED and TD links,
 * buffer pointers -- is a bus address (MmGetPhysicalAddress), not a guest
 * one; ohci_bus_to_guest says where it lives. The accessors below take bus
 * addresses, check the guest address they map to, and never fault: a read
 * outside guest memory is 0, a write or a buffer there is refused. */
static uint32_t bus_va(uint32_t bus)
{
    return ohci_bus_to_guest(bus, xbox_ContiguousIsPhysical);
}
static int bus_ok(uint32_t bus, uint32_t bytes)
{
    return guest_ok(bus_va(bus), bytes);
}
static uint32_t rd32(uint32_t bus)
{
    uint32_t va = bus_va(bus);
    if (!guest_ok(va, 4))
        return 0;
    return *(uint32_t *)((uint8_t *)xbox_GetMemoryOffset() + va);
}
static void wr32(uint32_t bus, uint32_t v)
{
    uint32_t va = bus_va(bus);
    if (!guest_ok(va, 4))
        return;
    *(uint32_t *)((uint8_t *)xbox_GetMemoryOffset() + va) = v;
}
static uint8_t *guest_ptr(uint32_t bus, uint32_t bytes)
{
    uint32_t va = bus_va(bus);
    return guest_ok(va, bytes)
         ? (uint8_t *)xbox_GetMemoryOffset() + va : NULL;
}

/* ---- the pads on the bus ------------------------------------------------ */

/* A bus reset of one pad: address 0, unconfigured, nothing in flight. The
 * reset count orders resets, so address 0 means the pad reset last. */
static void pad_bus_reset(int pad)
{
    OhciPad *p = &s_pad[pad];

    usb_gamepad_bus_reset(pad);
    p->setup_pending = 0;
    p->ctrl_len = -1;
    p->ctrl_sent = 0;
    p->reset_seq = ++s_reset_count;
}

/* The pad a transfer to function address `fa` on this controller is for, or
 * -1 when no device answers at that address. */
static int pad_for_address(const OhciController *hc, uint8_t fa)
{
    int live[USB_GAMEPAD_MAX];
    uint8_t addr[USB_GAMEPAD_MAX];
    uint32_t seq[USB_GAMEPAD_MAX];
    int d;

    if (hc->index != s_device_hc)
        return -1;
    for (d = 0; d < s_npads; d++) {
        uint32_t ps = hc->reg[(HcRhPortStatus1 + (uint32_t)s_pad[d].port * 4) / 4];
        live[d] = s_pad[d].plugged && (ps & PORT_PES);
        addr[d] = usb_gamepad_address(d);
        seq[d]  = s_pad[d].reset_seq;
    }
    return ohci_pick_pad(s_npads, live, addr, seq, fa);
}

/* Move one transfer descriptor. Returns the condition code to report. */
static uint32_t ohci_do_td(OhciController *hc, uint32_t ed0, uint32_t td)
{
    uint32_t info = rd32(td);
    uint32_t cbp  = rd32(td + 4);
    uint32_t be   = rd32(td + 12);
    uint32_t dp   = (info >> 19) & 3u;
    int      len  = (cbp && be >= cbp) ? (int)(be - cbp + 1) : 0;
    uint32_t endpoint = (ed0 >> 7) & 0xFu;
    int      moved = 0;
    int      pad = pad_for_address(hc, (uint8_t)(ed0 & 0x7Fu));
    OhciPad *p;

    if (s_trace) {
        static unsigned n;
        if (n++ < 80) {
            fprintf(stderr, "  [OHCI%d] TD %08X dp=%u ep=%u cbp=%08X be=%08X "
                            "len=%d\n", hc->index, td, dp, endpoint, cbp, be,
                    len);
            fflush(stderr);
        }
    }
    /* No device at that address: nothing moves, as on a wire with no one
     * listening. */
    if (pad < 0)
        return TD_CC_NOT_RESPONDING;
    p = &s_pad[pad];

    if (dp == TD_DP_SETUP) {
        /* Eight bytes of setup, kept for the data stage that follows. */
        if (len >= 8) {
            const uint8_t *q = guest_ptr(cbp, 8);
            if (!q) return TD_CC_NOERROR;
            p->setup.bmRequestType = q[0];
            p->setup.bRequest      = q[1];
            p->setup.wValue        = (uint16_t)(q[2] | (q[3] << 8));
            p->setup.wIndex        = (uint16_t)(q[4] | (q[5] << 8));
            p->setup.wLength       = (uint16_t)(q[6] | (q[7] << 8));
            p->setup_pending = 1;
            p->ctrl_len = -1;   /* answered lazily on the first IN */
            p->ctrl_sent = 0;
            if (s_trace) {
                fprintf(stderr, "  [OHCI%d] SETUP %02X %02X value %04X "
                                "index %04X len %u\n",
                        hc->index, p->setup.bmRequestType, p->setup.bRequest,
                        p->setup.wValue, p->setup.wIndex, p->setup.wLength);
                fflush(stderr);
            }
            moved = 8;
        }
    } else if (dp == TD_DP_IN) {
        if (endpoint == 0) {
            /* Data stage of a control transfer, or its status stage when the
             * driver asks for nothing. */
            int n;

            if (!p->setup_pending)
                return TD_CC_NOERROR;
            if (p->ctrl_len < 0) {
                p->ctrl_len = usb_gamepad_control(pad, &p->setup, p->ctrl_buf,
                                                  (int)sizeof p->ctrl_buf);
                if (p->ctrl_len < 0) {
                    /* Worth saying out loud. A stall here halts the
                     * endpoint until the driver clears it, and a driver
                     * that sees one usually stops using the device -- so
                     * an unhandled request is not a gap that degrades
                     * gracefully, it is one that ends input. */
                    fprintf(stderr, "  [OHCI%d] STALL: unhandled control "
                            "request %02X %02X value %04X index %04X len %u\n",
                            hc->index, p->setup.bmRequestType, p->setup.bRequest,
                            p->setup.wValue, p->setup.wIndex, p->setup.wLength);
                    fflush(stderr);
                    p->setup_pending = 0;
                    return TD_CC_STALL;
                }
                p->ctrl_sent = 0;
            }
            /* Whatever is left, capped by this descriptor's buffer. A short
             * packet is how the device says "that is all", so running out is
             * the normal end of the stage rather than an error. */
            n = p->ctrl_len - p->ctrl_sent;
            if (n > len) n = len;
            if (n < 0) n = 0;
            if (n > 0 && guest_ptr(cbp, (uint32_t)n))
                memcpy(guest_ptr(cbp, (uint32_t)n),
                       p->ctrl_buf + p->ctrl_sent, (size_t)n);
            p->ctrl_sent += n;
            moved = n;
            if (s_trace && n > 0) {
                fprintf(stderr, "  [OHCI%d] IN ep0 %d bytes (%d/%d)\n",
                        hc->index, n, p->ctrl_sent, p->ctrl_len);
                fflush(stderr);
            }
        } else {
            /* The pad's report, on its interrupt endpoint. */
            uint8_t rep[32];
            int n = usb_gamepad_report(pad, rep, (int)sizeof rep);
            if (n > len) n = len;
            if (n > 0 && guest_ptr(cbp, (uint32_t)n))
                memcpy(guest_ptr(cbp, (uint32_t)n), rep, (size_t)n);
            moved = n;
            if (!p->polled) {
                p->polled = 1;
                fprintf(stderr, "  [OHCI%d] pad %d (address %u, port %d) polled\n",
                        hc->index, pad + 1, usb_gamepad_address(pad), p->port + 1);
                fflush(stderr);
            }
        }
    } else {
        /* OUT: the status stage of an IN control transfer, the data stage of
         * SET_REPORT, or the rumble endpoint. The last two carry an output
         * report for the pad; everything is accepted in full. */
        int set_report = endpoint == 0 && p->setup_pending
                      && (p->setup.bmRequestType & 0xE0u) == 0x20u
                      && p->setup.bRequest == 0x09u;
        if (endpoint != 0 || set_report) {
            const uint8_t *q = (len > 0) ? guest_ptr(cbp, (uint32_t)len) : NULL;
            if (q)
                usb_gamepad_out_report(pad, q, len);
        }
        if (endpoint == 0)
            p->setup_pending = 0;
        moved = len;
    }

    /* CBP is zero when everything asked for moved, and otherwise points past
     * what did. A driver computes the transferred length from it. */
    wr32(td + 4, (moved >= len) ? 0u : cbp + (uint32_t)moved);
    /* A short IN on a TD that does not allow one (bufferRounding clear) is a
     * data underrun: the endpoint halts and the rest of the chain stays with
     * the driver. Calling it success sends XAPI on to the trailing TDs as if
     * they had been filled. */
    if (dp == TD_DP_IN && moved < len && !(info & TD_SHORT_OK))
        return TD_CC_UNDERRUN;
    return TD_CC_NOERROR;
}

/* Walk the control list once. Returns 1 if anything completed. */
/* Walk one list of endpoint descriptors, moving whatever is queued on each.
 *
 * Shared, because the control list is not the only one that matters: a gamepad
 * delivers its reports on an interrupt endpoint, and those EDs hang off the
 * HCCA interrupt table rather than HcControlHeadED. Walking only the control
 * list enumerates a device perfectly and then never hears from it again. */
/* A TD that did not complete cleanly, and what follows it on the chain:
 * always printed (first 32), since one is rare and says why a driver gave up
 * on an endpoint. Printed before the condition code is written back. */
static void ohci_dump_td(OhciController *hc, uint32_t ed, uint32_t td, uint32_t cc)
{
    static unsigned count;
    uint32_t tail = rd32(ed + 4) & ED_PTR_MASK, t;
    int i;

    if (count++ >= 32)
        return;
    fprintf(stderr, "  [OHCI%d] TD %08X ep %u -> cc %u (ED %08X info %08X, TD info %08X, "
                    "next %08X, ED tail %08X) | driver %08X %08X %08X %08X\n",
            hc->index, td, (rd32(ed) >> 7) & 0xFu, cc, ed, rd32(ed), rd32(td),
            rd32(td + 8), tail, rd32(td + 16), rd32(td + 20), rd32(td + 24), rd32(td + 28));
    t = rd32(td + 8) & ED_PTR_MASK;
    for (i = 0; i < 10 && t && t != tail && bus_ok(t, 16); i++) {
        fprintf(stderr, "  [OHCI%d]   then TD %08X info %08X cbp %08X next %08X be %08X\n",
                hc->index, t, rd32(t), rd32(t + 4), rd32(t + 8), rd32(t + 12));
        t = rd32(t + 8) & ED_PTR_MASK;
    }
    if (tail && bus_ok(tail, 16))
        fprintf(stderr, "  [OHCI%d]   tail TD %08X info %08X cbp %08X next %08X be %08X\n",
                hc->index, tail, rd32(tail), rd32(tail + 4), rd32(tail + 8), rd32(tail + 12));
    fflush(stderr);
}

static int ohci_walk_eds(OhciController *hc, uint32_t ed)
{
    int completed = 0, guard = 0;

    while (bus_ok(ed, 16) && ++guard < 64) {
        uint32_t ed0  = rd32(ed);
        uint32_t tail = rd32(ed + 4) & ED_PTR_MASK;
        uint32_t head = rd32(ed + 8);
        int tguard = 0;

        if (s_trace) {
            static unsigned n;
            if (n++ < 60) {
                fprintf(stderr, "  [OHCI%d] ED %08X info=%08X head=%08X "
                                "tail=%08X next=%08X\n", hc->index, ed, ed0,
                        head, tail, rd32(ed + 12));
                fflush(stderr);
            }
        }
        if (ed0 & ED_SKIP) { ed = rd32(ed + 12) & ED_PTR_MASK; continue; }
        if (head & ED_HEAD_HALT) { ed = rd32(ed + 12) & ED_PTR_MASK; continue; }

        while ((head & ED_PTR_MASK) != tail
            && bus_ok(head & ED_PTR_MASK, 16) && ++tguard < 64) {
            uint32_t td = head & ED_PTR_MASK;
            uint32_t next = rd32(td + 8) & ED_PTR_MASK;
            uint32_t cc = ohci_do_td(hc, ed0, td);

            if (cc != TD_CC_NOERROR)
                ohci_dump_td(hc, ed, td, cc);
            /* Report the outcome where the driver reads it, then put the
             * descriptor on the done queue (HcDoneHead), newest first. */
            wr32(td, (rd32(td) & 0x0FFFFFFFu) | (cc << 28));
            ohci_done_push(&hc->reg[HcDoneHead / 4], td, wr32);
            completed++;

            head = next | (head & ED_HEAD_TOGGLE);
            if (cc != TD_CC_NOERROR) {
                head |= ED_HEAD_HALT;       /* a stall halts the endpoint */
                break;
            }
        }
        wr32(ed + 8, head);
        ed = rd32(ed + 12) & ED_PTR_MASK;
    }

    return completed;
}

/* Hand the done queue to the driver, if it has taken the last one.
 *
 * HccaDoneHead belongs to the driver from the moment WDH is set until it
 * clears it, so whatever completes meanwhile stays in HcDoneHead and goes out
 * on a later pass (the thread loop tries every tick). Writing over a list the
 * driver has not taken makes it walk, and free, the same TDs twice. */
static void ohci_publish_done(OhciController *hc)
{
    uint32_t held = hc->reg[HcDoneHead / 4];
    uint32_t hcca = hc->reg[HcHCCA / 4];

    if (!ohci_done_publish(&hc->reg[HcDoneHead / 4],
                           &hc->reg[HcInterruptStatus / 4], hcca, wr32))
        return;
    if (s_trace) {
        static unsigned n;
        if (n++ < 40) {
            uint32_t t = held;
            int i;
            fprintf(stderr, "  [OHCI%d] done queue published, newest first:", hc->index);
            for (i = 0; i < 12 && t; i++, t = rd32(t + 8) & ED_PTR_MASK)
                fprintf(stderr, " td=%08X", t);
            fprintf(stderr, "%s\n", t ? " (list continues)" : "");
            fflush(stderr);
        }
    }
}

static int ohci_run_control_list(OhciController *hc)
{
    int completed = ohci_walk_eds(hc, hc->reg[HcControlHeadED / 4] & ED_PTR_MASK);

    if (completed)
        ohci_publish_done(hc);
    return completed;
}

/* The periodic list for the current frame.
 *
 * The HCCA opens with 32 ED pointers, one per frame slot, and the controller
 * services the one the frame number selects. An interrupt endpoint polled
 * every 4 ms appears in several slots, so cycling through them the way the
 * frame counter does is what makes its transfers happen at all. */
static int ohci_run_periodic_list(OhciController *hc)
{
    uint32_t hcca = hc->reg[HcHCCA / 4];
    uint32_t slot, ed;
    int completed;

    if (!hcca)
        return 0;
    /* Every slot, not the one the frame counter happens to land on.
     *
     * A tick covers twenty frames, and stepping the counter by twenty means
     * only slots that are multiples of four are ever selected -- gcd(20,32)
     * is 4, so twenty-four of the thirty-two are never looked at. An
     * interrupt endpoint that lands in one of those is polled by the driver
     * and serviced by nobody. Sweeping all of them costs a guest read per
     * slot and cannot miss. */
    completed = 0;
    for (slot = 0; slot < 32u; slot++) {
        ed = rd32(hcca + slot * 4u) & ED_PTR_MASK;
        if (!ed)
            continue;
        /* The first interrupt endpoint the driver publishes is the one the
         * input reports ride on, so say so once: an enumerated pad whose
         * table stays empty is a pad nobody opened, which is a different
         * problem from a pad nobody serviced. */
        if (!hc->periodic_seen) {
            hc->periodic_seen = 1;
            fprintf(stderr, "  [OHCI%d] periodic slot %u -> ED %08X "
                    "info=%08X\n", hc->index, slot, ed, rd32(ed));
            fflush(stderr);
        }
        completed += ohci_walk_eds(hc, ed);
    }
    if (completed)
        ohci_publish_done(hc);
    return completed;
}

/* ---- raising an interrupt --------------------------------------------- */

/* Call the title's ISR on this thread, with a guest stack under it.
 *
 * BOOLEAN ServiceRoutine(PKINTERRUPT Interrupt, PVOID ServiceContext), stdcall,
 * so the two arguments go on the stack right to left with a return address on
 * top. The sentinel is what the routine pops on the way out; nothing jumps to
 * it, and a recognisable value beats a real address if it ever shows up in a
 * report.
 *
 * Returns what the routine returned: an ISR that does not claim the interrupt
 * returns FALSE, and that is worth seeing rather than assuming.
 */
static int ohci_call_isr(OhciController *hc)
{
    uint32_t kinterrupt = xbox_GetConnectedInterrupt(OHCI_VECTOR);
    uint32_t routine, context;
    recomp_func_t fn;
    uint8_t *mem;
    int slot;

    if (!kinterrupt)
        return -1;                      /* nothing connected yet            */

    mem     = (uint8_t *)xbox_GetMemoryOffset();
    routine = *(uint32_t *)(mem + kinterrupt + 0);
    context = *(uint32_t *)(mem + kinterrupt + 4);
    if (!routine)
        return -1;

    /* Which routine runs with which context, said once per change: a
     * context whose first word is not a controller base is what a driver's
     * ISR faults on. */
    {
        static uint32_t prev_context, last_word;
        static int said;
        uint32_t word = guest_ok(context, 4) ? *(uint32_t *)(mem + context) : 0;
        if (!said || context != prev_context || word != last_word) {
            said = 1;
            prev_context = context;
            last_word = word;
            fprintf(stderr, "  [OHCI%d] guest ISR fn=0x%08X ctx=0x%08X (first word 0x%08X), "
                            "interrupt object 0x%08X\n", hc->index, routine, context, word, kinterrupt);
            fflush(stderr);
        }
    }
    fn = recomp_lookup(routine);
    if (!fn) {
        fprintf(stderr, "  [OHCI%d] guest ISR fn=0x%08X is not in the lifted code; not called\n",
                hc->index, routine);
        fflush(stderr);
        return -1;
    }

    /* One slice for the life of the raise. Sixteen exist and this takes one
     * only while the routine runs, so a title using them for its own workers
     * is not starved by a controller that interrupts. */
    slot = xbox_worker_stack_alloc();
    if (slot < 0) {
        fprintf(stderr, "  [OHCI%d] guest ISR not called: every worker slot is in use\n", hc->index);
        fflush(stderr);
        return -1;
    }

    {
        static int prev_slice = -1;
        if (slot != prev_slice) {
            prev_slice = slot;
            fprintf(stderr, "  [OHCI%d] guest ISR now uses worker slot %d (esp=0x%08X)\n",
                    hc->index, slot, (uint32_t)XBOX_WORKER_STACK_TOP(slot));
            fflush(stderr);
        }
    }

    g_esp = XBOX_WORKER_STACK_TOP(slot);
    g_eax = g_ecx = g_edx = g_ebx = g_esi = g_edi = 0;

    g_esp -= 4; *(uint32_t *)(mem + g_esp) = context;      /* arg 2 */
    g_esp -= 4; *(uint32_t *)(mem + g_esp) = kinterrupt;   /* arg 1 */
    g_esp -= 4; *(uint32_t *)(mem + g_esp) = 0xDEADBEEFu;  /* return address */

    xbox_gil_isr_begin();
    fn();
    xbox_gil_isr_end();

    xbox_worker_stack_free(slot);
    return (int)(g_eax & 1u);
}

/* Set the status bits and, if the driver has unmasked them, call the ISR.
 *
 * MIE is the master enable and HcInterruptEnable is the per-source mask; a
 * controller that interrupts through either of those while they are clear is
 * a controller the driver has every right to be confused by.
 */
static void ohci_raise(OhciController *hc, uint32_t source)
{
    uint32_t enable = hc->reg[HcInterruptEnable / 4];
    int claimed;

    ohci_reg_set(&hc->reg[HcInterruptStatus / 4], source);

    if (!(enable & INTR_MIE) || !(enable & source))
        return;

    claimed = ohci_call_isr(hc);
    if (claimed >= 0)
        xbox_DpcQueueKick();            /* the completion DPC it queued runs now */
    if (s_trace || claimed >= 0) {
        static unsigned n;
        if (n++ < 20) {
            fprintf(stderr, "  [OHCI%d] interrupt status bits %08X: guest ISR %s\n",
                    hc->index, source,
                    claimed < 0 ? "unavailable" :
                    claimed ? "handled them" : "returned FALSE");
            fflush(stderr);
        }
    }
}

/* ---- bring-up ---------------------------------------------------------- */

static void ohci_reset(OhciController *hc, uint32_t base, int index)
{
    memset(hc, 0, sizeof *hc);
    hc->base  = base;
    hc->index = index;

    hc->reg[HcRevision / 4]       = 0x00000010u;   /* OHCI 1.0             */
    hc->reg[HcFmInterval / 4]     = 0x27782EDFu;   /* 11999, FSMPS default */
    hc->reg[HcPeriodicStart / 4]  = 0x00003E67u;   /* 90% of the frame     */
    hc->reg[HcLSThreshold / 4]    = 0x00000628u;

    /* Root hub: OHCI_PORTS downstream, ports always powered, no over-current
     * reporting. NoPowerSwitching keeps a driver from waiting on a power-on
     * sequence that has nothing to switch. */
    hc->reg[HcRhDescriptorA / 4]  = (uint32_t)s_ndp | (1u << 9);
    hc->reg[HcRhDescriptorB / 4]  = 0x00000000u;
    hc->reg[HcRhStatus / 4]       = 0x00000000u;

    /* Ports powered and empty. The gamepad is not here yet, deliberately.
     *
     * Presenting it as already connected does not work, and the reason is
     * worth keeping: the driver scans the root hub itself during bring-up,
     * sees the connect-status-change bit, clears it, and by the time it
     * unmasks the root hub interrupt there is no change left to report. The
     * pending status bit does not survive either, because the driver resets
     * the controller first and a reset clears interrupt status -- both of
     * those are correct behaviour, and between them a device that was always
     * there is a device that never arrives.
     *
     * A console detects the port change after the controller is running, so
     * that is what the controller thread does: it waits for operational with
     * the interrupt unmasked, and only then plugs the device in. */
    /* Every port the descriptor claims, not the first two.
     *
     * A root hub that reports four downstream ports and powers two has two
     * ports a driver will skip: no PortPowerStatus is an unpowered socket,
     * and nothing is expected to arrive on one. That made a device placed on
     * port 3 invisible, which read as "the driver only scans two ports" and
     * is really "we only powered two". */
    {
        unsigned p;
        for (p = 0; p < 4u; p++)
            hc->reg[(HcRhPortStatus1 + p * 4) / 4] =
                (p < s_ndp) ? PORT_PPS : 0u;
    }
}

/* The controller, running on its own thread.
 *
 * It has to be its own thread for a reason that is easy to get wrong: the
 * guest register file is thread-local, so setting g_esp to a worker stack on
 * the guest's thread would overwrite the guest's own stack pointer mid-call.
 * A separate thread has its own copy, and it also happens to be what the
 * hardware does -- an interrupt arrives when the controller decides, not when
 * the driver next reads a register.
 *
 * ponytail: one delivery, of the root hub status change that is already
 * pending from bring-up. There is nothing behind it yet -- no descriptor list
 * walking, so an enumeration attempt has nothing to answer it -- and the point
 * of this delivery is to find out what the driver does when it finally gets
 * the interrupt it has been waiting for. Repeat delivery and the transfer
 * lists come after that answer, not before it.
 */
/* Plug pad `pad` into its root hub port, or pull it out, as a hot plug on a
 * console: the device starts over from address 0 and the driver hears of it
 * through a connect change and the root hub status-change interrupt. */
static void pad_plug(OhciController *hc, int pad, int connect)
{
    uint32_t *ps = &hc->reg[(HcRhPortStatus1 + (uint32_t)s_pad[pad].port * 4) / 4];

    usb_gamepad_bus_reset(pad);
    s_pad[pad].setup_pending = 0;
    s_pad[pad].ctrl_len = -1;
    s_pad[pad].ctrl_sent = 0;
    s_pad[pad].plugged = connect;
    if (connect) {
        *ps |= PORT_CCS | PORT_CSC;
    } else {
        if (*ps & PORT_PES)
            *ps |= PORT_PESC;
        *ps &= ~(PORT_CCS | PORT_PES);
        *ps |= PORT_CSC;
    }
    ohci_reg_set(&hc->reg[HcInterruptStatus / 4], INTR_RHSC);
}

static DWORD WINAPI ohci_thread(LPVOID tib)
{
    /* This thread calls recompiled code, so it needs what any thread running
     * recompiled code needs: its own TIB. The guest register set is already
     * thread-local and the ISR gets a worker stack, but fs:[0] is the SEH
     * chain head and fs:[4] reaches the CRT's per-thread data -- and a guest
     * function with an SEH prologue on a thread whose g_fs_base is zero
     * dereferences null before it executes a line of its own body. That is
     * what killed the process here, two interrupts in, with no fault report
     * because the fault was in the runtime rather than in the title.
     *
     * xbox_OhciInit made it and passes its guest address: when this thread
     * first runs is up to the host, and a block taken here would move the
     * title's own by chance. */
    unsigned waited = 0;
    int plugged = 0;
    uint32_t last_status = 0;
    unsigned repeats = 0;
    unsigned held_off = 0;
    int      held_off_warned = 0, held_off_forced = 0;
    unsigned last_ack = 0;
    int      wait_said = 0;
    unsigned hotplug_ticks = 0;
    uint32_t last_hcca = 0;
    ULONGLONG next_tick = GetTickCount64() + OHCI_TICK_MS;
    int retry_soon = 0;
    int periodic_owed = 0;              /* a tick's periodic list not run yet (WDH was set) */

    xbox_guest_pin(1);                  /* an interrupt: on the guest core   */
    g_fs_base = (uint32_t)(uintptr_t)tib;

    for (;;) {
        OhciController *hc = &s_hc[s_device_hc];
        uint32_t control, enable, status;

        int tick;

        /* A tick every OHCI_TICK_MS: the frame clock, the periodic list and every count below are per tick. Between
         * ticks a pass comes when the driver hands over work (s_hc_wake) or, 1 ms on, to retry an interrupt held
         * back by the guest's IRQL; such a pass runs the control and bulk lists and delivers, nothing else. */
        {
            ULONGLONG now = GetTickCount64();
            DWORD wait = now >= next_tick ? 0 : (DWORD)(next_tick - now);
            if (retry_soon && wait > 1)
                wait = 1;
            WaitForSingleObject(s_hc_wake, wait);
            now = GetTickCount64();
            tick = now >= next_tick;
            if (tick) {
                next_tick = now - next_tick >= OHCI_TICK_MS ? now + OHCI_TICK_MS : next_tick + OHCI_TICK_MS;
                periodic_owed = 1;
            }
        }
        retry_soon = 0;
        control = hc->reg[HcControl / 4];
        enable  = hc->reg[HcInterruptEnable / 4];

        /* Operational is HCFS == 10b in bits 7:6. Interrupting a controller
         * the driver has not started yet is not a test of anything. */
        if ((control & 0xC0u) != 0x80u) {
            /* No deadline: a slow disk can hold the title's USB bring-up
             * past any guess, and giving up means no pad for the session. */
            if (tick && ++waited == 30000u / OHCI_TICK_MS && !wait_said) {
                wait_said = 1;
                fprintf(stderr, "  [OHCI%d] not started after 30 s; still waiting\n",
                        hc->index);
                fflush(stderr);
            }
            continue;
        }
        if (!(enable & INTR_MIE))
            continue;
        if (!tick)
            goto lists;

        /* Plug the device in once, after the driver is running and listening.
         * Presenting it earlier does not work: the driver clears the connect
         * change during its own bring-up scan, and a reset clears interrupt
         * status, so a device that was always there is one that never
         * arrives. */
        if (!plugged && (enable & INTR_RHSC)) {
            /* Pad 1, on the port RECOMP_USB_PORT chose (see xbox_OhciInit):
             * which port decides the controller slot XAPI gives it. */
            pad_plug(hc, 0, 1);
            plugged = 1;
            fprintf(stderr, "  [OHCI%d] operational after %u ms; device "
                            "arriving on port %d\n", hc->index, waited * OHCI_TICK_MS,
                    s_pad[0].port + 1);
            fflush(stderr);
        }

        /* The other pads follow the host's pads, checked four times a second.
         * Only once pad 1 has an address: the driver enumerates one device at
         * a time, as after a real hot plug. */
        if (plugged && s_npads > 1 && usb_gamepad_address(0) != 0
                && ++hotplug_ticks >= 250u / OHCI_TICK_MS) {
            int d;
            hotplug_ticks = 0;
            for (d = 1; d < s_npads; d++) {
                int present = usb_gamepad_present(d);
                if (present == s_pad[d].plugged)
                    continue;
                pad_plug(hc, d, present);
                fprintf(stderr, "  [OHCI%d] pad %d %s port %d\n", hc->index, d + 1,
                        present ? "plugged into" : "unplugged from", s_pad[d].port + 1);
                fflush(stderr);
            }
        }

        if (hc->reg[HcHCCA / 4] != last_hcca) {
            last_hcca = hc->reg[HcHCCA / 4];
            fprintf(stderr, "  [OHCI%d] guest programmed HcHCCA=0x%08X (HcControlHeadED=0x%08X)\n",
                    hc->index, last_hcca, hc->reg[HcControlHeadED / 4]);
            fflush(stderr);
        }

        /* The frame clock.
         *
         * INTR_SF was defined and never raised, and HcFmNumber only moved when
         * something read it. That is enough for a driver that polls, and not
         * enough for one that waits: USB enumeration is full of delays counted
         * in frames -- the recovery time after SET_ADDRESS is the first -- and
         * the Xbox stack enables StartOfFrame precisely to count them. Without
         * a frame ever starting, enumeration stops one transfer past
         * SET_ADDRESS with the driver waiting for time to pass.
         *
         * Twenty frames a tick because a frame is 1 ms and this loop sleeps
         * 20. The count is what drivers compare; the rate is what they feel,
         * and both are closer to right this way than a counter that never
         * moves. */
        {
            uint32_t hcca = hc->reg[HcHCCA / 4];

            hc->reg[HcFmNumber / 4] =
                (hc->reg[HcFmNumber / 4] + OHCI_TICK_MS) & 0xFFFFu;
            /* HccaFrameNumber is 16 bits at +0x80 with a pad above it that the
             * controller zeroes, so a dword write is what hardware does. */
            if (hcca)
                wr32(hcca + 0x80, hc->reg[HcFmNumber / 4]);
            ohci_reg_set(&hc->reg[HcInterruptStatus / 4], INTR_SF);
        }

    lists:

        /* Be the bus master. ControlListEnable in HcControl says the driver
         * wants the list walked; ControlListFilled says it has put something
         * on it. Walking on the tick rather than only when CLF is written
         * costs a read of a guest dword and means a descriptor queued without
         * rewriting CLF is still moved -- which is legal, and drivers do it. */
        /* Not while the driver still owes us an acknowledgement.
         *
         * HccaDoneHead belongs to the driver from the moment WDH is set
         * until it clears it. Writing a second done list over the first
         * loses every descriptor on it -- the driver walks a chain whose
         * links now point into the new list, and the structures it keeps
         * alongside go with it. At a twenty-millisecond tick that overlap
         * was rare enough to look like bad luck; at four it corrupted the
         * host controller's pending list within a second or two of the
         * gamepad's reports starting. Leaving the descriptors on their
         * endpoints for another pass costs a few milliseconds of latency
         * and is what the controller is specified to do. */
        if (hc->reg[HcInterruptStatus / 4] & INTR_WDH)
            goto deliver;

        /* PeriodicListEnable, bit 2 of HcControl. Once per tick, the interrupt endpoints' rate: on the tick, or on
         * the first pass after it that finds the last done list acknowledged, so control traffic cannot starve it. */
        if (periodic_owed && (control & 0x04u)) {
            periodic_owed = 0;
            if (!hc->ple_seen) {
                hc->ple_seen = 1;
                fprintf(stderr, "  [OHCI%d] periodic list enabled "
                        "(HcControl=%08X HCCA=%08X)\n",
                        hc->index, control, hc->reg[HcHCCA / 4]);
                fflush(stderr);
            }
            ohci_run_periodic_list(hc);
        }

        /* BulkListEnable, bit 5. Nothing on this device uses bulk, but the
         * list is walked the same way and a driver that puts a transfer
         * there is owed the same service. */
        if ((control & 0x20u)
         && bus_ok(hc->reg[HcBulkHeadED / 4] & ED_PTR_MASK, 16)) {
            if (ohci_walk_eds(hc, hc->reg[HcBulkHeadED / 4] & ED_PTR_MASK)) {
                ohci_publish_done(hc);
                hc->reg[HcCommandStatus / 4] &= ~0x04u;   /* BLF consumed */
            }
        }

        if ((control & 0x10u)
         && bus_ok(hc->reg[HcControlHeadED / 4] & ED_PTR_MASK, 16)) {
            if (ohci_run_control_list(hc))
                hc->reg[HcCommandStatus / 4] &= ~0x02u;   /* CLF consumed */
        }

        /* Level-triggered, which is what OHCI is: while an enabled source is
         * set, the line is asserted. The handler clears the status bit, so
         * this stops on its own -- and if it ever does not, the cap below says
         * so rather than spinning the ISR forever. */
    deliver:
        /* A list held back while WDH was set goes out once the driver has
         * acknowledged the last one. */
        ohci_publish_done(hc);
        status = hc->reg[HcInterruptStatus / 4] & enable & 0x7Fu;
        if (!status)
            continue;

        /* Bounded, because the mask is a model and not the hardware.
         *
         * The depth is a count of raise/lower pairs across every thread, and
         * one unmatched raise anywhere leaves the gate shut for the rest of
         * the run -- which is how this first showed up: no interrupt was ever
         * delivered and enumeration stopped at two empty control EDs. Real
         * hardware is never masked for 80 ms, so past that the line is
         * asserted anyway. The common case still holds the ISR out of the
         * guest's critical section; the pathological case costs a delay
         * instead of the device. */
        if (xbox_IrqlBlocksInterrupts() && (held_off += (unsigned)tick) <= OHCI_IRQ_HOLDOFF) {
            retry_soon = 1;
            if (!held_off_warned) {
                held_off_warned = 1;
                fprintf(stderr, "  [OHCI%d] irq held off by guest IRQL "
                        "(depth %d, status=0x%02X)\n",
                        hc->index, xbox_IrqlRaisedCount(), status);
                fflush(stderr);
            }
            continue;
        }
        if (held_off > OHCI_IRQ_HOLDOFF && !held_off_forced) {
            held_off_forced = 1;
            fprintf(stderr, "  [OHCI%d] guest IRQL never dropped (depth %d); "
                    "delivering anyway\n", hc->index, xbox_IrqlRaisedCount());
            fflush(stderr);
        }
        held_off = 0;

        /* A stuck source is one the handler never clears. Repeating the
         * same status value is not that.
         *
         * This counted deliveries of an unchanged status and gave up at
         * 200, and a working gamepad trips that in two seconds: the pad
         * reports at 100 Hz, every report completes a transfer descriptor,
         * every completion raises WritebackDoneHead, and every one of them
         * is the same status value. The driver was acknowledging each one
         * -- 141 writes to HcInterruptStatus in the run this was found on
         * -- and the count climbed anyway, because nothing reset it.
         *
         * What distinguishes the two is whether the driver wrote the
         * register at all between one delivery and the next. */
        /* Per tick, as before passes between ticks came: those follow a write of the driver's own. */
        if (status == last_status && hc->ack_seq == last_ack) {
            if (tick && ++repeats > 200) {
                fprintf(stderr, "  [OHCI%d] status %08X delivered 200 times "
                                "with no acknowledgement; stopping\n",
                        hc->index, status);
                fflush(stderr);
                break;
            }
        } else {
            last_status = status;
            last_ack    = hc->ack_seq;
            repeats     = 0;
        }
        ohci_raise(hc, status);
    }
    return 0;
}

void xbox_OhciInit(void)
{
    static int done;

    if (done)
        return;
    done = 1;

    /* Opt-in. Without a descriptor list walker behind it a driver that finds
     * a port has nothing to enumerate, so this must not change how a title
     * behaves until the rest of it exists. */
    if (!getenv("RECOMP_USB"))
        return;

    s_enabled = 1;
    s_trace   = getenv("RECOMP_USB_TRACE") != NULL;
    {
        const char *hcspec = getenv("RECOMP_USB_HC");
        const char *ndpspec = getenv("RECOMP_USB_NDP");
        s_device_hc = (hcspec && atoi(hcspec) == 1) ? 1 : 0;
        if (ndpspec) {
            int n = atoi(ndpspec);
            if (n >= 1 && n <= 4) s_ndp = (unsigned)n;
        }
    }
    /* Root ports for the pads (RECOMP_USB_PORT, RECOMP_USB_PORT2,
     * RECOMP_USB_PADS): the port decides the slot XAPI gives a pad. */
    {
        int plan[USB_GAMEPAD_MAX];
        int k;

        s_npads = ohci_plan_pad_ports(getenv("RECOMP_USB_PORT"), getenv("RECOMP_USB_PORT2"),
                                      getenv("RECOMP_USB_PADS"), s_ndp, plan);
        for (k = 0; k < USB_GAMEPAD_MAX; k++) {
            s_pad[k].port = plan[k];
            s_pad[k].ctrl_len = -1;
        }
    }
    ohci_reset(&s_hc[0], XBOX_OHCI0_BASE, 0);
    ohci_reset(&s_hc[1], XBOX_OHCI1_BASE, 1);

#if defined(_WIN32)
    /* The registers have to fault to be answered. The MCPX aperture is mapped
     * as plain committed memory, so both blocks are made inaccessible here and
     * the title's VEH routes the faults back to xbox_OhciHandleMmio.
     *
     * A failed protect switches the model off rather than leaving it half on:
     * a controller whose registers read as zero out of RAM is exactly the
     * situation this exists to end, and it would look identical. */
    {
        ptrdiff_t off = xbox_GetMemoryOffset();
        int i;

        if (!off) {
            s_enabled = 0;
            fprintf(stderr, "  OHCI: guest memory not mapped yet; disabled\n");
            return;
        }
        for (i = 0; i < 2; i++) {
            DWORD old_protect;
            LPVOID at = (LPVOID)((uintptr_t)off + s_hc[i].base);
            if (!VirtualProtect(at, XBOX_OHCI_SIZE, PAGE_NOACCESS,
                                &old_protect)) {
                s_enabled = 0;
                fprintf(stderr, "  OHCI: cannot trap 0x%08X (error %lu); "
                                "disabled\n", s_hc[i].base, GetLastError());
                return;
            }
        }
    }
#endif

#if !defined(_WIN32)
    /* Elsewhere nothing faults: the title's XPP code is lifted with
     * --mmio-sections (tools/regen.sh), so its register accesses call the
     * runtime's MMIO accessors, which route the two blocks here. */
    {
        int i;
        for (i = 0; i < 2; i++)
            if (xbox_MmioRegister(s_hc[i].base, s_hc[i].base + XBOX_OHCI_SIZE,
                                  ohci_mmio_read, ohci_mmio_write, &s_hc[i]) != 0) {
                s_enabled = 0;
                fprintf(stderr, "  OHCI: no MMIO route for 0x%08X; disabled\n",
                        s_hc[i].base);
                return;
            }
    }
#endif

    fprintf(stderr, "  OHCI: two controllers at 0x%08X and 0x%08X, "
                    "%u ports each, %d pad(s) on HC%d\n",
            XBOX_OHCI0_BASE, XBOX_OHCI1_BASE, s_ndp, s_npads, s_device_hc);
    fflush(stderr);

    s_hc_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    {
        uint32_t tib = xbox_AllocThreadTib();
        HANDLE th = tib ? CreateThread(NULL, 0, ohci_thread, (LPVOID)(uintptr_t)tib, 0, NULL) : NULL;
        if (th) {
            CloseHandle(th);
        } else {
            fprintf(stderr, "  [OHCI0] no %s for the controller thread; "
                            "not delivering interrupts\n", tib ? "host thread" : "TIB");
            fflush(stderr);
            xbox_HeapFree(tib);         /* nothing for 0 */
            CloseHandle(s_hc_wake);
            s_hc_wake = NULL;
        }
    }
}

static OhciController *hc_for(uint32_t va)
{
    int i;

    if (!s_enabled)
        return NULL;
    for (i = 0; i < 2; i++)
        if (va >= s_hc[i].base && va < s_hc[i].base + XBOX_OHCI_SIZE)
            return &s_hc[i];
    return NULL;
}

int xbox_OhciOwnsAddress(uint32_t xbox_va)
{
    return hc_for(xbox_va) != NULL;
}

int xbox_OhciHandleMmio(void *ctx, uint32_t xbox_va)
{
#if defined(_WIN32)
    OhciController *hc = hc_for(xbox_va);
    int ok;

    if (!hc)
        return 0;
    ok = mmio_emulate((PCONTEXT)ctx, xbox_va - hc->base, hc,
                      ohci_read, ohci_write);
    if (!ok && hc->decode_fail++ < 20) {
        const uint8_t *ip = (const uint8_t *)((PCONTEXT)ctx)->Rip;
        fprintf(stderr, "  [OHCI%d] undecoded access at +0x%03X: "
                        "%02X %02X %02X %02X %02X %02X\n",
                hc->index, xbox_va - hc->base,
                ip[0], ip[1], ip[2], ip[3], ip[4], ip[5]);
        fflush(stderr);
    }
    return ok;
#else
    (void)ctx; (void)xbox_va;
    return 0;
#endif
}

void xbox_OhciReport(void)
{
    int i;

    if (!s_enabled)
        return;
    for (i = 0; i < 2; i++)
        fprintf(stderr, "  [OHCI%d] %u reads, %u writes, %u undecoded; "
                        "HcControl=%08X HcIntStatus=%08X port1=%08X\n",
                i, s_hc[i].reads, s_hc[i].writes, s_hc[i].decode_fail,
                s_hc[i].reg[HcControl / 4],
                s_hc[i].reg[HcInterruptStatus / 4],
                s_hc[i].reg[HcRhPortStatus1 / 4]);
    fflush(stderr);
}
