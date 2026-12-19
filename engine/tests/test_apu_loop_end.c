/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
/* A looping voice must play its last sample (EBO) on every lap.
 *
 * voice_get_samples (apu_vp.c, from xemu) reads samples CBO..EBO inclusive, a block of up to 32 at a time. When a
 * block ended exactly on EBO (the next sample to read was EBO itself), the end check `cbo >= ebo` took that as
 * "past the end" and jumped back to LBO, so sample EBO was never played: a loop whose length is 1 more than a
 * multiple of 32 lost one sample on every lap (a small step in the waveform at the loop rate). The same check could
 * drop the last sample of a stream segment.
 *
 * The test includes apu_vp.c to reach the static function and gives it a small fake guest RAM: a voice table, a
 * scatter-gather table and a 16-bit PCM loop whose sample i holds the value i. */
#include "apu_vp.c"

#include <stdio.h>
#include <stdlib.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

enum { RAM = 0x40000, VOICES = 0x10000, SGE = 0x20000, DATA = 0x30000 };

static void put32(uint8_t *ram, uint32_t a, uint32_t v) { memcpy(ram + a, &v, 4); }

/* Sets up voice 1 as a mono 16-bit loop of `len` samples (LBO 0, EBO len-1) whose sample i holds i * 256. */
static void setup_loop(MCPXAPUState *d, uint8_t *ram, int len)
{
    const uint16_t v = 1;
    const uint32_t voice = VOICES + v * NV_PAVS_SIZE;

    memset(ram, 0, RAM);
    for (int i = 0; i < len; i++) {
        int16_t s = (int16_t)(i * 256);
        memcpy(ram + DATA + 2 * i, &s, 2);
    }
    put32(ram, SGE, DATA);                                   /* page 0 of the buffer -> DATA */
    d->regs[NV_PAPU_VPVADDR] = VOICES;
    d->regs[NV_PAPU_VPSGEADDR] = SGE;
    put32(ram, voice + NV_PAVS_VOICE_CFG_FMT,
          NV_PAVS_VOICE_CFG_FMT_LOOP
          | (NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S16 << 28)
          | ((uint32_t)NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE_B16 << 30));
    put32(ram, voice + NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE);
    put32(ram, voice + NV_PAVS_VOICE_PAR_NEXT, (uint32_t)(len - 1));     /* EBO */
    put32(ram, voice + NV_PAVS_VOICE_PAR_OFFSET, 0);                     /* CBO */
    put32(ram, voice + NV_PAVS_VOICE_CUR_PSH_SAMPLE, 0);                 /* LBO */
    put32(ram, voice + NV_PAVS_VOICE_CUR_PSL_START, 0);                  /* BA */
    voice_reset_filters(d, v);
}

/* Plays `laps` laps of the loop through the fetcher and checks every value in order. */
static void play_loop(MCPXAPUState *d, uint8_t *ram, int len, int laps)
{
    const uint16_t v = 1;
    float buf[32][2];
    int expect = 0, got_total = 0, calls = 0;

    setup_loop(d, ram, len);
    while (got_total < len * laps && calls++ < len * laps) {
        int n = voice_get_samples(d, v, buf, 32);
        CHECK(n > 0);
        if (n <= 0) return;
        for (int i = 0; i < n; i++) {
            int value = (int)lrintf(buf[i][0] * 32768.0f / 256.0f);
            if (value != expect) {
                fprintf(stderr, "loop of %d: sample %d of the run is %d, expected %d\n",
                        len, got_total + i, value, expect);
                fails++;
                return;
            }
            expect = (expect + 1) % len;
        }
        got_total += n;
    }
}

/* At unity pitch the resampler must hand out every source sample once, in order, two samples late (its window
 * starts filled with the first sample), and must fetch exactly one source sample per output, as the linear version
 * did: the voice's position (CBO), which the guest reads and which drives its end notifications, must stay where it
 * was. After 32 outputs the fetcher has handed out one block of 32, so CBO is 32 (mod len) for a whole-block loop. */
static void resample_unity(MCPXAPUState *d, uint8_t *ram, int len)
{
    float buf[32][2];
    int out = 0;
    setup_loop(d, ram, len);
    for (int call = 0; call < 8; call++) {
        int n = voice_resample(d, 1, buf, 32, 1.0f);
        CHECK(n == 32);
        for (int i = 0; i < n; i++, out++) {
            int expect = out < 2 ? 0 : (out - 2) % len;
            int value = (int)lrintf(buf[i][0] * 32768.0f / 256.0f);
            if (value != expect) {
                fprintf(stderr, "resample of a %d loop: output %d is %d, expected %d\n", len, out, value, expect);
                fails++;
                return;
            }
        }
        int cbo = (int)voice_get_mask(d, 1, NV_PAVS_VOICE_PAR_OFFSET, NV_PAVS_VOICE_PAR_OFFSET_CBO);
        int want = ((call + 1) * 32) % len;
        if (len % 32 == 0 && cbo != want) {   /* other lengths fetch short blocks at the seam */
            fprintf(stderr, "resample of a %d loop: CBO after %d frames is %d, expected %d\n", len, call + 1, cbo, want);
            fails++;
            return;
        }
    }
}

int main(void)
{
    static MCPXAPUState d;
    uint8_t *ram = calloc(1, RAM);
    if (!ram) return 2;
    g_apu_ram_ptr = ram;

    play_loop(&d, ram, 33, 4);   /* 32k + 1: the block ends on EBO (was lost every lap) */
    play_loop(&d, ram, 65, 4);
    play_loop(&d, ram, 64, 4);   /* the usual whole-block lengths stay as they were */
    play_loop(&d, ram, 40, 4);
    play_loop(&d, ram, 1, 8);    /* a one-sample loop */
    resample_unity(&d, ram, 64);
    resample_unity(&d, ram, 40);

    free(ram);
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("apu_loop_end: ok");
    return 0;
}
