/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
/* The front end's idle-voice trap as DirectSound's interrupt routine sees it (apu_core.c, apu_vp.c).
 *
 * When the voice processor meets a voice in a list whose ACTIVE bit is clear, the front end traps on SE2FE_IDLE_VOICE:
 * FECTL goes TRAPPED with trap reason REQUESTED, FEDECMETH/FEDECPARAM hold the method and the voice, and ISTS gets
 * FETINTSTS. DirectSound's ISR reads ISTS, writes it back to acknowledge, and, for FETINTSTS with trap reason
 * REQUESTED, handles FEDECMETH/FEDECPARAM and then sets the front end running again. It never clears the trap reason,
 * so it relies on FETINTSTS being raised once per trap:
 * - the acknowledge must not raise FETINTSTS again while the front end is still trapped: the line would stay up, and
 *   the ISR would run a second time on the stale voice index after its handler freed that voice;
 * - a second idle voice in the same frame must not overwrite the decoded method of a trap still pending: the front end
 *   stops while trapped, and the voice is met again on a later frame.
 * The test includes apu_core.c for update_irq and the register write; the voice processor comes from xbox_apu. */
#define xa2_is_active fake_xa2_is_active
#define xa2_queued fake_xa2_queued
#define xa2_queue_target fake_xa2_queue_target
#include "apu_core.c"
#undef xa2_is_active
#undef xa2_queued
#undef xa2_queue_target

#include <stdio.h>
#include <stdlib.h>

int fake_xa2_is_active(void) { return 0; }
int fake_xa2_queue_target(void) { return 8; }
int fake_xa2_queued(void) { return 0; }

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

enum { RAM = 0x40000, VOICES = 0x10000 };
#define APU_LINE (1u << 5)
uint32_t xbox_irq_pending_mask(void);

static uint8_t *ram;

static uint32_t voice_reg(uint16_t v, uint32_t off) { uint32_t x; memcpy(&x, ram + VOICES + v * NV_PAVS_SIZE + off, 4); return x; }
static void set_voice_reg(uint16_t v, uint32_t off, uint32_t x) { memcpy(ram + VOICES + v * NV_PAVS_SIZE + off, &x, 4); }
static uint16_t next_of(uint16_t v) { return (uint16_t)(voice_reg(v, NV_PAVS_VOICE_TAR_PITCH_LINK) & 0xFFFF); }

/* The 2D list holds the given voices in order, all idle (ACTIVE clear); the other lists are empty. */
static void setup(MCPXAPUState *d, const uint16_t *v, int n)
{
    memset(ram, 0, RAM);
    memset(d->regs, 0, sizeof(d->regs));
    d->set_irq = false;
    d->regs[NV_PAPU_VPVADDR] = VOICES;
    d->regs[NV_PAPU_FETFORCE1] = NV_PAPU_FETFORCE1_SE2FE_IDLE_VOICE;
    d->regs[NV_PAPU_IEN] = NV_PAPU_ISTS_GINTSTS | NV_PAPU_ISTS_FETINTSTS;
    d->regs[NV_PAPU_TVL2D] = n ? v[0] : 0xFFFF;
    d->regs[NV_PAPU_TVL3D] = 0xFFFF;
    d->regs[NV_PAPU_TVLMP] = 0xFFFF;
    for (int i = 0; i < n; i++)
        set_voice_reg(v[i], NV_PAVS_VOICE_TAR_PITCH_LINK, i + 1 < n ? v[i + 1] : 0xFFFF);
    xbox_set_irq_line(5, 0);
}

/* One VP frame and the interrupt update after it, as se_frame does them. */
static void frame(MCPXAPUState *d)
{
    static float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];
    mcpx_apu_vp_frame(d, mixbins);
    if (d->set_irq) {
        d->set_irq = false;
        update_irq(d);
    }
}

static uint16_t handled[16];
static int nhandled;

/* The title's handler for SE2FE_IDLE_VOICE: takes the voice out of the 2D list. */
static void idle_voice(MCPXAPUState *d, uint16_t v)
{
    uint32_t *link = &d->regs[NV_PAPU_TVL2D];
    if (nhandled < 16)
        handled[nhandled++] = v;
    while ((uint16_t)*link != 0xFFFF) {
        uint16_t cur = (uint16_t)*link;
        if (cur == v) {
            if (link == &d->regs[NV_PAPU_TVL2D])
                *link = next_of(cur);
            else
                *link = (*link & 0xFFFF0000u) | next_of(cur);
            return;
        }
        link = (uint32_t *)(ram + VOICES + cur * NV_PAVS_SIZE + NV_PAVS_VOICE_TAR_PITCH_LINK);
    }
}

