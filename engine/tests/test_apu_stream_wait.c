/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
/* A stream voice that waits on an empty packet list must not report that list as done.
 *
 * DirectSound fills a list (its packet count, then the list's notifier to "in progress", 0x80) while the mixer runs on
 * its own thread. The mixer reported DONE every frame while it waited, from a count it had read before the fill: a
 * packet that was never played counted as done. DirectSound then filled the other list, the voice went on waiting on
 * this one, and a movie paced by its sound stood still for ever (FlatOut's logo movies, released and new build).
 *
 * The mixer's stale view is the test's state: count 0, notifier 0x80. */
#include "apu_vp.c"

#include <stdio.h>
#include <stdlib.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

enum { RAM = 0x40000, NOTIFY = 0x1000, VOICES = 0x10000, SSL = 0x20000, DATA = 0x30000, V = 1, IN_PROGRESS = 0x80 };

static uint8_t *s_ram;
static void put32(uint32_t a, uint32_t v) { memcpy(s_ram + a, &v, 4); }
static uint8_t *status(int list)
{
    return s_ram + NOTIFY + 16 * (MCPX_HW_NOTIFIER_BASE_OFFSET + V * MCPX_HW_NOTIFIER_COUNT + MCPX_HW_NOTIFIER_SSLA_DONE + list) + 15;
}

static void setup(MCPXAPUState *d)
{
    const uint32_t voice = VOICES + V * NV_PAVS_SIZE;

    memset(s_ram, 0, RAM);
    memset(&d->vp.ssl[V], 0, sizeof d->vp.ssl[V]);
    d->regs[NV_PAPU_VPVADDR] = VOICES;
    d->regs[NV_PAPU_VPSSLADDR] = SSL;
    d->regs[NV_PAPU_FENADDR] = NOTIFY;
    d->vp.ssl[V].base[1] = 1;
    for (int list = 0; list < 2; list++) {
        put32(SSL + list * 8, DATA);
        put32(SSL + list * 8 + 4, 64u | (uint32_t)NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE_B16 << 16);   /* 64 samples */
        *status(list) = IN_PROGRESS;
    }
    put32(voice + NV_PAVS_VOICE_CFG_FMT, NV_PAVS_VOICE_CFG_FMT_DATA_TYPE | NV_PAVS_VOICE_CFG_FMT_PERSIST
          | (NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S16 << 28) | ((uint32_t)NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE_B16 << 30));
    put32(voice + NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE);
    voice_reset_filters(d, V);
}

int main(void)
{
    static MCPXAPUState d;
    float buf[32][2];

    if (!(s_ram = calloc(1, RAM))) return 2;
    g_apu_ram_ptr = s_ram;

    /* waiting: nothing is reported, and the packet that comes is played from this list */
    setup(&d);
    CHECK(voice_get_samples(&d, V, buf, 32) == -1);
    CHECK(*status(0) == IN_PROGRESS);
    d.vp.ssl[V].count[0] = 1;
    CHECK(voice_get_samples(&d, V, buf, 32) == 32);
    CHECK(*status(0) == IN_PROGRESS);
    CHECK(voice_get_samples(&d, V, buf, 32) == 32);
    CHECK(*status(0) == NV1BA0_NOTIFICATION_STATUS_DONE_SUCCESS);   /* played to its end: done, on to list B */
    CHECK(d.vp.ssl[V].ssl_index == 1 && *status(1) == IN_PROGRESS);
    CHECK(voice_get_samples(&d, V, buf, 32) == -1);
    CHECK(*status(1) == IN_PROGRESS);

    /* a list emptied while it plays is reported, once */
    setup(&d);
    d.vp.ssl[V].count[0] = 1;
    CHECK(voice_get_samples(&d, V, buf, 32) == 32);
    d.vp.ssl[V].count[0] = 0;
    CHECK(voice_get_samples(&d, V, buf, 32) == -1);
    CHECK(*status(0) == NV1BA0_NOTIFICATION_STATUS_DONE_SUCCESS);
    *status(0) = IN_PROGRESS;
    CHECK(voice_get_samples(&d, V, buf, 32) == -1);
    CHECK(*status(0) == IN_PROGRESS);

    free(s_ram);
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("apu_stream_wait: ok");
    return 0;
}
