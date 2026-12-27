/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * xdk_hooks.c -- see xdk_hooks.h. Each body was first written for this project's NFS Underground ports and is the
 * same here; what changed is that the addresses come from the game. */
#define RECOMP_GENERATED_CODE 1   /* the register names (eax, esp, ...) as in a game's hooks.c */
#include "xdk/xdk_hooks.h"
#include "xdk/host_fiber.h"
#include "xdk/xapi_devices.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "recomp_types.h"
#include "common/game_api.h"
#include "kernel/nv2a_backend.h"
#include "kernel/xbox_memory_layout.h"
#include "kernel/video_gamma.h"

int  xbox_gil_suspend(void);
void xbox_gil_resume(int depth);
typedef uint8_t KIRQL;
KIRQL xbox_CurrentIrql(void);
KIRQL xbox_KfRaiseIrql(KIRQL new_irql);
void  xbox_KfLowerIrql(KIRQL new_irql);
void nv2a_pb_flip_retired(unsigned n);
void nv2a_pb_trap_lock(void);
void nv2a_pb_trap_unlock(void);
void nv2a_pb_trap_taken(void);
void nv2a_mtl_shot(const char *stem);
void nv2a_mtl_shot_after(const char *stem, uint32_t next_fence);

#define NV2A            0xFD000000u
#define PGRAPH_NSOURCE  (NV2A + 0x400108u)
#define PGRAPH_TRAP_ADR (NV2A + 0x400704u)
#define PGRAPH_TRAP_DAT (NV2A + 0x400708u)
#define AC97_BASE       0xFEC00000u

/* The C runtime's memmove (memcpy is the same code). For overlapping copies and the last bytes it jumps through a
 * table by a register value, which the translation cannot follow; one native memmove replaces it. cdecl (dst, src,
 * count), returns dst; esi and edi keep their values. */
void xdk_memmove_cdecl(void)
{
    uint32_t dst = MEM32(esp + 4), src = MEM32(esp + 8), count = MEM32(esp + 12);
    if (count)
        memmove((uint8_t *)XBOX_PTR(dst), (uint8_t *)XBOX_PTR(src), count);
    eax = dst;
    esp += 4;
}

static uint32_t s_device_ptr;   /* XdkAddrs d3d_device_ptr, from the first fence wait on (guest threads) */

/* D3D's fence numbers grow by 2 with each fence it writes; +0x2C holds the next one. */
void xdk_d3d_shot(const char *stem)
{
    uint32_t dev = s_device_ptr ? MEM32(s_device_ptr) : 0;
    if (dev)
        nv2a_mtl_shot_after(stem, MEM32(dev + 0x2C));
    else
        nv2a_mtl_shot(stem);
}

void xdk_d3d_frame_end(void)
{
    uint32_t dev = s_device_ptr ? MEM32(s_device_ptr) : 0;
    xbox_video_frame_end(dev != 0, dev ? MEM32(dev + 0x2C) : 0);
}

/* The two ways to wait for a fence. `dev` is the D3D device, 0 before it exists; it keeps the guest address of the
 * GPU's semaphore at +0x30. */
typedef void FenceWait(uint32_t dev, void (*gen)(void));

static uint32_t device_semaphore(uint32_t dev)
{
    return dev ? MEM32(dev + 0x30) : 0;
}

/* The command executor writes the fences, so it has to know where. The exchange lets only one of several threads that
 * come with a new address report it. */
static void report_semaphore(uint32_t va)
{
    static uint32_t reported;

    if (__atomic_exchange_n(&reported, va, __ATOMIC_ACQ_REL) == va)
        return;
    fprintf(stderr, "[xdk] fences go to guest address 0x%08X\n", va);
    nv2a_pb_set_semaphore_target(va);
}

/* The lifted body waits and pops its arguments. */
static void fence_wait_executor(uint32_t dev, void (*gen)(void))
{
    uint32_t va = device_semaphore(dev);

    if (va)                         /* 0: not known yet, the one reported last stays */
        report_semaphore(va);
    gen();
}

/* Nothing executes GPU commands and no fence would ever arrive: the GPU counts as caught up. Returns 0, stdcall. */
static void fence_wait_none(uint32_t dev, void (*gen)(void))
{
    uint32_t va = device_semaphore(dev);

    (void)gen;
    if (va)
        MEM32(va) = MEM32(dev + 0x2C);
    eax = 0;
    esp += 12;                      /* the return address and both arguments */
}