/* DirectSound's ISR: acknowledge, handle the trap, run the front end again. */
static void isr(MCPXAPUState *d)
{
    uint32_t ists = mcpx_apu_read(d, NV_PAPU_ISTS, 4);
    if (!(ists & NV_PAPU_ISTS_GINTSTS))
        return;
    mcpx_apu_write(d, NV_PAPU_ISTS, ists, 4);
    if (ists & NV_PAPU_ISTS_FETINTSTS) {
        uint32_t fectl = mcpx_apu_read(d, NV_PAPU_FECTL, 4);
        if ((fectl & NV_PAPU_FECTL_FETRAPREASON) == NV_PAPU_FECTL_FETRAPREASON_REQUESTED
            && mcpx_apu_read(d, NV_PAPU_FEDECMETH, 4) == SE2FE_IDLE_VOICE)
            idle_voice(d, (uint16_t)mcpx_apu_read(d, NV_PAPU_FEDECPARAM, 4));
        fectl = mcpx_apu_read(d, NV_PAPU_FECTL, 4);
        mcpx_apu_write(d, NV_PAPU_FECTL, (fectl & ~0x60u) | NV_PAPU_FECTL_FEMETHMODE_HALTED, 4);
        fectl = mcpx_apu_read(d, NV_PAPU_FECTL, 4);
        mcpx_apu_write(d, NV_PAPU_FECTL, fectl & ~NV_PAPU_FECTL_FEMETHMODE, 4);
    }
}

/* The kernel calls the ISR while the line is up (level-triggered); a few passes at most. */
static void deliver(MCPXAPUState *d)
{
    for (int pass = 0; pass < 4 && (xbox_irq_pending_mask() & APU_LINE); pass++)
        isr(d);
}

