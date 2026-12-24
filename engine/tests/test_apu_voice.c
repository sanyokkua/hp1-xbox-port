/* SPDX-License-Identifier: MIT */
/* The APU voice processor's host-side parts (apu_vp.c, apu_shim.h):
 * - guest physical memory: the 27-bit mask, unaligned little-endian loads and stores;
 * - the Hermite resampler at pitches other than unity, and the re-prime after a guest CBO write;
 * - the per-route gain ramp in the bin mix (a volume change ramps over one frame; a pause or a bin change does not);
 * - voice locks set without the APU lock;
 * - the stale-ring counters, and the per-frame vitals.
 * - the statistics a reporter takes while the VP adds to them, and the lazy voice capture setup.
 * The test includes apu_vp.c to reach the static functions; the fake guest RAM is the same layout as
 * test_apu_loop_end.c uses. Guest memory goes through a hook (hooked_phys_to_guest) that can make a guest CBO write
 * while the VP is reading a source sample, i.e. in the middle of a resampler call. */
#include <pthread.h>
#include <stdint.h>

#define xbox_phys_to_guest hooked_phys_to_guest
#include "apu_vp.c"
#undef xbox_phys_to_guest

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

uint32_t xbox_phys_to_guest(uint32_t phys);

static MCPXAPUState *hook_d;      /* armed: this device, voice, guest address and CBO value */
static uint16_t hook_voice;
static uint32_t hook_addr, hook_cbo;
static int hook_busy;

