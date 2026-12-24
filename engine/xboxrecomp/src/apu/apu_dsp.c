/*
 * MCPX APU DSP (GP/EP) - Stub implementation
 *
 * The DSP Global Processor (GP) and Encode Processor (EP) handle effects
 * processing (reverb, chorus, etc.) and final output encoding. The full
 * DSP is ~3000 lines of DSP56300 emulation code.
 *
 * For initial audio, we bypass the DSP entirely:
 * - VP mixbins are passed directly to the EP output
 * - GP effects processing is skipped
 * - The EP just copies mixbin 0/1 (front L/R) to the monitor buffer
 *
 * This gives us basic voice playback without effects. The DSP can be
 * connected later for reverb, EQ, and other processing.
 *
 * Copyright (c) 2012 espes
 * Copyright (c) 2019-2025 Matt Borgerson
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 */

#include "apu.h"
#include "apu_mixmath.h"
#include "apu_state.h"
#include "fpconv.h"

#include <stdlib.h>
#include <string.h>

/* ── DSP command doorbell acknowledgement ────────────────────────────────
 *
 * DirectSound does not stop at creating the device. It hands the audio DSP a
 * command block in guest RAM, writes a command word, and spins until the DSP
 * writes zero back. On real hardware the GP runs a DSP56300 program that does
 * that. Here the DSP is a passthrough stub, so the word never changes and the
 * title hangs inside DirectSound initialisation -- which on Wreckless gates the
 * entire engine, not just audio.
 *
 * RECOMP_APU_DSP_ACK=<addr>[,<addr>...] clears those guest dwords once per APU
 * frame, which is what "the command completed" looks like to the title.
 *
 * ponytail: this is a handshake acknowledgement, not a DSP. It says every
 * command succeeded instantly and computes nothing, so anything whose *result*
 * the title reads back will still be wrong. The real fix is DSP56300 emulation
 * in the GP/EP; this exists so audio init stops blocking everything behind it.
 *
 * The address is not derivable from the APU registers: GPSADDR/GPFADDR/
 * EPSADDR/EPFADDR point at the DSP's own scratch and frame memory, while the
 * command block is a DirectSound heap allocation. On Wreckless the registers
 * read 0x01504000 / 0x014EC000 / 0x0151C000 / 0x014F0000 and the doorbell is at
 * 0x014F8810 -- inside none of them. So it has to be observed: run with
 * RECOMP_WATCHDOG_SECS and the spin shows up as ebx plus the poll offset.
 */
#define APU_DSP_ACK_MAX 8
static uint32_t s_dsp_ack[APU_DSP_ACK_MAX];
static int s_dsp_ack_count = -1;

static void dsp_ack_init(void)
{
    const char *spec = getenv("RECOMP_APU_DSP_ACK");
    char buf[256], *p, *end;

    s_dsp_ack_count = 0;
    if (!spec || !*spec)
        return;
    strncpy(buf, spec, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    for (p = buf; *p && s_dsp_ack_count < APU_DSP_ACK_MAX; ) {
        unsigned long v = strtoul(p, &end, 0);
        if (end == p)
            break;
        if (v)
            s_dsp_ack[s_dsp_ack_count++] = (uint32_t)v;
        p = (*end == ',') ? end + 1 : end;
    }
    if (s_dsp_ack_count)
        fprintf(stderr, "[APU] DSP doorbell ack: %d address(es), first 0x%08X\n",
                s_dsp_ack_count, s_dsp_ack[0]);
}

/* SUM EVERY MIXBIN THE GUEST ROUTED TO, NOT JUST THE FIRST TWO.
 *
 * Default ON. RECOMP_APU_MIXDOWN_ALL=0 restores the previous two-bin read,
 * because this changes audible output for every title and an escape hatch
 * costs one branch. */
static int mcpx_apu_mixdown_all(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_APU_MIXDOWN_ALL");
        on = (e && *e) ? (atoi(e) != 0) : 1;
    }
    return on;
}

/* Use stereo gains indexed by DSP bus: column 0 feeds the left output and
 * column 1 the right. A pair of buses forms one left/right channel pair.
 * Distribute the center signal across both speakers and omit effects-only
 * sends; the 3D buses join at a fixed level, the rear pair a further -3 dB
 * below it. */
