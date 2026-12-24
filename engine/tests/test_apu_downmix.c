/* SPDX-License-Identifier: MIT */
/* Checks the APU stereo fold (apu_dsp.c): fixed outputs for one-bus impulses, per-channel reference sums for a
 * full mix, the limiter and the truncating int16 conversion. It includes apu_dsp.c to reach the static gain table. */
#include "apu_dsp.c"

#include <stdio.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* A 0.5 impulse on one bus, read back after the fold, the limiter (below its
 * knee here) and the int16 conversion: { left, right } per bus. */
static const int16_t k_impulse_out[NUM_MIXBINS][2] = {
    { 16383, 0 }, { 0, 16383 }, { 11584, 11584 }, { 0, 0 },          /*  0..3: front, centre, LFE */
    { 16383, 0 }, { 0, 16383 }, { 9256, 0 }, { 0, 9256 },            /*  4..7: rear, 3D front */
    { 6545, 0 }, { 0, 6545 }, { 0, 0 }, { 0, 16383 },                /*  8..11: 3D rear, reverb */
    { 16383, 0 }, { 0, 16383 }, { 16383, 0 }, { 0, 16383 },
    { 16383, 0 }, { 0, 16383 }, { 16383, 0 }, { 0, 16383 },
    { 16383, 0 }, { 0, 16383 }, { 16383, 0 }, { 0, 16383 },
    { 16383, 0 }, { 0, 16383 }, { 16383, 0 }, { 0, 16383 },
    { 16383, 0 }, { 0, 16383 }, { 16383, 0 }, { 0, 16383 },
};

static void test_impulses(MCPXAPUState *d)
{
    static float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];

    for (int b = 0; b < NUM_MIXBINS; b++) {
        memset(mixbins, 0, sizeof mixbins);
        mixbins[b][5] = 0.5f;
        d->ep_frame_div = 0;
        mcpx_apu_dsp_frame(d, mixbins);
        if (d->monitor.frame_buf[5][0] != k_impulse_out[b][0] || d->monitor.frame_buf[5][1] != k_impulse_out[b][1]) {
            fprintf(stderr, "bus %d: %d %d, expected %d %d\n", b, d->monitor.frame_buf[5][0],
                    d->monitor.frame_buf[5][1], k_impulse_out[b][0], k_impulse_out[b][1]);
            fails++;
        }
    }
    /* The rear 3D gain must be the float product of the two float constants. */
    CHECK(s_stereo_gain[8][0] == (float)(0.565f * 0.70710678f));
    CHECK(s_stereo_gain[9][1] == (float)(0.565f * 0.70710678f));
}

/* One output channel summed on its own, in ascending bus order. */
static float channel_sum(const float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME], int i, int ch)
{
    float acc = 0.0f;
    for (int b = 0; b < NUM_MIXBINS; b++)
        acc += s_stereo_gain[b][ch] * mixbins[b][i];
    return acc;
}

static int16_t to_s16(float x)
{
    return (int16_t)(apu_soft_limit(x, 0.8f, 1.0f) * 32767.0f);
}

static void test_frame(MCPXAPUState *d)
{
    static float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];

    /* Every bus carries its own signal; each channel is compared with its reference sum. */
    for (int b = 0; b < NUM_MIXBINS; b++)
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++)
            mixbins[b][i] = (float)((b * 7 + i * 3) % 23 - 11) / 64.0f;

    d->ep_frame_div = 3;                        /* the 4th slice of the block */
    mcpx_apu_dsp_frame(d, mixbins);
    int off = 3 * NUM_SAMPLES_PER_FRAME, bad = 0;
    for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
        float l = channel_sum(mixbins, i, 0), r = channel_sum(mixbins, i, 1);
        if (d->monitor.frame_buf[off + i][0] != to_s16(l) || d->monitor.frame_buf[off + i][1] != to_s16(r)) {
            if (bad++ < 4)
                fprintf(stderr, "sample %d: %d %d, expected %d %d\n", i, d->monitor.frame_buf[off + i][0],
                        d->monitor.frame_buf[off + i][1], to_s16(l), to_s16(r));
            fails++;
        }
    }

    /* exact small cases: the bins that drop out, and the even/odd split */
    memset(mixbins, 0, sizeof mixbins);
    mixbins[3][0] = 0.5f;                       /* LFE: silent */
    mixbins[10][0] = 0.5f;                      /* reverb send: silent */
    mixbins[0][1] = 0.25f; mixbins[1][1] = -0.125f;
    mixbins[12][2] = 0.5f;  mixbins[31][2] = 0.375f;
    mixbins[6][3] = 0.5f;                       /* 3D left only */
    mixbins[2][4] = 0.5f;                       /* centre on both */
    d->ep_frame_div = 0;
    mcpx_apu_dsp_frame(d, mixbins);
    CHECK(d->monitor.frame_buf[0][0] == 0 && d->monitor.frame_buf[0][1] == 0);
    CHECK(d->monitor.frame_buf[1][0] == (int16_t)(0.25f * 32767.0f) && d->monitor.frame_buf[1][1] == (int16_t)(-0.125f * 32767.0f));
    CHECK(d->monitor.frame_buf[2][0] == (int16_t)(0.5f * 32767.0f) && d->monitor.frame_buf[2][1] == (int16_t)(0.375f * 32767.0f));
    CHECK(d->monitor.frame_buf[3][0] == (int16_t)(0.565f * 0.5f * 32767.0f) && d->monitor.frame_buf[3][1] == 0);
    CHECK(d->monitor.frame_buf[4][0] == d->monitor.frame_buf[4][1]);
    CHECK(d->monitor.frame_buf[4][0] == (int16_t)(0.70710678f * 0.5f * 32767.0f));

    /* past the knee the limiter bends: full-scale input on both front bins stays below full scale */
    memset(mixbins, 0, sizeof mixbins);
    mixbins[0][0] = 1.5f;
    mcpx_apu_dsp_frame(d, mixbins);
    CHECK(d->monitor.frame_buf[0][0] == to_s16(1.5f));
    CHECK(d->monitor.frame_buf[0][0] < 32767 && d->monitor.frame_buf[0][0] > 26213);
}

/* A game may ask for the LFE bus (one that sends whole voices there): both sides, and off again. */
static void test_lfe_gain(MCPXAPUState *d)
{
    static float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];

    mixbins[3][0] = 0.5f;
    d->ep_frame_div = 0;
    mcpx_apu_set_lfe_gain(0.70710678f);
    mcpx_apu_dsp_frame(d, mixbins);
    CHECK(d->monitor.frame_buf[0][0] == 11584 && d->monitor.frame_buf[0][1] == 11584);
    mcpx_apu_set_lfe_gain(0.0f);
    mcpx_apu_dsp_frame(d, mixbins);
    CHECK(d->monitor.frame_buf[0][0] == 0 && d->monitor.frame_buf[0][1] == 0);
}

int main(void)
{
    static MCPXAPUState d;

    unsetenv("RECOMP_APU_MIXDOWN_ALL");
    unsetenv("RECOMP_APU_BIN_STATS");
    unsetenv("RECOMP_APU_DSP_ACK");
    mcpx_apu_dsp_init(&d);
    test_impulses(&d);
    test_frame(&d);
    test_lfe_gain(&d);
    free(d.gp.dsp);
    free(d.ep.dsp);
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("apu_downmix: ok");
    return 0;
}