uint32_t hooked_phys_to_guest(uint32_t phys)
{
    if (hook_d && !hook_busy && phys == hook_addr) {
        MCPXAPUState *d = hook_d;
        hook_d = NULL;
        hook_busy = 1;
        d->regs[NV_PAPU_FECV] = hook_voice;
        fe_method(d, NV1BA0_PIO_SET_VOICE_BUF_CBO, hook_cbo);
        hook_busy = 0;
    }
    return xbox_phys_to_guest(phys);
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

enum { RAM = 0x40000, VOICES = 0x10000, SGE = 0x20000, DATA = 0x30000 };

static void put32(uint8_t *ram, uint32_t a, uint32_t v) { memcpy(ram + a, &v, 4); }

static int16_t src_value(int i) { return (int16_t)(i * 256); }

/* Voice v: a mono 16-bit loop of len samples at DATA (sample i = i * 256), silent on every route. */
static void setup_voice(MCPXAPUState *d, uint8_t *ram, uint16_t v, int len)
{
    const uint32_t voice = VOICES + v * NV_PAVS_SIZE;

    memset(ram + voice, 0, NV_PAVS_SIZE);
    for (int i = 0; i < len; i++) {
        int16_t s = src_value(i);
        memcpy(ram + DATA + 2 * i, &s, 2);
    }
    put32(ram, SGE, DATA);
    d->regs[NV_PAPU_VPVADDR] = VOICES;
    d->regs[NV_PAPU_VPSGEADDR] = SGE;
    put32(ram, voice + NV_PAVS_VOICE_CFG_FMT,
          NV_PAVS_VOICE_CFG_FMT_LOOP
          | (NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S16 << 28)
          | ((uint32_t)NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE_B16 << 30));
    put32(ram, voice + NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE);
    put32(ram, voice + NV_PAVS_VOICE_PAR_NEXT, (uint32_t)(len - 1));
    put32(ram, voice + NV_PAVS_VOICE_TAR_VOLA, 0xFFFFFFFF);
    put32(ram, voice + NV_PAVS_VOICE_TAR_VOLB, 0xFFFFFFFF);
    put32(ram, voice + NV_PAVS_VOICE_TAR_VOLC, 0xFFFFFFFF);
    put32(ram, voice + NV_PAVS_VOICE_TAR_PITCH_LINK, 0xFFFF);   /* end of list, pitch 0 */
    voice_reset_filters(d, v);
}

static void test_phys(uint8_t *ram)
{
    CHECK(apu_phys(0x1234) == ram + 0x1234);
    CHECK(apu_phys(0x08001234) == ram + 0x1234);         /* 27 bits */
    CHECK(apu_phys(0xF8031234) == ram + 0x31234);
    stl_le_phys(address_space_memory, 0x3001, 0x11223344);   /* unaligned */
    CHECK(ram[0x3001] == 0x44 && ram[0x3002] == 0x33 && ram[0x3003] == 0x22 && ram[0x3004] == 0x11);
    CHECK(ldl_le_phys(address_space_memory, 0x3001) == 0x11223344);
    CHECK(lduw_le_phys(address_space_memory, 0x3003) == 0x1122);
    CHECK(ldub_phys(address_space_memory, 0x3004) == 0x11);
    stw_le_phys(address_space_memory, 0x3005, 0xFFEE);
    CHECK(ram[0x3005] == 0xEE && ram[0x3006] == 0xFF);
    CHECK(lduw_le_phys(address_space_memory, 0x3005) == 0xFFEE);   /* zero-extended, not sign */
    CHECK(ldl_le_phys(address_space_memory, 0x3005) == 0x0000FFEEu);
    stb_phys(address_space_memory, 0x08003007, 0x80);
    CHECK(ram[0x3007] == 0x80 && ldub_phys(address_space_memory, 0x3007) == 0x80);
    memset(ram + 0x3000, 0, 16);
}

/* Check the interpolated values at these output indices: the expected value for output k uses the source
 * samples floor(k*step)-3 .. floor(k*step), with indices below 0 taken as sample 0. */
static float ref_output(int k, float step, int len)
{
    float t = (float)k * step;
    int j = (int)t;
    float frac = t - (float)j;
    float w[4];
    for (int m = 0; m < 4; m++) {
        int idx = j - 3 + m;
        if (idx < 0) idx = 0;
        w[m] = int16_to_float(src_value(idx % len));
    }
    return apu_hermite4(w[0], w[1], w[2], w[3], frac);
}

static void test_resample_pitch(MCPXAPUState *d, uint8_t *ram, float rate, float step, int len)
{
    float buf[32][2];
    int out = 0;

    setup_voice(d, ram, 1, len);
    for (int call = 0; call < 6; call++) {
        int n = voice_resample(d, 1, buf, 32, rate);
        CHECK(n == 32);
        for (int i = 0; i < n; i++, out++) {
            float want = ref_output(out, step, len);
            if (buf[i][0] != want || buf[i][1] != want) {
                fprintf(stderr, "rate %g: output %d is %.9g, expected %.9g\n", rate, out, buf[i][0], want);
                fails++;
                return;
            }
        }
    }
}

static void test_resample_misc(MCPXAPUState *d, uint8_t *ram)
{
    float buf[32][2];

    /* step is capped at 64: a rate of 1/100 moves 64 source samples per output */
    setup_voice(d, ram, 1, 4096);
    CHECK(voice_resample(d, 1, buf, 3, 0.01f) == 3);
    CHECK(buf[2][0] == ref_output(2, 64.0f, 4096));
    /* rate <= 0 plays at unity */
    setup_voice(d, ram, 1, 64);
    CHECK(voice_resample(d, 1, buf, 5, 0.0f) == 5);
    CHECK(buf[4][0] == int16_to_float(src_value(2)));

    /* a guest CBO write drops the block and re-primes from the new position */
    setup_voice(d, ram, 1, 64);
    CHECK(voice_resample(d, 1, buf, 10, 1.0f) == 10);
    d->regs[NV_PAPU_FECV] = 1;
    fe_method(d, NV1BA0_PIO_SET_VOICE_BUF_CBO, 40);
    CHECK(voice_resample(d, 1, buf, 4, 1.0f) == 4);
    CHECK(buf[0][0] == int16_to_float(src_value(40)));
    CHECK(buf[1][0] == int16_to_float(src_value(40)));
    CHECK(buf[2][0] == int16_to_float(src_value(40)));
    CHECK(buf[3][0] == int16_to_float(src_value(41)));
    /* the CBO write on a voice past the table is ignored, nothing breaks */
    d->regs[NV_PAPU_FECV] = MCPX_HW_MAX_VOICES + 5;
    fe_method(d, NV1BA0_PIO_SET_VOICE_BUF_CBO, 0);
    CHECK(atomic_load(&s_seek_request[1]) == 0);

    /* an inactive voice gives -1 */
    setup_voice(d, ram, 1, 64);
    voice_set_mask(d, 1, NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE, 0);
    CHECK(voice_resample(d, 1, buf, 8, 1.0f) == -1);
}

/* voice_process on a 2D voice: the samples of frame f are source samples max(k-2, 0) for k = 32f..32f+31. */
static float frame_sample(int frame, int i, int len)
{
    int k = frame * 32 + i - 2;
    return int16_to_float(src_value((k < 0 ? 0 : k) % len));
}

static float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];
static float sample_buf[NUM_SAMPLES_PER_FRAME][2];