#define MIX_CENTRE 0.70710678f
#define MIX_3D     0.565f
static float s_stereo_gain[NUM_MIXBINS][2] = {
    /*  0 */ { 1.0f, 0.0f },
    /*  1 */ { 0.0f, 1.0f },
    /*  2 */ { MIX_CENTRE, MIX_CENTRE }, /* front centre */
    /*  3 */ { 0.0f, 0.0f },             /* LFE: see mcpx_apu_set_lfe_gain */
    /*  4 */ { 1.0f, 0.0f },
    /*  5 */ { 0.0f, 1.0f },
    /*  6 */ { MIX_3D, 0.0f },           /* 3D front pair */
    /*  7 */ { 0.0f, MIX_3D },
    /*  8 */ { MIX_3D * MIX_CENTRE, 0.0f }, /* 3D rear pair */
    /*  9 */ { 0.0f, MIX_3D * MIX_CENTRE },
    /* 10 */ { 0.0f, 0.0f },             /* I3DL2 reverb send */
    /* 11 */ { 0.0f, 1.0f },
    /* 12 */ { 1.0f, 0.0f },
    /* 13 */ { 0.0f, 1.0f },
    /* 14 */ { 1.0f, 0.0f },
    /* 15 */ { 0.0f, 1.0f },
    /* 16 */ { 1.0f, 0.0f },
    /* 17 */ { 0.0f, 1.0f },
    /* 18 */ { 1.0f, 0.0f },
    /* 19 */ { 0.0f, 1.0f },
    /* 20 */ { 1.0f, 0.0f },
    /* 21 */ { 0.0f, 1.0f },
    /* 22 */ { 1.0f, 0.0f },
    /* 23 */ { 0.0f, 1.0f },
    /* 24 */ { 1.0f, 0.0f },
    /* 25 */ { 0.0f, 1.0f },
    /* 26 */ { 1.0f, 0.0f },
    /* 27 */ { 0.0f, 1.0f },
    /* 28 */ { 1.0f, 0.0f },
    /* 29 */ { 0.0f, 1.0f },
    /* 30 */ { 1.0f, 0.0f },
    /* 31 */ { 0.0f, 1.0f },
};

void mcpx_apu_set_lfe_gain(float gain)
{
    s_stereo_gain[3][0] = s_stereo_gain[3][1] = gain;
}

static void dsp_ack_frame(MCPXAPUState *d)
{
    int i;

    if (s_dsp_ack_count < 0)
        dsp_ack_init();
    if (!d->ram_ptr)
        return;
    for (i = 0; i < s_dsp_ack_count; i++) {
        uint32_t *slot = (uint32_t *)(d->ram_ptr + s_dsp_ack[i]);
        if (*slot) {
            static int shown[APU_DSP_ACK_MAX];
            if (shown[i]++ < 3)
                fprintf(stderr, "[APU] DSP doorbell 0x%08X: command 0x%08X"
                                " acknowledged\n", s_dsp_ack[i], *slot);
            *slot = 0;
        }
    }
}

void mcpx_apu_dsp_init(MCPXAPUState *d)
{
    /* Allocate minimal DSP state for GP and EP.
     * We need these to exist so reset doesn't crash,
     * but they won't actually run DSP programs. */
    d->gp.dsp = (DSPState *)calloc(1, sizeof(DSPState));
    d->ep.dsp = (DSPState *)calloc(1, sizeof(DSPState));

    if (d->gp.dsp) d->gp.dsp->is_gp = true;
    if (d->ep.dsp) d->ep.dsp->is_gp = false;

    d->gp.realtime = false;
    d->ep.realtime = false;

    fprintf(stderr, "[APU] DSP GP/EP initialized (STUBBED - passthrough mode)\n");
}

void mcpx_apu_update_dsp_preference(MCPXAPUState *d)
{
    /* In the real xemu, this reads settings to decide whether
     * GP/EP should run in realtime or cached mode. We ignore it. */
    (void)d;
}

