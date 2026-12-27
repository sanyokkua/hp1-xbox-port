/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
/* A voice that is on is never reported to the title as finished.
 *
 * The frame thread walks the voice list without a lock while the title switches voices on. DirectSound trusts the idle
 * report (the front-end trap 0x8000): it takes that voice out of the list and links it to itself. A playing voice taken
 * out this way stands at offset 0, and Underground's movies, paced by that voice, stood still for ever.
 *
 * The hook sees every access to voice memory, so each moment is tried once:
 *   1. a frame over two idle voices, the first of which the title switches on before access n, for every n;
 *   2. a frame that has just read "off" when the title's VOICE_ON comes on another thread: the look and the report are one
 *      step, so VOICE_ON waits for that step and then overwrites FEDECMETH. DirectSound's handler looks for 0x8000
 *      there and ignores anything else, so a report followed by any method of the title is withdrawn. The time from the
 *      trap to the handler is safe for that reason (the handler itself is never pre-empted by the title's threads:
 *      kernel_raise_interrupt), and nothing ever waits for the handler. */
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
static uint32_t hooked_phys_to_guest(uint32_t phys);
#define xbox_phys_to_guest hooked_phys_to_guest
#include "apu_vp.c"
#undef xbox_phys_to_guest

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

enum { RAM = 0x40000, NOTIFY = 0x1000, VOICES = 0x10000, V = 1, BEHIND = 2, SHADOW = 0x30000 };

static uint8_t *s_ram;
static MCPXAPUState d;
static int s_accesses, s_switch_on_at;

static uint32_t *word_of(int v, uint32_t offset) { return (uint32_t *)(void *)(s_ram + VOICES + v * NV_PAVS_SIZE + offset); }
static uint32_t *voice_word(uint32_t offset) { return word_of(V, offset); }
static int is_on(void) { return (*voice_word(NV_PAVS_VOICE_PAR_STATE) & NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE) != 0; }

/* 2.: the title's thread */
static int s_race_at;
static _Atomic int s_on_begun, s_on_done;
static _Thread_local int t_title;
static pthread_t s_title;

static void *title_voice_on(void *arg)
{
    (void)arg;
    t_title = 1;
    atomic_store(&s_on_begun, 1);
    mcpx_apu_vp_write(&d, NV1BA0_PIO_VOICE_ON, V, 4);
    atomic_store(&s_on_done, 1);
    return NULL;
}

static uint32_t hooked_phys_to_guest(uint32_t phys)
{
    if (t_title)
        return phys;
    if (s_race_at && s_accesses + 1 == s_race_at) {
        /* This read gets the voice as it is now; the title's VOICE_ON gets 100 ms from its start to finish before the frame goes on. */
        s_accesses++;
        memcpy(s_ram + SHADOW, voice_word(0), NV_PAVS_SIZE);
        if (pthread_create(&s_title, NULL, title_voice_on, NULL)) exit(2);
        while (!atomic_load(&s_on_begun))
            usleep(100);
        for (int i = 0; i < 100 && !atomic_load(&s_on_done); i++)
            usleep(1000);
        return SHADOW + (phys - (VOICES + V * NV_PAVS_SIZE));
    }
    if (++s_accesses == s_switch_on_at)
        *voice_word(NV_PAVS_VOICE_PAR_STATE) |= NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE;
    return phys;
}

static void setup(void)
{
    memset(s_ram, 0, RAM);
    memset(&d.vp.ssl[V], 0, sizeof d.vp.ssl[V]);
    d.regs[NV_PAPU_VPVADDR] = VOICES;
    d.regs[NV_PAPU_FENADDR] = NOTIFY;
    d.regs[NV_PAPU_TVL2D] = d.regs[NV_PAPU_TVL3D] = d.regs[NV_PAPU_TVLMP] = 0xFFFF;
    d.regs[NV_PAPU_FECTL] = d.regs[NV_PAPU_ISTS] = 0;
    d.regs[NV_PAPU_FETFORCE1] = NV_PAPU_FETFORCE1_SE2FE_IDLE_VOICE;
    d.regs[NV_PAPU_FEDECMETH] = d.regs[NV_PAPU_FEDECPARAM] = 0;
    *voice_word(NV_PAVS_VOICE_TAR_PITCH_LINK) = BEHIND;    /* the frame reads this one after V, before it reports */
    *word_of(BEHIND, NV_PAVS_VOICE_TAR_PITCH_LINK) = 0xFFFF;
    s_race_at = 0;
    atomic_store(&s_on_begun, 0);
    atomic_store(&s_on_done, 0);
    s_accesses = s_switch_on_at = 0;
}

/* A frame reports one idle voice and the turn goes round: after a frame with only BEHIND in the list, V is next. */
static void setup_turn_of_v(void)
{
    static float mix[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];

    setup();
    d.regs[NV_PAPU_TVL2D] = BEHIND;
    mcpx_apu_vp_frame(&d, mix);
    setup();
    d.regs[NV_PAPU_TVL2D] = V;
}

/* What makes DirectSound's handler take V out of the list. */
static int reported(void)
{
    return (d.regs[NV_PAPU_ISTS] & NV_PAPU_ISTS_FETINTSTS)
        && (d.regs[NV_PAPU_FECTL] & NV_PAPU_FECTL_FETRAPREASON) == NV_PAPU_FECTL_FETRAPREASON_REQUESTED
        && d.regs[NV_PAPU_FEDECMETH] == SE2FE_IDLE_VOICE && d.regs[NV_PAPU_FEDECPARAM] == V;
}

int main(void)
{
    static float mix[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];
    int n, all;

    if (!(s_ram = calloc(1, RAM))) return 2;
    g_apu_ram_ptr = s_ram;

    setup_turn_of_v();                                    /* an idle voice that stays idle is reported */
    mcpx_apu_vp_frame(&d, mix);
    CHECK(reported());
    all = s_accesses;
    CHECK(all >= 4);

    for (n = 1; n <= all; n++) {                          /* one that is on by then is not */
        setup_turn_of_v();
        *voice_word(NV_PAVS_VOICE_CFG_FMT) = NV_PAVS_VOICE_CFG_FMT_DATA_TYPE | NV_PAVS_VOICE_CFG_FMT_PERSIST;   /* a waiting stream: no sound data needed */
        s_switch_on_at = n;
        mcpx_apu_vp_frame(&d, mix);
        if (reported() && is_on()) { fprintf(stderr, "switched on before access %d of %d: reported as finished\n", n, all); fails++; }
    }

    setup_turn_of_v();                                    /* the last access of an idle frame is the read before the report */
    d.regs[NV_PAPU_FEAV] = 1u << 16;
    s_race_at = all;
    mcpx_apu_vp_frame(&d, mix);
    CHECK(pthread_join(s_title, NULL) == 0);
    CHECK(is_on() && atomic_load(&s_on_done));
    CHECK(!reported());

    free(s_ram);
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("apu_idle_report: ok");
    return 0;
}