static void run_frame(MCPXAPUState *d, uint16_t v)
{
    memset(mixbins, 0, sizeof mixbins);
    voice_process(d, mixbins, sample_buf, v, 0);
}

static int check_bin(int bin, int frame, float g0, float g1, int len, const char *what)
{
    for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
        float g = g0 + (g1 - g0) * (float)(i + 1) / NUM_SAMPLES_PER_FRAME;
        float want = 1.0f * g * frame_sample(frame, i, len);
        if (mixbins[bin][i] != want) {
            fprintf(stderr, "%s: bin %d sample %d is %.9g, expected %.9g\n", what, bin, i, mixbins[bin][i], want);
            fails++;
            return 0;
        }
    }
    return 1;
}

static void test_gain_ramp(MCPXAPUState *d, uint8_t *ram)
{
    const uint16_t v = 100;   /* a 2D voice: its routes are its own VBIN */
    const int len = 64;
    int frame = 0;

    setup_voice(d, ram, v, len);
    voice_set_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, 0xFFFFFFFF, 0);
    voice_set_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V1BIN, 1);
    voice_set_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V2BIN, 20);
    voice_set_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V3BIN, 21);
    voice_set_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V4BIN, 22);
    voice_set_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V5BIN, 23);
    voice_set_mask(d, v, NV_PAVS_VOICE_CFG_FMT, NV_PAVS_VOICE_CFG_FMT_V6BIN, 24);
    voice_set_mask(d, v, NV_PAVS_VOICE_CFG_FMT, NV_PAVS_VOICE_CFG_FMT_V7BIN, 25);
    voice_set_mask(d, v, NV_PAVS_VOICE_TAR_VOLA, NV_PAVS_VOICE_TAR_VOLA_VOLUME0, 0);

    /* first frame: no history, the target gain (1.0) from the first sample */
    run_frame(d, v);
    check_bin(0, frame++, 1.0f, 1.0f, len, "first frame");
    for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) CHECK(mixbins[1][i] == 0.0f);

    /* -2 dB: ramps from 1.0, reaching the target on the last sample */
    voice_set_mask(d, v, NV_PAVS_VOICE_TAR_VOLA, NV_PAVS_VOICE_TAR_VOLA_VOLUME0, 128);
    float g1 = attenuate(128);
    run_frame(d, v);
    check_bin(0, frame, 1.0f, g1, len, "ramp");
    CHECK(mixbins[0][31] == g1 * frame_sample(frame, 31, len));
    CHECK(mixbins[0][0] != g1 * frame_sample(frame, 0, len) || frame_sample(frame, 0, len) == 0.0f);
    frame++;

    /* steady */
    run_frame(d, v);
    check_bin(0, frame++, g1, g1, len, "steady");

    /* headroom divides the target: 2^1 on bin 0 halves it, ramped from the old gain */
    d->vp.submix_headroom[0] = 1;
    run_frame(d, v);
    check_bin(0, frame++, g1, g1 / 2.0f, len, "headroom");
    d->vp.submix_headroom[0] = 0;
    run_frame(d, v);
    check_bin(0, frame++, g1 / 2.0f, g1, len, "headroom back");

    /* the route moves to another bin: no ramp there */
    voice_set_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V0BIN, 5);
    voice_set_mask(d, v, NV_PAVS_VOICE_TAR_VOLA, NV_PAVS_VOICE_TAR_VOLA_VOLUME0, 0);
    run_frame(d, v);
    check_bin(5, frame++, 1.0f, 1.0f, len, "bin change");

    /* paused: nothing mixed, no samples consumed; a volume set meanwhile applies at once on resume */
    voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_PAUSED, 1);
    run_frame(d, v);
    for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) CHECK(mixbins[5][i] == 0.0f);
    voice_set_mask(d, v, NV_PAVS_VOICE_TAR_VOLA, NV_PAVS_VOICE_TAR_VOLA_VOLUME0, 640);
    voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_PAUSED, 0);
    run_frame(d, v);
    check_bin(5, frame++, attenuate(640), attenuate(640), len, "resume");
}

