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

/* Stereo downmix gains per mixbin (DSMIXBIN layout). Even/odd alone put
 * the centre channel on the left and the LFE on the right: NFSU2's EA mixer
 * writes engine and speech to its C/LFE voice (v0F5, bins 2/3), which was
 * then heard only on the left. Centre goes to both sides at -3 dB; the
 * 3D bins and the reverb send are set below; the other bins keep their even-left/odd-right pairing
 * (FX sends 11..31 have no fixed position).
 *
 * The LFE is dropped, as the XDK's stereo EP overlay does (it reads L, C, R,
 * LS and RS and skips LFE; Codex matched the overlay's 201 words in
 * FlatOut's XBE). FlatOut's FMOD sends every mono effect to C and LFE at the
 * same level, so adding the LFE full-band put the car engines up to 6 dB
 * above what an Xbox plays, into the limiter: loud and harsh at high revs. */
#define DM_M3DB 0.70710678f
static float s_downmix[NUM_MIXBINS][2];

static void downmix_init(void)
{
    for (int b = 0; b < NUM_MIXBINS; ++b) {
        s_downmix[b][0] = (b & 1) ? 0.0f : 1.0f;
        s_downmix[b][1] = (b & 1) ? 1.0f : 0.0f;
    }
    s_downmix[2][0] = s_downmix[2][1] = DM_M3DB;    /* front centre */
    s_downmix[3][0] = s_downmix[3][1] = 0.0f;       /* LFE: not in a stereo mix */
    /* The 3D bins (6..9, front/back L/R) go through the GP's crosstalk
     * canceller and the EP folds the back pair in at -3 dB (XDK dsstdfx.ini,
     * xtalk.asm, epdsp.cod; the GP executive and EP overlay matched in
     * FlatOut's XBE). The canceller takes a sound that is the same on both
     * sides -- a car engine heard from behind it -- down to about 0.565;
     * without it FlatOut's race engines filled the output to full scale. */
    s_downmix[6][0] = s_downmix[7][1] = 0.565f;
    s_downmix[8][0] = s_downmix[9][1] = 0.565f * DM_M3DB;
    /* The I3DL2 send (bin 10) only feeds the reverb; it is never heard dry,
     * and this stand-in runs no reverb. */
    s_downmix[10][0] = s_downmix[10][1] = 0.0f;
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
    downmix_init();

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
             * Even bins left, odd bins right, which preserves the stereo
             * pairing the guest set up -- bins 6/7 and 8/9 arrive with matched
             * counts -- except centre, LFE and I3DL2, which go to both sides
             * (s_downmix). This is not what a real EP does; it is the cheapest
             * mixdown that stops discarding audio. */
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
                left = 0.0f;
                right = 0.0f;
                for (int b = 0; b < NUM_MIXBINS; ++b) {
                    left  += s_downmix[b][0] * mixbins[b][i];
                    right += s_downmix[b][1] * mixbins[b][i];
                }
            } else {
                left = mixbins[0][i];
                right = mixbins[1][i];
            }
            /* Summing every bin goes past full scale (1.33 in the intro
             * movies), and a hard clamp there is audible distortion (the
             * Xbox's DSP saturates). The limiter is exactly linear up to 80 %
             * and bends smoothly into (-1, 1) above it; a tanh over the whole
             * range took 0.7 dB off every half-scale sample and squashed all
             * loud sound. */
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