void mcpx_apu_dsp_frame(MCPXAPUState *d,
                         float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME])
{
    /* Bypass DSP: take mixbin 0 (front-left) and mixbin 1 (front-right)
     * and write them directly to the monitor frame buffer as the final
     * EP output.
     *
     * The Xbox DirectSound typically routes:
     *   Mixbin 0 = Front Left
     *   Mixbin 1 = Front Right
     *   Mixbin 2 = Center (often unused in stereo)
     *   Mixbin 3 = LFE
     *   Mixbin 4-5 = Rear L/R
     *
     * For stereo output, bins 0 and 1 are what we want.
     */

    int off = (d->ep_frame_div % 8) * NUM_SAMPLES_PER_FRAME;

    dsp_ack_frame(d);

    if (d->monitor.point != MCPX_APU_DEBUG_MON_VP) {
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            /* Bins 2..31 used to be computed and then dropped on the floor.
             * On hardware the GP and EP mix the submixes down; here they are
             * stubs, so thirty of thirty-two bins were discarded every frame
             * with no counter anywhere to say so.
             *
             * Measured on Jet Set Radio Future, one 200 s gameplay run, with
             * a positive control moving beside it:
             *
             *     [APU-BIN] 2D heard=557466 lost=0
             *               3D heard=0      lost=377768
             *               lost by bin: 6,7,8,9,10
             *
             * 557,466 music voice-frames heard and none lost; 377,768 effect
             * voice-frames produced correctly and thrown away. The title's 3D
             * positional voices -- its sound effects -- are routed to bins 6
             * to 10 by the guest's own V0BIN..V3BIN, and music on 2D voices
             * lands in bins 0 and 1, which is why the music was always
             * audible and no effect ever was. Every instrument upstream of
             * this line read healthy.
             *
             * Gating the HRTF submix override was tried first and did not fix
             * it, so the defect is the width of this mixdown and nothing else.
             *
             * The gain table keeps each guest bus pair on its own side of the
             * stereo image; the 6/7 and 8/9 buses carry matched counts. */
            float left, right;
            {   /* RECOMP_APU_BIN_STATS=1: every 5 s, each busy mix bin's RMS (dBFS) -- which bins carry a game's sound */
                static int on = -1; static double acc[NUM_MIXBINS]; static long cnt;
                if (on < 0) on = getenv("RECOMP_APU_BIN_STATS") != NULL;
                if (on) {
                    for (int b = 0; b < NUM_MIXBINS; ++b) acc[b] += (double)mixbins[b][i] * mixbins[b][i];
                    if (++cnt == 48000 * 5) {
                        char line[600] = ""; int o = 0;
                        for (int b = 0; b < NUM_MIXBINS; ++b)
                            if (acc[b] > 1e-9 * cnt)
                                o += snprintf(line + o, sizeof line - (size_t)o, " b%d %.1f", b,
                                              10.0 * log10(acc[b] / cnt));
                        fprintf(stderr, "[APU] bins dBFS:%s\n", line);
                        memset(acc, 0, sizeof acc); cnt = 0;
                    }
                }
            }
            if (mcpx_apu_mixdown_all()) {
                /* Float sums in ascending bus order: changing the order
                 * changes the rounding of the output. */
                left = 0.0f;
                right = 0.0f;
                for (int b = 0; b < NUM_MIXBINS; b++) {
                    const float *g = s_stereo_gain[b];
                    left += g[0] * mixbins[b][i];
                    right += g[1] * mixbins[b][i];
                }
            } else {
                left = mixbins[0][i];
                right = mixbins[1][i];
            }
            {   /* RECOMP_APU_BIN_STATS: the folded left channel before the limiter */
                static int on = -1; static double acc; static long cnt, over;
                if (on < 0) on = getenv("RECOMP_APU_BIN_STATS") != NULL;
                if (on) {
                    acc += (double)left * left; over += fabsf(left) > 0.8f;
                    if (++cnt == 48000 * 5) {
                        fprintf(stderr, "[APU] fold L: RMS %.1f dBFS, %.2f %% above 0.8\n", 10.0 * log10(acc / cnt + 1e-12),
                                100.0 * over / cnt);
                        acc = 0; cnt = over = 0;
                    }
                }
            }
            left = apu_soft_limit(left, 0.8f, 1.0f);
            right = apu_soft_limit(right, 0.8f, 1.0f);

            /* Convert to 16-bit and write (not accumulate) into frame buffer.
             * Each of the 8 sub-frames writes its own 32-sample slice. */
            d->monitor.frame_buf[off + i][0] = (int16_t)(left * 32767.0f);
            d->monitor.frame_buf[off + i][1] = (int16_t)(right * 32767.0f);
        }
    }

    g_dbg.gp.cycles = 0;
    g_dbg.ep.cycles = 0;
}