static void test_lock(MCPXAPUState *d)
{
    CHECK(!is_voice_locked(d, 70));
    voice_lock(d, 70, true);
    CHECK(d->vp.voice_locked[1] == (1ULL << 6));
    CHECK(is_voice_locked(d, 70));
    voice_lock(d, 3, true);
    voice_lock(d, 255, true);
    CHECK(d->vp.voice_locked[0] == (1ULL << 3) && d->vp.voice_locked[3] == (1ULL << 63));
    voice_lock(d, 70, false);
    CHECK(!is_voice_locked(d, 70) && is_voice_locked(d, 3) && is_voice_locked(d, 255));
    voice_lock(d, 3, false);
    voice_lock(d, 255, false);
    CHECK(!d->vp.voice_locked[0] && !d->vp.voice_locked[1] && !d->vp.voice_locked[3]);
}

/* Four laps of a 1024-sample ring, each refilled with new data, then one lap the title did not refill. */
static void test_ring(MCPXAPUState *d, uint8_t *ram)
{
    const uint16_t v = 2;
    const int len = 1024;
    float buf[32][2];
    uint32_t stale, total;

    setup_voice(d, ram, v, len);
    mcpx_apu_ring_stats(&stale, &total);
    for (int lap = 0; lap < 5; lap++) {
        if (lap < 4)
            for (int i = 0; i < len; i++) {
                int16_t s = (int16_t)((i + 1) * 16 + lap);
                memcpy(ram + DATA + 2 * i, &s, 2);
            }
        for (int c = 0; c < len / 32; c++)
            CHECK(voice_get_samples(d, v, buf, 32) == 32);
    }
    mcpx_apu_ring_stats(&stale, &total);
    CHECK(stale == 1024);
    CHECK(total == 5 * 1024);
    mcpx_apu_ring_stats(&stale, &total);
    CHECK(stale == 0 && total == 0);

    /* Repeating one buffer leaves both ring totals at zero. */
    for (int lap = 0; lap < 3; lap++)
        for (int c = 0; c < len / 32; c++)
            voice_get_samples(d, v, buf, 32);
    mcpx_apu_ring_stats(&stale, &total);
    CHECK(stale == 0 && total == 0);

    /* shorter loops are not tracked at all */
    setup_voice(d, ram, 3, 512);
    for (int lap = 0; lap < 4; lap++) {
        for (int i = 0; i < 512; i++) {
            int16_t s = (int16_t)((i + 1) * 16 + lap);
            memcpy(ram + DATA + 2 * i, &s, 2);
        }
        for (int c = 0; c < 512 / 32; c++)
            voice_get_samples(d, 3, buf, 32);
    }
    mcpx_apu_ring_stats(&stale, &total);
    CHECK(total == 0);
    for (int i = 0; i < (int)sizeof s_ring_tables[3].seen; i++)
        CHECK(s_ring_tables[3].seen[i] == 0);
}