/* D3D's wait for a fence: stdcall, two arguments. The environment picks the way at the first call. */
void xdk_d3d_fence(const XdkAddrs *a, void (*gen)(void))
{
    static FenceWait *wait_for_fence;

    if (!wait_for_fence)
        wait_for_fence = getenv("RECOMP_PB_EXEC") ? fence_wait_executor : fence_wait_none;
    s_device_ptr = a->d3d_device_ptr;
    wait_for_fence(MEM32(a->d3d_device_ptr), gen);
}

/* On the Xbox the vblank and PGRAPH handlers never interleave: both run at DISPATCH_LEVEL. Here the timer thread and
 * the game thread can both reach them, so the IRQL is raised around them; the guest lock is released while raising,
 * or it deadlocks against the timer thread. Both are thiscall on the D3D block, whose +0x1BC counts retired flips;
 * it is read only after raising, or a retire by the other handler is counted twice. */
typedef struct { int raised; KIRQL old; } IrqlRaise;

static IrqlRaise irql_enter(void)
{
    IrqlRaise r = { 0, 0 };
    if (xbox_CurrentIrql() < 2) {
        int depth = xbox_gil_suspend();
        r.old = xbox_KfRaiseIrql(2);
        r.raised = 1;
        xbox_gil_resume(depth);
    }
    return r;
}

static void irql_leave(IrqlRaise r)
{
    if (r.raised)
        xbox_KfLowerIrql(r.old);
}

void xdk_d3d_vblank(void (*gen)(void))
{
    uint32_t blk = ecx, before;
    IrqlRaise r = irql_enter();

    before = MEM32(blk + 0x1BC);
    if (game_steplock_on())
        game_steplock_vblank();
    xbox_Nv2aVblankTaken();
    ecx = blk;
    gen();
    nv2a_pb_flip_retired(MEM32(blk + 0x1BC) - before);
    irql_leave(r);
}

/* Flip interval. D3D Present arrives as a NOP software method: address low half 0x0100, data (interval << 5) | 1,
 * interval 1/2/3 = 1/2/4 vblanks. With a step lock the game's pacing chooses each flip. */
static void pace_flip(void)
{
    uint32_t data = MEM32(PGRAPH_TRAP_DAT);
    if (game_steplock_on() && (data & 0x1F) == 1) {
        unsigned field = game_steplock_flip((data >> 5) & 7);
        MEM32(PGRAPH_TRAP_DAT) = (data & ~0xE0u) | (field << 5);
    }
}

void xdk_d3d_pgraph(void (*gen)(void))
{
    uint32_t blk = ecx, before, source;
    IrqlRaise r = irql_enter();

    nv2a_pb_trap_lock();
    before = MEM32(blk + 0x1BC);
    source = MEM32(PGRAPH_NSOURCE);
    if (source && (MEM32(PGRAPH_TRAP_ADR) & 0xFFFF) == 0x0100)
        pace_flip();
    ecx = blk;
    gen();
    nv2a_pb_flip_retired(MEM32(blk + 0x1BC) - before);
    if (source)
        nv2a_pb_trap_taken();
    nv2a_pb_trap_unlock();
    irql_leave(r);
}

/* thiscall. The lifted body posts a command at scratch+0x810 and waits for the DSP to clear it; there is no DSP, so
 * that word is registered with the runtime, which completes it. scratch = [[[ecx+8]+0x10]]. */
void xdk_dsound_dsp_post(void (*gen)(void))
{
    uint32_t obj = ecx, scratch = 0, p = obj ? MEM32(obj + 8) : 0;

    if (p && (p = MEM32(p + 0x10)))
        scratch = MEM32(p);
    if (scratch)
        xbox_ApuDspAckWord(scratch + 0x810);
    ecx = obj;
    gen();
}

/* AC'97 channel reset, thiscall, no arguments. The original sets the reset bit (RR, bit 1) in the channel's NABM
 * control byte and then spins on a copy of it the compiler loaded once; here the reset completes at once. The rest is
 * the original's sequence, lock calls and register effects included. */