/* One idle voice: one trap, the ISR handles it once, and the acknowledge leaves the line down. */
static void test_one_trap(MCPXAPUState *d)
{
    const uint16_t v[] = { 0 };
    setup(d, v, 1);
    nhandled = 0;
    frame(d);
    CHECK((d->regs[NV_PAPU_FECTL] & NV_PAPU_FECTL_FEMETHMODE) == NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
    CHECK(d->regs[NV_PAPU_ISTS] & NV_PAPU_ISTS_FETINTSTS);
    CHECK(xbox_irq_pending_mask() & APU_LINE);
    deliver(d);
    CHECK(nhandled == 1 && handled[0] == 0);
    CHECK(!(xbox_irq_pending_mask() & APU_LINE));
    CHECK(!(d->regs[NV_PAPU_ISTS] & NV_PAPU_ISTS_FETINTSTS));
    CHECK((d->regs[NV_PAPU_FECTL] & NV_PAPU_FECTL_FEMETHMODE) == NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING);
    frame(d);   /* the list is empty now: no trap */
    CHECK(!(xbox_irq_pending_mask() & APU_LINE));
    CHECK(nhandled == 1);
}

/* A halted front end is not a trap: switching it to HALTED raises no FETINTSTS. */
static void test_halt_is_not_trap(MCPXAPUState *d)
{
    setup(d, NULL, 0);
    mcpx_apu_write(d, NV_PAPU_FECTL, NV_PAPU_FECTL_FEMETHMODE_HALTED, 4);
    update_irq(d);
    CHECK(!(d->regs[NV_PAPU_ISTS] & NV_PAPU_ISTS_FETINTSTS));
    CHECK(!(xbox_irq_pending_mask() & APU_LINE));
}

/* Two idle voices in one frame: the trap keeps the first; the second traps on the next frame. */
static void test_two_in_one_frame(MCPXAPUState *d)
{
    const uint16_t v[] = { 3, 5 };
    setup(d, v, 2);
    nhandled = 0;
    frame(d);
    CHECK(d->regs[NV_PAPU_FEDECPARAM] == 3);
    deliver(d);
    CHECK(nhandled == 1 && handled[0] == 3);
    frame(d);
    CHECK(d->regs[NV_PAPU_FEDECPARAM] == 5);
    deliver(d);
    CHECK(nhandled == 2 && handled[1] == 5);
    CHECK(d->regs[NV_PAPU_TVL2D] == 0xFFFF);
    frame(d);
    CHECK(!(xbox_irq_pending_mask() & APU_LINE));
    CHECK(nhandled == 2);
}

/* A buffer of three voices: DirectSound's handler may leave a voice in the list until the buffer's other voices have
 * trapped too. The turn must reach every idle voice, not only the first in the list. */
static void test_kept_voice_lets_others_trap(MCPXAPUState *d)
{
    const uint16_t v[] = { 8, 9, 10 };
    unsigned seen = 0;
    setup(d, v, 3);
    for (int i = 0; i < 3; i++) {
        frame(d);
        CHECK((d->regs[NV_PAPU_FECTL] & NV_PAPU_FECTL_FEMETHMODE) == NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
        if (d->regs[NV_PAPU_FEDECPARAM] < 32)
            seen |= 1u << d->regs[NV_PAPU_FEDECPARAM];
        /* the handler keeps the voice: acknowledge and run the front end again */
        mcpx_apu_write(d, NV_PAPU_ISTS, mcpx_apu_read(d, NV_PAPU_ISTS, 4), 4);
        mcpx_apu_write(d, NV_PAPU_FECTL, mcpx_apu_read(d, NV_PAPU_FECTL, 4) & ~NV_PAPU_FECTL_FEMETHMODE, 4);
    }
    CHECK(seen == ((1u << 8) | (1u << 9) | (1u << 10)));
}

/* DirectSound's voice stop and what its wait polls. The stop writes, through the front end's PIO (+0x20000),
 * SET_CURRENT_VOICE and SET_VOICE_CFG_FMT for each hardware voice and VOICE_OFF; the voice stays in its list. The next
 * VP frame meets it idle and traps SE2FE_IDLE_VOICE with that voice, and the ISR frees it (that clears the voice
 * object's stop-pending bit). Without the trap DirectSound turns the voice off by its 0.5 s watchdog. */
#define PIO(m) (0x20000u + (m))
static void test_voice_off_traps(MCPXAPUState *d)
{
    const uint16_t v[] = { 7 };
    setup(d, v, 1);
    set_voice_reg(7, NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE);
    nhandled = 0;
    mcpx_apu_dispatch_mmio(d, PIO(NV1BA0_PIO_SET_CURRENT_VOICE), 7, 4, true);
    mcpx_apu_dispatch_mmio(d, PIO(NV1BA0_PIO_SET_VOICE_CFG_FMT), 0, 4, true);
    mcpx_apu_dispatch_mmio(d, PIO(NV1BA0_PIO_VOICE_OFF), 7, 4, true);
    CHECK(!(voice_reg(7, NV_PAVS_VOICE_PAR_STATE) & NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE));
    CHECK(d->regs[NV_PAPU_TVL2D] == 7);   /* still listed: the VP finds it */
    frame(d);
    CHECK((d->regs[NV_PAPU_FECTL] & NV_PAPU_FECTL_FEMETHMODE) == NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
    CHECK(d->regs[NV_PAPU_FEDECMETH] == SE2FE_IDLE_VOICE && d->regs[NV_PAPU_FEDECPARAM] == 7);
    deliver(d);
    CHECK(nhandled == 1 && handled[0] == 7);
    CHECK(d->regs[NV_PAPU_TVL2D] == 0xFFFF);
}

/* DirectSound's halt before it frees a voice itself (from its watchdog): 0x10C(0), notifier 0 at FENADDR set
 * IN_PROGRESS (status byte +15), 0x104(2), then it polls that byte for DONE_SUCCESS; 0x10C(1) later. */
static void test_sync_notify(MCPXAPUState *d)
{
    enum { NOTIFIERS = 0x30000 };
    setup(d, NULL, 0);
    d->regs[NV_PAPU_FENADDR] = NOTIFIERS;
    d->regs[NV_PAPU_SECTL] = 0x18;
    mcpx_apu_dispatch_mmio(d, PIO(NV1BA0_PIO_SET_SE_RUN), 0, 4, true);
    ram[NOTIFIERS + 15] = NV1BA0_NOTIFICATION_STATUS_IN_PROGRESS;
    mcpx_apu_dispatch_mmio(d, PIO(NV1BA0_PIO_SYNC_NOTIFY), 2, 4, true);
    CHECK(ram[NOTIFIERS + 15] == NV1BA0_NOTIFICATION_STATUS_DONE_SUCCESS);
    CHECK(ram[NOTIFIERS + 16 + 15] == 0);   /* only notifier 0 */
    CHECK(!(xbox_irq_pending_mask() & APU_LINE));
    mcpx_apu_dispatch_mmio(d, PIO(NV1BA0_PIO_SET_SE_RUN), 1, 4, true);
}

int main(void)
{
    static MCPXAPUState d;

    unsetenv("RECOMP_APU_TRACE");
    unsetenv("RECOMP_APU_VOICE_LOG");
    ram = calloc(1, RAM);
    if (!ram) return 2;
    g_apu_ram_ptr = ram;
    test_one_trap(&d);
    test_halt_is_not_trap(&d);
    test_two_in_one_frame(&d);
    test_kept_voice_lets_others_trap(&d);
    test_voice_off_traps(&d);
    test_sync_notify(&d);
    free(ram);
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("apu_fe_trap: ok");
    return 0;
}