static void test_vitals(MCPXAPUState *d, uint8_t *ram)
{
    const uint16_t v = 100;
    int voices;
    float peak;

    setup_voice(d, ram, v, 64);
    voice_set_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, 0xFFFFFFFF, 0);
    voice_set_mask(d, v, NV_PAVS_VOICE_TAR_VOLA, NV_PAVS_VOICE_TAR_VOLA_VOLUME0, 0);
    d->regs[NV_PAPU_TVL2D] = v;
    d->regs[NV_PAPU_TVL3D] = 0xFFFF;
    d->regs[NV_PAPU_TVLMP] = 0xFFFF;
    apu_vp_get_stats(&voices, &peak);
    memset(mixbins, 0, sizeof mixbins);
    mcpx_apu_vp_frame(d, mixbins);
    float want = 0.0f;
    for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++)
        if (fabsf(mixbins[0][i]) > want) want = fabsf(mixbins[0][i]);
    apu_vp_get_stats(&voices, &peak);
    CHECK(voices == 1);
    CHECK(peak == want && peak == int16_to_float(src_value(29)));
    apu_vp_get_stats(&voices, &peak);
    CHECK(voices == 0 && peak == 0.0f);
}

/* A guest CBO write that lands while a resampler call is running is taken at the next call: the frame in progress
 * continues from one source position, and the next one starts at the CBO the guest asked for, even though the fetch
 * that was in flight wrote its own position over it. */
static void test_seek_mid_frame(MCPXAPUState *d, uint8_t *ram)
{
    const int len = 1024;
    float buf[32][2];

    setup_voice(d, ram, 1, len);
    /* an octave up: the first 32-frame block runs out after 16 outputs, the second fetch reads source frame 40
     * during output 21; the guest moves CBO to 500 at that read */
    hook_d = d;
    hook_voice = 1;
    hook_cbo = 500;
    hook_addr = DATA + 2 * 40;
    CHECK(voice_resample(d, 1, buf, 32, 0.5f) == 32);
    CHECK(hook_d == NULL);                              /* the write happened */
    for (int k = 0; k < 32; k++)
        if (buf[k][0] != ref_output(k, 2.0f, len)) {
            fprintf(stderr, "seek mid-frame: output %d is %.9g, expected %.9g\n", k, buf[k][0],
                    ref_output(k, 2.0f, len));
            fails++;
            break;
        }
    CHECK(atomic_load(&s_seek_request[1]) != 0);       /* still pending until the next call */
    /* the fetch that was running stored its own end position over the guest's CBO */
    CHECK(voice_get_mask(d, 1, NV_PAVS_VOICE_PAR_OFFSET, NV_PAVS_VOICE_PAR_OFFSET_CBO) != 500);

    /* the guest's position wins: the next call re-primes from 500, and CBO moves on from there */
    CHECK(voice_resample(d, 1, buf, 4, 0.5f) == 4);
    CHECK(atomic_load(&s_seek_request[1]) == 0);
    CHECK(buf[0][0] == int16_to_float(src_value(500 % len)));
    CHECK(buf[1][0] == buf[0][0]);
    CHECK(voice_get_mask(d, 1, NV_PAVS_VOICE_PAR_OFFSET, NV_PAVS_VOICE_PAR_OFFSET_CBO) == 500 + 32);
}

/* Another thread posting seek requests to position 0 over and over while frames run (the request half of fe_method's
 * CBO case). A re-prime may happen only at a frame's first output: at unity rate each output is
 * the source frame after the one before, except the first three of a re-primed frame, which repeat its first frame. */
static atomic_int race_stop;

static void *seek_flagger(void *arg)
{
    (void)arg;
    while (!race_stop)
        seek_post(1, 0);
    return NULL;
}

static int src_index(float x) { return (int)lrintf(x * 32768.0f / 256.0f); }