void xdk_ac97_reset(const XdkAddrs *a)
{
    uint32_t channel = ecx, frame, nabm;

    PUSH32(esp, g_ebp);
    frame = esp;
    g_ebp = g_seh_ebp = frame;
    PUSH32(esp, ecx);
    PUSH32(esp, ecx);
    MEM32(frame - 4) = 0;
    PUSH32(esp, esi);
    esi = channel;

    ecx = frame - 8;
    PUSH32(esp, a->ac97_reset_va + a->ac97_ret_lock);
    a->ds_lock();

    nabm = MEM32(a->ac97_nabm_table + 4 * MEM32(channel));
    MMIO_WR8(nabm + AC97_BASE + 0x10Bu, 2);
    MMIO_WR8(nabm + AC97_BASE + 0x10Bu, MMIO_RD8(nabm + AC97_BASE + 0x10Bu) & ~2u);
    eax = nabm;
    ecx = MEM32(channel + 0x1C);
    MMIO_WR32(nabm + AC97_BASE + 0x100u, ecx);
    if (MEM32(channel) == 1) {
        eax = MEM32(channel + 0x28);
        MMIO_WR32(AC97_BASE + 0x17Cu, eax);
    }

    PUSH32(esp, 1);
    PUSH32(esp, 1);
    PUSH32(esp, MEM8(channel + 0x24));
    PUSH32(esp, MEM8(channel + 0x25));
    eax = MEM8(channel + 0x25);
    ecx = channel;
    g_ebp = g_seh_ebp = frame;
    PUSH32(esp, a->ac97_reset_va + a->ac97_ret_rearm);
    a->ac97_rearm();

    ecx = frame - 8;
    g_ebp = g_seh_ebp = frame;
    PUSH32(esp, a->ac97_reset_va + a->ac97_ret_unlock);
    a->ds_unlock();

    POP32(esp, esi);
    esp = frame;
    POP32(esp, g_ebp);   /* leave */
    g_seh_ebp = g_ebp;   /* the frame bridge follows ebp, as after the original's leave */
    esp += 4;
}

/* D3D's DAC palette load (thiscall; stdcall argument: the ramp, red[256], green[256], blue[256]). */
void xdk_d3d_dac_palette(void (*gen)(void))
{
    uint32_t p = MEM32(esp + 4);
    if (p) {
        uint8_t rgb[768];
        for (int i = 0; i < 768; i++)
            rgb[i] = MEM8(p + (uint32_t)i);
        video_gamma_set(video_gamma_is_identity(rgb) ? NULL : rgb);
        fprintf(stderr, "[xdk] DAC palette: r %u/%u/%u g %u/%u/%u b %u/%u/%u (in 0/128/255)\n",
                rgb[0], rgb[128], rgb[255], rgb[256], rgb[384], rgb[511], rgb[512], rgb[640], rgb[767]);
    }
    gen();
}

/* ---- XAPI fibers (xdk_hooks.h) ---- */
static void fiber_start(uint32_t va)
{
    recomp_func_t fn = recomp_lookup(va);
    if (!fn) {
        fprintf(stderr, "[fiber] start address 0x%08X is not lifted code\n", va);
        abort();
    }
    fn();   /* XAPI's thunk: calls the fiber routine, then ends the thread; never comes back here */
    fprintf(stderr, "[fiber] start thunk 0x%08X returned\n", va);
    abort();
}

void xdk_fiber_switch(const XdkAddrs *a, void (*gen)(void))
{
    uint32_t to = MEM32(esp + 4);
    uint32_t slots = MEM32(XBOX_FS_BASE + 4), from;

    from = MEM32(MEM32(slots + MEM32(a->fiber_tls_index) * 4) + 0xC);
    gen();
    /* The lifted body popped the target's ebp into its own local; it is the word under the return address. */
    g_ebp = g_seh_ebp = MEM32(esp - 12);
    /* The guest now runs `to`: its registers and stack are restored and its `ret 4` popped the address it resumes
     * at, 8 bytes below esp. For a fiber that ran before, that is the instruction after its own SwitchToFiber call,
     * whose C frame waits in host_fiber_switch; a new one starts there. */
    if (host_fiber_switch(from, to, fiber_start, MEM32(esp - 8)) != 0)
        abort();
}

void xdk_fiber_delete(void (*gen)(void))
{
    uint32_t fiber = MEM32(esp + 4);
    host_fiber_forget(fiber);   /* first: once the guest has freed it, another thread's new fiber can get its address */
    gen();
}

void xdk_xapi_get_devices(void (*gen)(void))
{
    uint32_t type = MEM32(esp + 4);
    gen();
    xapi_devices_report_again((uint32_t *)XBOX_PTR(type), eax);
}
