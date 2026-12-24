/* SPDX-License-Identifier: MIT */
/* A fixed scene through the voice processor, the stereo fold and the output stage, hashed: three voices on the
 * 2D list (mono at unity pitch, mono an octave up with a volume ramp, stereo a fifth down), a guest CBO write
 * between two frames, 3000 VP frames (2 s). The hash covers the 32 mix bins after every VP frame and every
 * 256-frame block after apu_output_safety at volume 1.0. It pins the PCM of the normal path: a change to it fails
 * here. Includes apu_vp.c for the voice setup helpers; the fake guest RAM matches test_apu_voice.c. */
#include "apu_vp.c"
#include "apu_xaudio2.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

enum { RAM = 0x40000, VOICES = 0x10000, SGE = 0x20000, DATA = 0x30000, FRAMES = 3000 };

/* Taken from the build before the CR3 review fixes; those fixes left both unchanged. */
#define EXPECT_MIX_HASH 0xE8F47E141A5BB1CCull
#define EXPECT_PCM_HASH 0xC988C9741196D02Eull

static void put32(uint8_t *ram, uint32_t a, uint32_t v) { memcpy(ram + a, &v, 4); }

static uint64_t fnv1a(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}

/* Voice v: a 16-bit loop of `frames` source frames at byte offset `data` of the data page, routed to bin0/bin1
 * at 0 dB, linked to `next`. */
static void setup_voice(MCPXAPUState *d, uint8_t *ram, uint16_t v, uint32_t data, int frames, int stereo,
                        int pitch, int bin0, int bin1, uint16_t next)
{
    const uint32_t voice = VOICES + v * NV_PAVS_SIZE;

    memset(ram + voice, 0, NV_PAVS_SIZE);
    put32(ram, voice + NV_PAVS_VOICE_CFG_FMT,
          NV_PAVS_VOICE_CFG_FMT_LOOP | (stereo ? NV_PAVS_VOICE_CFG_FMT_STEREO : 0)
          | (NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S16 << 28)
          | ((uint32_t)NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE_B16 << 30));
    put32(ram, voice + NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE);
    put32(ram, voice + NV_PAVS_VOICE_PAR_NEXT, (uint32_t)(frames - 1));
    put32(ram, voice + NV_PAVS_VOICE_CUR_PSL_START, data);   /* BA: linear byte address */
    put32(ram, voice + NV_PAVS_VOICE_TAR_VOLA, 0x00000000);
    put32(ram, voice + NV_PAVS_VOICE_TAR_VOLB, 0xFFFFFFFF);
    put32(ram, voice + NV_PAVS_VOICE_TAR_VOLC, 0xFFFFFFFF);
    voice_set_mask(d, v, NV_PAVS_VOICE_TAR_VOLB, NV_PAVS_VOICE_TAR_VOLB_VOLUME2, 0xFFF);
    voice_set_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V0BIN, (uint32_t)bin0);
    voice_set_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V1BIN, (uint32_t)bin1);
    put32(ram, voice + NV_PAVS_VOICE_TAR_PITCH_LINK, ((uint32_t)(uint16_t)pitch << 16) | next);
    voice_reset_filters(d, v);
}

int main(void)
{
    static MCPXAPUState d;
    static float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME];
    int16_t out[256][2];
    uint64_t mix_hash = 0xCBF29CE484222325ull, pcm_hash = 0xCBF29CE484222325ull;
    uint8_t *ram = calloc(1, RAM);
    long nonzero = 0;

    if (!ram) return 2;
    unsetenv("RECOMP_APU_TRACE");
    unsetenv("RECOMP_APU_VOICE_DUMP");
    unsetenv("RECOMP_APU_RING_STATS");
    unsetenv("RECOMP_APU_MIXDOWN_ALL");
    unsetenv("RECOMP_APU_BIN_STATS");
    unsetenv("RECOMP_APU_DSP_ACK");
    g_apu_ram_ptr = ram;
    qemu_cond_init(&d.cond);
    mcpx_apu_vp_init(&d);
    mcpx_apu_dsp_init(&d);
    xa2_set_master_volume(1.0f);

    /* Source data: a 997-frame mono saw, a 613-frame mono triangle, a 1200-frame stereo pair. */
    for (int i = 0; i < 997; i++) {
        int16_t s = (int16_t)((i * 61) % 30000 - 15000);
        memcpy(ram + DATA + 2 * i, &s, 2);
    }
    for (int i = 0; i < 613; i++) {
        int16_t s = (int16_t)((i < 306 ? i : 612 - i) * 90 - 13000);
        memcpy(ram + DATA + 0x1000 + 2 * i, &s, 2);
    }
    for (int i = 0; i < 1200; i++) {
        int16_t l = (int16_t)((i * 37) % 20000 - 10000), r = (int16_t)(9000 - (i * 53) % 18000);
        memcpy(ram + DATA + 0x2000 + 4 * i, &l, 2);
        memcpy(ram + DATA + 0x2000 + 4 * i + 2, &r, 2);
    }
    for (uint32_t page = 0; page < 4; page++)   /* linear page n -> DATA + n * 4 KB */
        put32(ram, SGE + page * 8, DATA + page * 0x1000);
    d.regs[NV_PAPU_VPVADDR] = VOICES;
    d.regs[NV_PAPU_VPSGEADDR] = SGE;
    setup_voice(&d, ram, 100, 0x0000, 997, 0, 0, 0, 1, 101);
    setup_voice(&d, ram, 101, 0x1000, 613, 0, -4096, 0, 2, 102);     /* an octave up */
    setup_voice(&d, ram, 102, 0x2000, 1200, 1, 2400, 4, 5, 0xFFFF);  /* about a fifth down */
    d.regs[NV_PAPU_TVL2D] = 100;
    d.regs[NV_PAPU_TVL3D] = 0xFFFF;
    d.regs[NV_PAPU_TVLMP] = 0xFFFF;

    for (int f = 0; f < FRAMES; f++) {
        if (f == 700) {                     /* a guest seek between two frames */
            d.regs[NV_PAPU_FECV] = 100;
            fe_method(&d, NV1BA0_PIO_SET_VOICE_BUF_CBO, 321);
        }
        if (f == 1100)                      /* -12 dB on voice 101: one ramped frame */
            voice_set_mask(&d, 101, NV_PAVS_VOICE_TAR_VOLA, NV_PAVS_VOICE_TAR_VOLA_VOLUME0, 768);
        memset(mixbins, 0, sizeof mixbins);
        mcpx_apu_vp_frame(&d, mixbins);
        mix_hash = fnv1a(mix_hash, mixbins, sizeof mixbins);
        mcpx_apu_dsp_frame(&d, mixbins);
        d.ep_frame_div++;
        if (d.ep_frame_div % 8 == 0) {
            apu_output_safety(&d.monitor.frame_buf[0][0], &out[0][0], 256 * 2);
            pcm_hash = fnv1a(pcm_hash, out, sizeof out);
            for (int i = 0; i < 256; i++)
                nonzero += (out[i][0] != 0) + (out[i][1] != 0);
            memset(d.monitor.frame_buf, 0, sizeof d.monitor.frame_buf);
        }
    }
    printf("apu_pcm_hash: mix %016" PRIX64 " pcm %016" PRIX64 " (%ld nonzero values)\n", mix_hash, pcm_hash, nonzero);
    free(ram);
    free(d.gp.dsp);
    free(d.ep.dsp);
    if (mix_hash != EXPECT_MIX_HASH || pcm_hash != EXPECT_PCM_HASH) {
        fprintf(stderr, "apu_pcm_hash: output changed\n");
        return 1;
    }
    return 0;
}