static void test_seek_thread(MCPXAPUState *d, uint8_t *ram)
{
    const int len = 64;                                 /* src_value(i) fits int16 for i < 128 */
    float buf[32][2];
    pthread_t t;

    setup_voice(d, ram, 1, len);
    race_stop = 0;
    CHECK(pthread_create(&t, NULL, seek_flagger, NULL) == 0);
    for (int f = 0, bad = 0; f < 3000 && !bad; f++) {
        CHECK(voice_resample(d, 1, buf, 32, 1.0f) == 32);
        for (int k = 1; k < 32; k++) {
            int prev = src_index(buf[k - 1][0]), cur = src_index(buf[k][0]);
            if (cur == (prev + 1) % len || (k < 3 && cur == prev))
                continue;
            fprintf(stderr, "seek thread: frame %d output %d goes from source %d to %d\n", f, k, prev, cur);
            bad = 1;
            fails++;
            break;
        }
    }
    race_stop = 1;
    pthread_join(t, NULL);
    atomic_store(&s_seek_request[1], 0);
}

/* apu_vp_get_stats takes and clears the maxima while frames update them: a maximum is reported in one interval. */
static atomic_int stats_stop;

static void *stats_producer(void *arg)
{
    (void)arg;
    for (int i = 1; i <= 100000; i++)
        vp_stats_note(i % 64, (float)(i % 1000) / 1000.0f);
    vp_stats_note(77, 2.0f);
    stats_stop = 1;
    return NULL;
}

static void test_stats_race(void)
{
    pthread_t t;
    int voices, best_voices = 0;
    float peak, best_peak = 0.0f;

    apu_vp_get_stats(&voices, &peak);
    stats_stop = 0;
    CHECK(pthread_create(&t, NULL, stats_producer, NULL) == 0);
    while (!stats_stop) {
        apu_vp_get_stats(&voices, &peak);
        if (voices > best_voices) best_voices = voices;
        if (peak > best_peak) best_peak = peak;
    }
    pthread_join(t, NULL);
    apu_vp_get_stats(&voices, &peak);
    if (voices > best_voices) best_voices = voices;
    if (peak > best_peak) best_peak = peak;
    CHECK(best_voices == 77 && best_peak == 2.0f);
    apu_vp_get_stats(&voices, &peak);
    CHECK(voices == 0 && peak == 0.0f);
}

/* RECOMP_APU_VOICE_DUMP's fields: seconds are whole and in range, the path is never shortened, and the frame
 * interval and byte count are checked before anything is allocated. */
static void test_voice_capture_limits(void)
{
    VoiceCaptureRequest req;
    unsigned long first, end;
    size_t bytes;
    char spec[700];

    CHECK(voice_capture_parse("64,/tmp/x,2,3", &req) && req.voice == 0x64 && req.start_s == 2 && req.secs == 3);
    CHECK(strcmp(req.path, "/tmp/x") == 0);
    CHECK(voice_capture_parse("1,/a,b/c,0,1", &req) && strcmp(req.path, "/a,b/c") == 0);   /* commas in the path */
    CHECK(!voice_capture_parse("64,/tmp/x,2,0", &req));          /* zero length */
    CHECK(!voice_capture_parse("64,/tmp/x,-1,3", &req));         /* negative start */
    CHECK(!voice_capture_parse("64,/tmp/x,2,3s", &req));         /* not a whole number */
    CHECK(!voice_capture_parse("64,/tmp/x,2,99999999999999999999999", &req));   /* past long */
    CHECK(!voice_capture_parse("64,,2,3", &req));                /* no path */

    /* a path of 255 characters fits; 256 would be cut, so the request is refused */
    memset(spec, 0, sizeof spec);
    strcpy(spec, "64,");
    memset(spec + 3, 'p', 255);
    strcat(spec, ",0,1");
    CHECK(voice_capture_parse(spec, &req) && strlen(req.path) == 255);
    memset(spec + 3, 'p', 256);
    strcpy(spec + 3 + 256, ",0,1");
    CHECK(!voice_capture_parse(spec, &req));

    req.start_s = 2;
    req.secs = 3;
    CHECK(voice_capture_plan(&req, &first, &end, &bytes));
    CHECK(first == 3000 && end == 7500 && bytes == (size_t)4500 * NUM_SAMPLES_PER_FRAME * sizeof(VoiceCaptureRecord));
    req.secs = LONG_MAX;                                         /* secs * 1500 does not fit */
    CHECK(!voice_capture_plan(&req, &first, &end, &bytes));
    req.secs = (long)(ULONG_MAX / VOICE_FRAMES_PER_SEC);         /* the frames fit, their bytes do not */
    req.start_s = 0;
    if (sizeof(unsigned long) >= sizeof(size_t))
        CHECK(!voice_capture_plan(&req, &first, &end, &bytes));
    req.secs = 1;
    req.start_s = (long)(ULONG_MAX / VOICE_FRAMES_PER_SEC);      /* start + length past the frame counter */
    CHECK(!voice_capture_plan(&req, &first, &end, &bytes));
}

/* RECOMP_APU_VOICE_DUMP: nothing is allocated before the chosen voice plays; one second of it is written. */
static void test_voice_capture(MCPXAPUState *d, uint8_t *ram)
{
    char path[] = "/tmp/apu_voice_capture_XXXXXX";
    char spec[300];
    int fd = mkstemp(path);
    FILE *f;

    CHECK(fd >= 0);
    if (fd < 0) return;
    close(fd);
    snprintf(spec, sizeof spec, "64,%s,0,1", path);    /* voice 0x64 = 100 */
    setenv("RECOMP_APU_VOICE_DUMP", spec, 1);
    mcpx_apu_vp_init(d);
    CHECK(s_voice_capture.rec == NULL);
    setup_voice(d, ram, 2, 64);
    setup_voice(d, ram, 100, 64);
    voice_set_mask(d, 100, NV_PAVS_VOICE_TAR_VOLA, NV_PAVS_VOICE_TAR_VOLA_VOLUME0, 0);
    run_frame(d, 2);
    CHECK(s_voice_capture.rec == NULL);                 /* another voice played */
    run_frame(d, 100);
    CHECK(s_voice_capture.rec != NULL);
    for (int i = 1; i < VOICE_FRAMES_PER_SEC; i++)
        run_frame(d, 100);
    CHECK(s_voice_capture.rec == NULL);                 /* written and freed */
    f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f) {
        float rec[4];
        CHECK(fread(rec, sizeof rec, 1, f) == 1);
        CHECK(rec[0] == int16_to_float(src_value(0)) && rec[1] == rec[0]);
        fseek(f, 0, SEEK_END);
        CHECK(ftell(f) == (long)(VOICE_FRAMES_PER_SEC * NUM_SAMPLES_PER_FRAME * 4 * sizeof(float)));
        fclose(f);
    }
    remove(path);
    unsetenv("RECOMP_APU_VOICE_DUMP");
    mcpx_apu_vp_init(d);
}

int main(void)
{
    static MCPXAPUState d;
    uint8_t *ram = calloc(1, RAM);
    if (!ram) return 2;
    g_apu_ram_ptr = ram;
    qemu_cond_init(&d.cond);
    unsetenv("RECOMP_APU_TRACE");
    unsetenv("RECOMP_APU_VOICE_DUMP");
    unsetenv("RECOMP_APU_RING_STATS");

    test_phys(ram);
    test_resample_pitch(&d, ram, 0.5f, 2.0f, 64);    /* an octave up */
    test_resample_pitch(&d, ram, 0.8f, 1.25f, 64);   /* 1/0.8f rounds to exactly 1.25f */
    test_resample_pitch(&d, ram, 2.0f, 0.5f, 64);    /* an octave down */
    test_resample_pitch(&d, ram, 4.0f, 0.25f, 40);
    test_resample_misc(&d, ram);
    test_seek_mid_frame(&d, ram);
    test_seek_thread(&d, ram);
    test_gain_ramp(&d, ram);
    test_lock(&d);
    test_ring(&d, ram);
    test_vitals(&d, ram);
    test_stats_race();
    test_voice_capture_limits();
    test_voice_capture(&d, ram);

    free(ram);
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("apu_voice: ok");
    return 0;
}
