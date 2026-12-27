/*
 * MCPX APU Voice Processor - Standalone extraction from xemu
 *
 * Copyright (c) 2012 espes
 * Copyright (c) 2018-2019 Jannik Vogel
 * Copyright (c) 2019-2025 Matt Borgerson
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

#include <stdatomic.h>
#include "apu_mixmath.h"
#include "apu_state.h"
#include "fpconv.h"
#include "apu_xaudio2.h"

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>

/* #define DEBUG_MCPX */

#ifdef DEBUG_MCPX
#define DPRINTF(fmt, ...) fprintf(stderr, fmt, ## __VA_ARGS__)
#else
#define DPRINTF(fmt, ...) do { } while (0)
#endif

/* ============================================================
 * Voice list register table
 * ============================================================ */

static const struct {
    hwaddr top, current, next;
} voice_list_regs[] = {
    { NV_PAPU_TVL2D, NV_PAPU_CVL2D, NV_PAPU_NVL2D }, /* 2D */
    { NV_PAPU_TVL3D, NV_PAPU_CVL3D, NV_PAPU_NVL3D }, /* 3D */
    { NV_PAPU_TVLMP, NV_PAPU_CVLMP, NV_PAPU_NVLMP }, /* MP */
};

/* ============================================================
 * Notify status helper
 * ============================================================ */

static void set_notify_status(MCPXAPUState *d, uint32_t v, int notifier,
                              int status)
{
    hwaddr notify_offset = d->regs[NV_PAPU_FENADDR];
    notify_offset += 16 * (MCPX_HW_NOTIFIER_BASE_OFFSET +
                           v * MCPX_HW_NOTIFIER_COUNT + notifier);
    notify_offset += 15;

    stb_phys(address_space_memory, notify_offset, (uint8_t)status);
    stb_phys(address_space_memory, notify_offset - 1, 1);

    qatomic_or(&d->regs[NV_PAPU_ISTS],
               NV_PAPU_ISTS_FEVINTSTS | NV_PAPU_ISTS_FENINTSTS);
    __atomic_store_n(&d->set_irq, true, __ATOMIC_RELEASE);   /* after the ISTS bit */
}

/* ============================================================
 * Filter helpers
 * ============================================================ */

/* Per-voice resampler state (voice_resample).
 * hist is a circular history of the last four source frames; slot `oldest`
 * holds the earliest, and the output is interpolated between the second and
 * third at phase `pos` (0 <= pos < 1 after each refill).
 * src is the latest fetch from the voice, always requested as one
 * NUM_SAMPLES_PER_FRAME block so CBO advances in the same steps as on the
 * guest; `next` is the first unused frame and `left` how many remain. */
typedef struct {
    float pos;
    float hist[4][2];
    int   oldest;
    int   primed;
    float src[NUM_SAMPLES_PER_FRAME][2];
    int   next, left;
} VoiceResampler;

/* Gain and bin each of the 8 routes ended the previous frame with; the
 * next frame ramps from there. */
typedef struct {
    float gain[8];
    int   bin[8];
    int   valid;
} VoiceGainRamp;

static VoiceResampler s_resampler[MCPX_HW_MAX_VOICES];
static VoiceGainRamp  s_gain_ramp[MCPX_HW_MAX_VOICES];

/* A guest CBO write waiting for the voice's next resampler call. The guest
 * writes on its own thread without the frame lock, so a source fetch already
 * running on the frame thread can store its own end position into the CBO
 * register after the guest's value. The position the guest asked for is
 * therefore kept here as well, and the resampler call that takes the request
 * writes it back to CBO in the same step as it drops the buffered source and
 * primes again: the guest's position wins over any fetch that overlapped it.
 * Word layout: SEEK_REQUESTED marks a request, the low 32 bits are the CBO
 * argument; a later write replaces an untaken one. */
static _Atomic uint64_t s_seek_request[MCPX_HW_MAX_VOICES];
#define SEEK_REQUESTED (UINT64_C(1) << 32)

static void seek_post(uint32_t v, uint32_t cbo)
{
    atomic_store_explicit(&s_seek_request[v], SEEK_REQUESTED | cbo, memory_order_release);
}

/* Takes the pending request of voice v, if any, and returns it in *cbo. */
static bool seek_take(uint16_t v, uint32_t *cbo)
{
    uint64_t r = atomic_exchange_explicit(&s_seek_request[v], 0, memory_order_acquire);
    if (!(r & SEEK_REQUESTED))
        return false;
    *cbo = (uint32_t)r;
    return true;
}

static void voice_reset_filters(MCPXAPUState *d, uint16_t v)
{
    assert(v < MCPX_HW_MAX_VOICES);
    memset(&s_resampler[v], 0, sizeof s_resampler[v]);
    atomic_store_explicit(&s_seek_request[v], 0, memory_order_relaxed);
    memset(&s_gain_ramp[v], 0, sizeof s_gain_ramp[v]);
    memset(&d->vp.filters[v].svf, 0, sizeof(d->vp.filters[v].svf));
    hrtf_filter_clear_history(&d->vp.filters[v].hrtf);
    if (d->vp.filters[v].resampler) {
        src_reset(d->vp.filters[v].resampler);
    }
}

static bool voice_should_mute(uint16_t v)
{
    bool m = (g_dbg_voice_monitor >= 0) && (v != g_dbg_voice_monitor);
    return m || mcpx_apu_debug_is_muted(v);
}

/* ============================================================
 * Utility functions
 * ============================================================ */

static float clampf(float v, float mn, float mx)
{
    if (v < mn) return mn;
    if (v > mx) return mx;
    return v;
}

static float attenuate(uint16_t vol)
{
    vol &= 0xFFF;
    return (vol == 0xFFF) ? 0.0f : powf(10.0f, vol / (64.0f * -20.0f));
}

/* ============================================================
 * Voice register accessors (read/write voice struct in RAM)
 * ============================================================ */

static uint32_t voice_get_mask(MCPXAPUState *d, uint16_t voice_handle,
                               hwaddr offset, uint32_t mask)
{
    hwaddr voice = d->regs[NV_PAPU_VPVADDR] + voice_handle * NV_PAVS_SIZE;
    return (ldl_le_phys(address_space_memory, voice + offset) & mask) >>
           ctz32(mask);
}

static void voice_set_mask(MCPXAPUState *d, uint16_t voice_handle,
                           hwaddr offset, uint32_t mask, uint32_t val)
{
    hwaddr voice = d->regs[NV_PAPU_VPVADDR] + voice_handle * NV_PAVS_SIZE;
    uint32_t v = ldl_le_phys(address_space_memory, voice + offset) & ~mask;
    stl_le_phys(address_space_memory, voice + offset,
                v | ((val << ctz32(mask)) & mask));
}

/* Diagnostic switches, read once by mcpx_apu_vp_init (all off until then).
 *   RECOMP_APU_TRACE      front-end write trace and once-a-second VP vitals
 *   RECOMP_APU_RING_STATS stale-ring summary every 10 s
 *   RECOMP_APU_VOICE_LOG  one line per voice event: on, off, pause, stream packets, and why the mixer ended a voice */
static long s_fe_trace_budget;     /* front-end writes still to print */
static bool s_vp_trace;
static bool s_ring_report;
static bool s_voice_log;
static _Atomic bool s_voice_log_waits[MCPX_HW_MAX_VOICES];   /* "waits" was logged; the mixer comes by every frame */

/* One line of the voice log. A macro, so that a switched-off log costs one test and evaluates no arguments. */
#define VOICE_LOG(v, fmt, ...) do {                                                              \
        if (s_voice_log)                                                                         \
            fprintf(stderr, "[apu-voice] %u ms voice %03X " fmt "\n", (unsigned)GetTickCount(),  \
                    (unsigned)(v), ## __VA_ARGS__);                                              \
    } while (0)

/* ============================================================
 * Voice off / lock
 * ============================================================ */

static void voice_off(MCPXAPUState *d, uint16_t v)
{
    voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE,
                   NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE, 0);

    bool stream = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT,
                                 NV_PAVS_VOICE_CFG_FMT_DATA_TYPE) != 0;
    int notifier = MCPX_HW_NOTIFIER_SSLA_DONE;
    if (stream) {
        assert(v < MCPX_HW_MAX_VOICES);
        assert(d->vp.ssl[v].ssl_index <= 1);
        notifier += d->vp.ssl[v].ssl_index;
    }
    set_notify_status(d, v, notifier, NV1BA0_NOTIFICATION_STATUS_DONE_SUCCESS);
}

/* Update the bitmap without taking the frame mutex: the guest locks voices
 * often and must not wait for a frame to finish. The signal is only a hint;
 * the worker also checks it on timeout. */
static void voice_lock(MCPXAPUState *d, uint16_t v, bool lock)
{
    assert(v < MCPX_HW_MAX_VOICES);
    volatile uint64_t *word = &d->vp.voice_locked[v / 64];
    const uint64_t bit = 1ULL << (v % 64);
#ifdef _MSC_VER
    lock ? _InterlockedOr64((volatile __int64 *)word, (__int64)bit)
         : _InterlockedAnd64((volatile __int64 *)word, (__int64)~bit);
#else
    lock ? __atomic_or_fetch(word, bit, __ATOMIC_SEQ_CST)
         : __atomic_and_fetch(word, ~bit, __ATOMIC_SEQ_CST);
#endif
    qemu_cond_signal(&d->cond);
}

static bool is_voice_locked(MCPXAPUState *d, uint16_t v)
{
    assert(v < MCPX_HW_MAX_VOICES);
    uint64_t mask = 1ULL << (v % 64);
    return (qatomic_read(&d->vp.voice_locked[v / 64]) & mask) != 0;
}

/* ============================================================
 * HRIR coefficient setter
 * ============================================================ */

static void set_hrir_coeff_tar(MCPXAPUState *d, int channel, int coeff_idx,
                               int8_t value)
{
    int entry = d->vp.hrtf.current_entry;
    d->vp.hrtf.entries[entry].hrir[channel][coeff_idx] = int8_to_float(value);
}

/* ============================================================
 * Front-End method dispatch
 * ============================================================ */

/* A stream's current list is empty. A waiting voice meets this every frame, so "waits" is said once per wait; going
 * off happens once and is always said. */
static void voice_log_no_packets(uint32_t v, int list, bool waits)
{
    if (!waits || !s_voice_log_waits[v])
        VOICE_LOG(v, "stream list %c has no packets, %s", list ? 'B' : 'A', waits ? "waits" : "goes off");
    s_voice_log_waits[v] = waits;
}

/* The front-end methods that the voice log shows; called before they are carried out. */
static void voice_log_method(MCPXAPUState *d, uint32_t method, uint32_t argument)
{
    uint16_t v;

    switch (method) {
    case NV1BA0_PIO_VOICE_ON:
        v = (uint16_t)(argument & NV1BA0_PIO_VOICE_ON_HANDLE);
        VOICE_LOG(v, "on, format %08X", voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT, 0xFFFFFFFF));
        if (v < MCPX_HW_MAX_VOICES)
            s_voice_log_waits[v] = false;
        break;
    case NV1BA0_PIO_VOICE_OFF:
        VOICE_LOG(argument & NV1BA0_PIO_VOICE_OFF_HANDLE, "off");
        break;
    case NV1BA0_PIO_VOICE_PAUSE:
        VOICE_LOG(argument & NV1BA0_PIO_VOICE_PAUSE_HANDLE, "%s",
                  argument & NV1BA0_PIO_VOICE_PAUSE_ACTION ? "pause" : "resume");
        break;
    case NV1BA0_PIO_SET_VOICE_SSL_A:
    case NV1BA0_PIO_SET_VOICE_SSL_B:
        VOICE_LOG(d->regs[NV_PAPU_FECV], "stream list %c: %u packets",
                  method == NV1BA0_PIO_SET_VOICE_SSL_A ? 'A' : 'B',
                  (unsigned)GET_MASK(argument, NV1BA0_PIO_SET_VOICE_SSL_A_COUNT));
        break;
    default:
        break;
    }
}

/* The front end does one thing at a time: a method of the title, or the frame thread's idle report. Held for one method
 * only, never while a trap waits for its handler, so the handler's own methods always pass. */
static atomic_flag s_fe_guard = ATOMIC_FLAG_INIT;

static void fe_guard_take(void)
{
    while (atomic_flag_test_and_set_explicit(&s_fe_guard, memory_order_acquire))
        SwitchToThread();
}

static void fe_guard_drop(void)
{
    atomic_flag_clear_explicit(&s_fe_guard, memory_order_release);
}

static void fe_method(MCPXAPUState *d, uint32_t method, uint32_t argument)
{
    if (s_voice_log)
        voice_log_method(d, method, argument);

    unsigned int slot;

    d->regs[NV_PAPU_FEDECMETH] = method;
    d->regs[NV_PAPU_FEDECPARAM] = argument;
    unsigned int selected_handle, list;

    switch (method) {
    case NV1BA0_PIO_VOICE_LOCK:
        voice_lock(d, (uint16_t)d->regs[NV_PAPU_FECV], argument & 1);
        break;

    case NV1BA0_PIO_SET_ANTECEDENT_VOICE:
        d->regs[NV_PAPU_FEAV] = argument;
        break;

    case NV1BA0_PIO_SYNC_NOTIFY:
        /* Methods run at once here, so every method before this one is done: notifier 0 reads done. Memory only, no
         * interrupt (DirectSound polls it). */
        stb_phys(address_space_memory, d->regs[NV_PAPU_FENADDR] + 15, NV1BA0_NOTIFICATION_STATUS_DONE_SUCCESS);
        break;

    case NV1BA0_PIO_SET_SE_RUN:
        break;   /* not modelled (apu_regs.h) */

    case NV1BA0_PIO_VOICE_ON: {
        selected_handle = argument & NV1BA0_PIO_VOICE_ON_HANDLE;

        bool locked = is_voice_locked(d, (uint16_t)selected_handle);
        if (!locked) voice_lock(d, (uint16_t)selected_handle, true);

        list = GET_MASK(d->regs[NV_PAPU_FEAV], NV_PAPU_FEAV_LST);
        if (list != NV1BA0_PIO_SET_ANTECEDENT_VOICE_LIST_INHERIT) {
            unsigned int top_reg = voice_list_regs[list - 1].top;
            voice_set_mask(d, (uint16_t)selected_handle,
                           NV_PAVS_VOICE_TAR_PITCH_LINK,
                           NV_PAVS_VOICE_TAR_PITCH_LINK_NEXT_VOICE_HANDLE,
                           d->regs[top_reg]);
            d->regs[top_reg] = selected_handle;
        } else {
            unsigned int antecedent_voice =
                GET_MASK(d->regs[NV_PAPU_FEAV], NV_PAPU_FEAV_VALUE);
            assert(antecedent_voice != 0xFFFF);

            uint32_t next_handle = voice_get_mask(
                d, (uint16_t)antecedent_voice, NV_PAVS_VOICE_TAR_PITCH_LINK,
                NV_PAVS_VOICE_TAR_PITCH_LINK_NEXT_VOICE_HANDLE);
            voice_set_mask(d, (uint16_t)selected_handle,
                           NV_PAVS_VOICE_TAR_PITCH_LINK,
                           NV_PAVS_VOICE_TAR_PITCH_LINK_NEXT_VOICE_HANDLE,
                           next_handle);
            voice_set_mask(d, (uint16_t)antecedent_voice,
                           NV_PAVS_VOICE_TAR_PITCH_LINK,
                           NV_PAVS_VOICE_TAR_PITCH_LINK_NEXT_VOICE_HANDLE,
                           selected_handle);
        }

        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_PAR_OFFSET,
                       NV_PAVS_VOICE_PAR_OFFSET_CBO, 0);
        d->vp.ssl[selected_handle].ssl_seg = 0;
        d->vp.ssl[selected_handle].ssl_index = 0;

        unsigned int ea_start = GET_MASK(argument, NV1BA0_PIO_VOICE_ON_ENVA);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_PAR_STATE,
                       NV_PAVS_VOICE_PAR_STATE_EACUR, ea_start);
        if (ea_start == NV_PAVS_VOICE_PAR_STATE_EFCUR_DELAY) {
            uint16_t delay_time =
                (uint16_t)voice_get_mask(d, (uint16_t)selected_handle,
                    NV_PAVS_VOICE_CFG_ENV0, NV_PAVS_VOICE_CFG_ENV0_EA_DELAYTIME);
            voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                           NV_PAVS_VOICE_CUR_ECNT_EACOUNT, delay_time * 16);
        } else if (ea_start == NV_PAVS_VOICE_PAR_STATE_EFCUR_ATTACK) {
            voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                           NV_PAVS_VOICE_CUR_ECNT_EACOUNT, 0);
        } else if (ea_start == NV_PAVS_VOICE_PAR_STATE_EFCUR_HOLD) {
            uint16_t hold_time =
                (uint16_t)voice_get_mask(d, (uint16_t)selected_handle,
                    NV_PAVS_VOICE_CFG_ENVA, NV_PAVS_VOICE_CFG_ENVA_EA_HOLDTIME);
            voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                           NV_PAVS_VOICE_CUR_ECNT_EACOUNT, hold_time * 16);
        }

        unsigned int ef_start = GET_MASK(argument, NV1BA0_PIO_VOICE_ON_ENVF);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_PAR_STATE,
                       NV_PAVS_VOICE_PAR_STATE_EFCUR, ef_start);
        if (ef_start == NV_PAVS_VOICE_PAR_STATE_EFCUR_DELAY) {
            uint16_t delay_time =
                (uint16_t)voice_get_mask(d, (uint16_t)selected_handle,
                    NV_PAVS_VOICE_CFG_ENV1, NV_PAVS_VOICE_CFG_ENV0_EA_DELAYTIME);
            voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                           NV_PAVS_VOICE_CUR_ECNT_EFCOUNT, delay_time * 16);
        } else if (ef_start == NV_PAVS_VOICE_PAR_STATE_EFCUR_ATTACK) {
            voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                           NV_PAVS_VOICE_CUR_ECNT_EFCOUNT, 0);
        } else if (ef_start == NV_PAVS_VOICE_PAR_STATE_EFCUR_HOLD) {
            uint16_t hold_time =
                (uint16_t)voice_get_mask(d, (uint16_t)selected_handle,
                    NV_PAVS_VOICE_CFG_ENVF, NV_PAVS_VOICE_CFG_ENVA_EA_HOLDTIME);
            voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                           NV_PAVS_VOICE_CUR_ECNT_EFCOUNT, hold_time * 16);
        }

        voice_reset_filters(d, (uint16_t)selected_handle);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_PAR_STATE,
                       NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE, 1);

        if (!locked) voice_lock(d, (uint16_t)selected_handle, false);
        break;
    }

    case NV1BA0_PIO_VOICE_RELEASE: {
        selected_handle = argument & NV1BA0_PIO_VOICE_ON_HANDLE;

        bool locked = is_voice_locked(d, (uint16_t)selected_handle);
        if (!locked) voice_lock(d, (uint16_t)selected_handle, true);

        uint16_t rr;
        rr = (uint16_t)voice_get_mask(d, (uint16_t)selected_handle,
            NV_PAVS_VOICE_TAR_LFO_ENV, NV_PAVS_VOICE_TAR_LFO_ENV_EA_RELEASERATE);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                       NV_PAVS_VOICE_CUR_ECNT_EACOUNT, rr * 16);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_PAR_STATE,
                       NV_PAVS_VOICE_PAR_STATE_EACUR,
                       NV_PAVS_VOICE_PAR_STATE_EFCUR_RELEASE);

        rr = (uint16_t)voice_get_mask(d, (uint16_t)selected_handle,
            NV_PAVS_VOICE_CFG_MISC, NV_PAVS_VOICE_CFG_MISC_EF_RELEASERATE);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_CUR_ECNT,
                       NV_PAVS_VOICE_CUR_ECNT_EFCOUNT, rr * 16);
        voice_set_mask(d, (uint16_t)selected_handle, NV_PAVS_VOICE_PAR_STATE,
                       NV_PAVS_VOICE_PAR_STATE_EFCUR,
                       NV_PAVS_VOICE_PAR_STATE_EFCUR_RELEASE);

        if (!locked) voice_lock(d, (uint16_t)selected_handle, false);
        break;
    }

    case NV1BA0_PIO_VOICE_OFF:
        voice_off(d, (uint16_t)(argument & NV1BA0_PIO_VOICE_OFF_HANDLE));
        break;

    case NV1BA0_PIO_VOICE_PAUSE:
        voice_set_mask(d, (uint16_t)(argument & NV1BA0_PIO_VOICE_PAUSE_HANDLE),
                       NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_PAUSED,
                       (argument & NV1BA0_PIO_VOICE_PAUSE_ACTION) != 0);
        break;

    case NV1BA0_PIO_SET_CURRENT_HRTF_ENTRY:
        d->vp.hrtf.current_entry =
            GET_MASK(argument, NV1BA0_PIO_SET_CURRENT_HRTF_ENTRY_HANDLE);
        break;

    case NV1BA0_PIO_SET_CURRENT_VOICE:
        d->regs[NV_PAPU_FECV] = argument;
        break;

    case NV1BA0_PIO_SET_VOICE_CFG_VBIN:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_VBIN, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_FMT:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_FMT, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_ENV0:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_ENV0, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_ENVA:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_ENVA, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_ENV1:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_ENV1, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_ENVF:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_ENVF, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_MISC:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CFG_MISC, 0xFFFFFFFF, argument);
        break;

    case NV1BA0_PIO_SET_VOICE_TAR_HRTF: {
        int handle = GET_MASK(argument, NV1BA0_PIO_SET_VOICE_TAR_HRTF_HANDLE);
        int current_voice = d->regs[NV_PAPU_FECV];
        voice_set_mask(d, (uint16_t)current_voice,
                       NV_PAVS_VOICE_CFG_HRTF_TARGET,
                       NV_PAVS_VOICE_CFG_HRTF_TARGET_HANDLE, handle);
        if (current_voice < MCPX_HW_MAX_3D_VOICES &&
            handle != HRTF_NULL_HANDLE) {
            assert(handle < HRTF_ENTRY_COUNT);
            hrtf_filter_set_target_params(&d->vp.filters[current_voice].hrtf,
                                          d->vp.hrtf.entries[handle].hrir,
                                          d->vp.hrtf.entries[handle].itd);
        }
        break;
    }

    case NV1BA0_PIO_SET_VOICE_TAR_VOLA:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_VOLA, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_TAR_VOLB:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_VOLB, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_TAR_VOLC:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_VOLC, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_LFO_ENV:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_LFO_ENV, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_TAR_FCA:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_FCA, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_TAR_FCB:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_FCB, 0xFFFFFFFF, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_TAR_PITCH:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_TAR_PITCH_LINK,
                       NV_PAVS_VOICE_TAR_PITCH_LINK_PITCH,
                       (argument & NV1BA0_PIO_SET_VOICE_TAR_PITCH_STEP) >> 16);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_BUF_BASE:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CUR_PSL_START,
                       NV_PAVS_VOICE_CUR_PSL_START_BA, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_BUF_LBO:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_CUR_PSH_SAMPLE,
                       NV_PAVS_VOICE_CUR_PSH_SAMPLE_LBO, argument);
        break;
    case NV1BA0_PIO_SET_VOICE_BUF_CBO:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_PAR_OFFSET,
                       NV_PAVS_VOICE_PAR_OFFSET_CBO, argument);
        if (d->regs[NV_PAPU_FECV] < MCPX_HW_MAX_VOICES)
            seek_post(d->regs[NV_PAPU_FECV], argument);
        break;
    case NV1BA0_PIO_SET_VOICE_CFG_BUF_EBO:
        voice_set_mask(d, (uint16_t)d->regs[NV_PAPU_FECV],
                       NV_PAVS_VOICE_PAR_NEXT,
                       NV_PAVS_VOICE_PAR_NEXT_EBO, argument);
        break;

    case NV1BA0_PIO_SET_CURRENT_INBUF_SGE:
        d->vp.inbuf_sge_handle = argument & NV1BA0_PIO_SET_CURRENT_INBUF_SGE_HANDLE;
        break;

    case NV1BA0_PIO_SET_CURRENT_INBUF_SGE_OFFSET: {
        hwaddr sge_address =
            d->regs[NV_PAPU_VPSGEADDR] + d->vp.inbuf_sge_handle * 8;
        stl_le_phys(address_space_memory, sge_address,
                    argument & NV1BA0_PIO_SET_CURRENT_INBUF_SGE_OFFSET_PARAMETER);
        break;
    }

    case NV1BA0_PIO_SET_CURRENT_OUTBUF_SGE:
        d->vp.outbuf_sge_handle =
            argument & NV1BA0_PIO_SET_CURRENT_OUTBUF_SGE_HANDLE;
        break;

    case NV1BA0_PIO_SET_CURRENT_OUTBUF_SGE_OFFSET: {
        hwaddr sge_address =
            d->regs[NV_PAPU_VPSGEADDR] + d->vp.outbuf_sge_handle * 8;
        stl_le_phys(address_space_memory, sge_address,
                    argument & NV1BA0_PIO_SET_CURRENT_OUTBUF_SGE_OFFSET_PARAMETER);
        break;
    }

    case NV1BA0_PIO_SET_VOICE_SSL_A: {
        int ssl = 0;
        int current_voice = d->regs[NV_PAPU_FECV];
        assert(current_voice < MCPX_HW_MAX_VOICES);
        d->vp.ssl[current_voice].base[ssl] =
            GET_MASK(argument, NV1BA0_PIO_SET_VOICE_SSL_A_BASE);
        d->vp.ssl[current_voice].count[ssl] =
            (uint8_t)GET_MASK(argument, NV1BA0_PIO_SET_VOICE_SSL_A_COUNT);
        break;
    }
    case NV1BA0_PIO_SET_VOICE_SSL_B: {
        int ssl = 1;
        int current_voice = d->regs[NV_PAPU_FECV];
        assert(current_voice < MCPX_HW_MAX_VOICES);
        d->vp.ssl[current_voice].base[ssl] =
            GET_MASK(argument, NV1BA0_PIO_SET_VOICE_SSL_A_BASE);
        d->vp.ssl[current_voice].count[ssl] =
            (uint8_t)GET_MASK(argument, NV1BA0_PIO_SET_VOICE_SSL_A_COUNT);
        break;
    }

    case NV1BA0_PIO_SET_CURRENT_SSL: {
        assert((argument & 0x3f) == 0);
        assert(argument < (MCPX_HW_MAX_SSL_PRDS * NV_PSGE_SIZE));
        d->vp.ssl_base_page = argument;
        break;
    }

    case NV1BA0_PIO_SET_HRTF_SUBMIXES:
        d->vp.hrtf_submix[0] = (uint8_t)((argument >> 0) & 0x1f);
        d->vp.hrtf_submix[1] = (uint8_t)((argument >> 8) & 0x1f);
        d->vp.hrtf_submix[2] = (uint8_t)((argument >> 16) & 0x1f);
        d->vp.hrtf_submix[3] = (uint8_t)((argument >> 24) & 0x1f);
        {   static uint32_t last = 0xFFFFFFFFu;
            if (argument != last && getenv("RECOMP_APU_BIN_STATS"))
                fprintf(stderr, "[APU] HRTF submix bins %u %u %u %u\n", d->vp.hrtf_submix[0],
                        d->vp.hrtf_submix[1], d->vp.hrtf_submix[2], d->vp.hrtf_submix[3]);
            last = argument;
        }
        break;

    case NV1BA0_PIO_SET_HRTF_HEADROOM:
        d->vp.hrtf_headroom = (uint8_t)(argument & NV1BA0_PIO_SET_HRTF_HEADROOM_AMOUNT);
        break;

    case SE2FE_IDLE_VOICE:
        if (d->regs[NV_PAPU_FETFORCE1] & NV_PAPU_FETFORCE1_SE2FE_IDLE_VOICE) {
            d->regs[NV_PAPU_FECTL] &= ~NV_PAPU_FECTL_FEMETHMODE;
            d->regs[NV_PAPU_FECTL] |= NV_PAPU_FECTL_FEMETHMODE_TRAPPED;
            d->regs[NV_PAPU_FECTL] &= ~NV_PAPU_FECTL_FETRAPREASON;
            d->regs[NV_PAPU_FECTL] |= NV_PAPU_FECTL_FETRAPREASON_REQUESTED;
            qatomic_or(&d->regs[NV_PAPU_ISTS], NV_PAPU_ISTS_FETINTSTS);   /* once per trap (update_irq) */
            __atomic_store_n(&d->set_irq, true, __ATOMIC_RELEASE);   /* after the ISTS bit */
        }
        break;

    default:
        /* Handle range-based cases that can't use case ranges in MSVC */
        if (method >= NV1BA0_PIO_SET_HRIR && method < NV1BA0_PIO_SET_HRIR_X) {
            assert(d->vp.hrtf.current_entry < HRTF_ENTRY_COUNT);
            slot = (method - NV1BA0_PIO_SET_HRIR) / 4;
            int8_t left0 = (int8_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_LEFT0);
            int8_t right0 = (int8_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_RIGHT0);
            int8_t left1 = (int8_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_LEFT1);
            int8_t right1 = (int8_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_RIGHT1);
            int coeff_idx = slot * 2;
            set_hrir_coeff_tar(d, 0, coeff_idx, left0);
            set_hrir_coeff_tar(d, 1, coeff_idx, right0);
            set_hrir_coeff_tar(d, 0, coeff_idx + 1, left1);
            set_hrir_coeff_tar(d, 1, coeff_idx + 1, right1);
        } else if (method == NV1BA0_PIO_SET_HRIR_X) {
            assert(d->vp.hrtf.current_entry < HRTF_ENTRY_COUNT);
            int8_t left30 = (int8_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_X_LEFT30);
            int8_t right30 = (int8_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_X_RIGHT30);
            int16_t itd = (int16_t)GET_MASK(argument, NV1BA0_PIO_SET_HRIR_X_ITD);
            set_hrir_coeff_tar(d, 0, 30, left30);
            set_hrir_coeff_tar(d, 1, 30, right30);
            d->vp.hrtf.entries[d->vp.hrtf.current_entry].itd = s6p9_to_float(itd);
        } else if (method >= NV1BA0_PIO_SET_SSL_SEGMENT_OFFSET &&
                   method < NV1BA0_PIO_SET_SSL_SEGMENT_LENGTH + 8 * 64) {
            assert((method & 0x3) == 0);
            hwaddr addr = d->regs[NV_PAPU_VPSSLADDR]
                          + (d->vp.ssl_base_page * 8)
                          + (method - NV1BA0_PIO_SET_SSL_SEGMENT_OFFSET);
            stl_le_phys(address_space_memory, addr, argument);
        } else if (method >= NV1BA0_PIO_SET_SUBMIX_HEADROOM &&
                   method <= NV1BA0_PIO_SET_SUBMIX_HEADROOM + 4 * (NUM_MIXBINS - 1)) {
            assert((method & 3) == 0);
            slot = (method - NV1BA0_PIO_SET_SUBMIX_HEADROOM) / 4;
            d->vp.submix_headroom[slot] =
                (uint8_t)(argument & NV1BA0_PIO_SET_SUBMIX_HEADROOM_AMOUNT);
        } else if ((method >= NV1BA0_PIO_SET_OUTBUF_BA &&
                    method < NV1BA0_PIO_SET_OUTBUF_BA + 32) ||
                   (method >= NV1BA0_PIO_SET_OUTBUF_LEN &&
                    method < NV1BA0_PIO_SET_OUTBUF_LEN + 32)) {
            /* Outbuf base/length - ignore for now */
        } else {
            /* Unknown method - silently ignore */
            DPRINTF("Unknown FE method: 0x%08X arg=0x%08X\n", method, argument);
        }
        break;
    }
}

/* ============================================================
 * VP MMIO read/write (exposed to apu_core.c)
 * ============================================================ */

uint64_t mcpx_apu_vp_read(void *opaque, hwaddr addr, unsigned int size)
{
    (void)opaque; (void)size;

    switch (addr) {
    case NV1BA0_PIO_FREE:
        return 0x80; /* Always pretend queue is empty */
    default:
        break;
    }
    return 0;
}

void mcpx_apu_vp_write(void *opaque, hwaddr addr, uint64_t val,
                        unsigned int size)
{
    MCPXAPUState *d = (MCPXAPUState *)opaque;
    (void)size;
    if (s_fe_trace_budget > 0) {
        s_fe_trace_budget--;
        fprintf(stderr, "[apu-fe] method=%04X data=%08X\n", (unsigned int)addr, (uint32_t)val);
    }
    /* Dispatch known methods through fe_method */
    fe_guard_take();
    fe_method(d, (uint32_t)addr, (uint32_t)val);
    fe_guard_drop();
}

/* ============================================================
 * SGE data pointer resolution
 * ============================================================ */

static hwaddr get_data_ptr(hwaddr sge_base, unsigned int max_sge, uint32_t addr)
{
    unsigned int entry = addr / TARGET_PAGE_SIZE;
    assert(entry <= max_sge);
    uint32_t prd_address =
        ldl_le_phys(address_space_memory, sge_base + entry * 4 * 2);
    return prd_address + addr % TARGET_PAGE_SIZE;
}

/* ============================================================
 * Envelope processing
 * ============================================================ */

static float voice_step_envelope(MCPXAPUState *d, uint16_t v, uint32_t reg_0,
                           uint32_t reg_a, uint32_t rr_reg, uint32_t rr_mask,
                           uint32_t lvl_reg, uint32_t lvl_mask,
                           uint32_t count_mask, uint32_t cur_mask)
{
    uint8_t cur = (uint8_t)voice_get_mask(d, v, NV_PAVS_VOICE_PAR_STATE, cur_mask);
    switch (cur) {
    case NV_PAVS_VOICE_PAR_STATE_EFCUR_OFF:
        voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, 0);
        voice_set_mask(d, v, lvl_reg, lvl_mask, 0xFF);
        return 1.0f;

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_DELAY: {
        uint16_t count =
            (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask);
        voice_set_mask(d, v, lvl_reg, lvl_mask, 0x00);
        if (count == 0) {
            cur++;
            voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE, cur_mask, cur);
        } else {
            count--;
        }
        voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, count);
        return 0.0f;
    }

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_ATTACK: {
        uint16_t count =
            (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask);
        uint16_t attack_rate =
            (uint16_t)voice_get_mask(d, v, reg_0, NV_PAVS_VOICE_CFG_ENV0_EA_ATTACKRATE);
        float value;
        if (attack_rate == 0) {
            value = 255.0f;
        } else {
            if (count <= (uint32_t)(attack_rate * 16)) {
                value = (count * 0xFF) / (float)(attack_rate * 16);
            } else {
                value = 255.0f;
            }
        }
        voice_set_mask(d, v, lvl_reg, lvl_mask, (uint32_t)value);
        if (count == (uint32_t)(attack_rate * 16)) {
            cur++;
            voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE, cur_mask, cur);
            uint16_t hold_time =
                (uint16_t)voice_get_mask(d, v, reg_a, NV_PAVS_VOICE_CFG_ENVA_EA_HOLDTIME);
            count = hold_time * 16;
        } else {
            count++;
        }
        voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, count);
        return value / 255.0f;
    }

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_HOLD: {
        uint16_t count =
            (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask);
        voice_set_mask(d, v, lvl_reg, lvl_mask, 0xFF);
        if (count == 0) {
            cur++;
            voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE, cur_mask, cur);
            uint16_t decay_rate =
                (uint16_t)voice_get_mask(d, v, reg_a, NV_PAVS_VOICE_CFG_ENVA_EA_DECAYRATE);
            count = decay_rate * 16;
        } else {
            count--;
        }
        voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, count);
        return 1.0f;
    }

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_DECAY: {
        uint16_t count =
            (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask);
        uint16_t decay_rate =
            (uint16_t)voice_get_mask(d, v, reg_a, NV_PAVS_VOICE_CFG_ENVA_EA_DECAYRATE);
        uint8_t sustain_level =
            (uint8_t)voice_get_mask(d, v, reg_a, NV_PAVS_VOICE_CFG_ENVA_EA_SUSTAINLEVEL);
        float value;
        if (decay_rate == 0) {
            value = 0.0f;
        } else {
            value = 255.0f * powf(0.99988799f, (decay_rate * 16 - count) *
                                                   4096.0f / decay_rate);
        }
        if (value <= (sustain_level + 0.2f) || (value > 255.0f)) {
            cur++;
            voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE, cur_mask, cur);
        } else {
            count--;
            voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, count);
            voice_set_mask(d, v, lvl_reg, lvl_mask, (uint32_t)value);
        }
        return value / 255.0f;
    }

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_SUSTAIN: {
        uint8_t sustain_level =
            (uint8_t)voice_get_mask(d, v, reg_a, NV_PAVS_VOICE_CFG_ENVA_EA_SUSTAINLEVEL);
        voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, 0x00);
        voice_set_mask(d, v, lvl_reg, lvl_mask, sustain_level);
        return sustain_level / 255.0f;
    }

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_RELEASE: {
        uint16_t count =
            (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask);
        uint16_t release_rate = (uint16_t)voice_get_mask(d, v, rr_reg, rr_mask);
        if (release_rate == 0) count = 0;
        float value = 0;
        if (count == 0) {
            voice_set_mask(d, v, NV_PAVS_VOICE_PAR_STATE, cur_mask, ++cur);
        } else {
            float pos = clampf(1 - count / (release_rate * 16.0f), 0, 1);
            uint8_t lvl = (uint8_t)voice_get_mask(d, v, lvl_reg, lvl_mask);
            value = powf((float)M_E, -6.91f * pos) * lvl;
            count--;
            voice_set_mask(d, v, NV_PAVS_VOICE_CUR_ECNT, count_mask, count);
        }
        return value / 255.0f;
    }

    case NV_PAVS_VOICE_PAR_STATE_EFCUR_FORCE_RELEASE:
        if (count_mask == NV_PAVS_VOICE_CUR_ECNT_EACOUNT) {
            VOICE_LOG(v, "release ended, goes off");
            voice_off(d, v);
        }
        return 0.0f;

    default:
        fprintf(stderr, "[APU] Unknown envelope state 0x%x\n", cur);
        return 0.0f;
    }
}

/* ============================================================
 * Sample fetching from voice buffers
 * ============================================================ */

/* ---- Ring watch: stale reads of a software-refilled ring ----
 * A title that mixes in software and plays the result through a looping voice
 * must write new data into each position before the VP comes round to it
 * again; a position that still holds what the previous lap played is a stale
 * read (an audible repeat). The watch keeps, per voice and position, whether
 * the position was seen before and a fingerprint of what was read there.
 *
 * Positions past RING_WATCH_POSITIONS are not watched. The tables are static,
 * zero-filled storage (no allocation): the OS backs only the pages of the
 * voices and positions actually visited. */
#define RING_WATCH_POSITIONS 8192

typedef struct {
    uint8_t  seen[RING_WATCH_POSITIONS / 8];  /* bit p: position p has a fingerprint */
    uint32_t print[RING_WATCH_POSITIONS];     /* fingerprint of the latest read of p */
} RingWatchTable;

typedef enum { RING_VISIT_FIRST, RING_VISIT_SAME, RING_VISIT_NEW } RingVisit;

static RingWatchTable s_ring_tables[MCPX_HW_MAX_VOICES];
static struct {
    uint32_t unchanged;   /* revisits that found the fingerprint of the lap before */
    uint32_t refreshed;   /* first visits and revisits that found new data */
} s_ring_counts[MCPX_HW_MAX_VOICES];

/* Fingerprint of one decoded frame from its raw channel words (unsigned,
 * wrapping): the word itself for mono, a multiplicative mix for stereo. */
static uint32_t frame_fingerprint(const uint32_t raw[2], unsigned int channels)
{
    return channels == 2 ? raw[0] * 0x9E3779B1u + raw[1] : raw[0];
}

/* Classifies one read of position p and leaves its fingerprint for the next
 * lap. The first read of a position only fills it in. */
static RingVisit ring_watch_visit(RingWatchTable *t, uint32_t p, uint32_t print)
{
    const uint8_t bit = (uint8_t)(1u << (p & 7));
    RingVisit kind;

    if (!(t->seen[p >> 3] & bit)) {
        t->seen[p >> 3] |= bit;
        kind = RING_VISIT_FIRST;
    } else {
        kind = t->print[p] == print ? RING_VISIT_SAME : RING_VISIT_NEW;
    }
    t->print[p] = print;
    return kind;
}

/* Counts one read. Silence (fingerprint 0) is skipped: a silent position
 * reads the same whether or not the title refilled it. A first visit counts
 * with the refreshed ones, since the data there is new to the watch. */
static void ring_watch_note(uint32_t v, uint32_t p, uint32_t print)
{
    if (print == 0 || p >= RING_WATCH_POSITIONS)
        return;
    if (ring_watch_visit(&s_ring_tables[v], p, print) == RING_VISIT_SAME)
        __atomic_fetch_add(&s_ring_counts[v].unchanged, 1, __ATOMIC_RELAXED);
    else
        __atomic_fetch_add(&s_ring_counts[v].refreshed, 1, __ATOMIC_RELAXED);
}

/* The ring counts of all voices since the last call. Each counter is taken and emptied in one step, so a read counted
 * meanwhile stays for the next call. A voice that mostly repeats itself is a looping sample, not a ring that the
 * title refills: it is left out. */
void mcpx_apu_ring_stats(uint32_t *stale, uint32_t *total)
{
    *stale = 0;
    *total = 0;
    for (int v = 0; v < MCPX_HW_MAX_VOICES; v++) {
        uint32_t unchanged = __atomic_exchange_n(&s_ring_counts[v].unchanged, 0, __ATOMIC_RELAXED);
        uint32_t refreshed = __atomic_exchange_n(&s_ring_counts[v].refreshed, 0, __ATOMIC_RELAXED);
        if (refreshed > unchanged) {
            *stale += unchanged;
            *total += unchanged + refreshed;
        }
    }
}

static int voice_get_samples(MCPXAPUState *d, uint32_t v, float samples[][2],
                       int num_samples_requested)
{
    assert(v < MCPX_HW_MAX_VOICES);
    bool stereo = voice_get_mask(d, (uint16_t)v, NV_PAVS_VOICE_CFG_FMT,
                                 NV_PAVS_VOICE_CFG_FMT_STEREO) != 0;
    unsigned int channels = stereo ? 2 : 1;
    unsigned int sample_size = voice_get_mask(
        d, (uint16_t)v, NV_PAVS_VOICE_CFG_FMT, NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE);
    unsigned int container_sizes[4] = { 1, 2, 0, 4 };
    unsigned int container_size_index = voice_get_mask(
        d, (uint16_t)v, NV_PAVS_VOICE_CFG_FMT, NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE);
    unsigned int container_size = container_sizes[container_size_index];
    bool stream = voice_get_mask(d, (uint16_t)v, NV_PAVS_VOICE_CFG_FMT,
                                 NV_PAVS_VOICE_CFG_FMT_DATA_TYPE) != 0;
    bool paused = voice_get_mask(d, (uint16_t)v, NV_PAVS_VOICE_PAR_STATE,
                                 NV_PAVS_VOICE_PAR_STATE_PAUSED) != 0;
    bool loop = voice_get_mask(d, (uint16_t)v, NV_PAVS_VOICE_CFG_FMT,
                               NV_PAVS_VOICE_CFG_FMT_LOOP) != 0;
    uint32_t ebo = voice_get_mask(d, (uint16_t)v, NV_PAVS_VOICE_PAR_NEXT,
                                  NV_PAVS_VOICE_PAR_NEXT_EBO);
    uint32_t cbo = voice_get_mask(d, (uint16_t)v, NV_PAVS_VOICE_PAR_OFFSET,
                                  NV_PAVS_VOICE_PAR_OFFSET_CBO);
    uint32_t lbo = voice_get_mask(d, (uint16_t)v, NV_PAVS_VOICE_CUR_PSH_SAMPLE,
                                  NV_PAVS_VOICE_CUR_PSH_SAMPLE_LBO);
    uint32_t ba = voice_get_mask(d, (uint16_t)v, NV_PAVS_VOICE_CUR_PSL_START,
                                 NV_PAVS_VOICE_CUR_PSL_START_BA);
    unsigned int samples_per_block =
        1 + voice_get_mask(d, (uint16_t)v, NV_PAVS_VOICE_CFG_FMT,
                           NV_PAVS_VOICE_CFG_FMT_SAMPLES_PER_BLOCK);
    bool persist = voice_get_mask(d, (uint16_t)v, NV_PAVS_VOICE_CFG_FMT,
                                  NV_PAVS_VOICE_CFG_FMT_PERSIST) != 0;

    int ssl_index = 0, ssl_seg = 0, page = 0, count = 0;
    int seg_len = 0, seg_cs = 0, seg_spb = 0, seg_s = 0;
    hwaddr segment_offset = 0;
    uint32_t segment_length = 0;
    size_t block_size;

    int adpcm_block_index = -1;
    /* Ring watch filter: only looping, non-stream voices of 1024 samples or
     * more are reported on. A guess at which loops can be software rings;
     * it keeps short one-shot loops out of the report, nothing more. */
    bool ring_track = !stream && loop && ebo + 1 >= 1024;
    uint32_t adpcm_block[36 * 2 / 4];
    int16_t adpcm_decoded[65 * 2];

    voice_set_mask(d, (uint16_t)v, NV_PAVS_VOICE_PAR_STATE,
                   NV_PAVS_VOICE_PAR_STATE_NEW_VOICE, 0);

    if (paused) return -1;

    if (stream) {
        if (!persist) {
            int eacur = voice_get_mask(d, (uint16_t)v, NV_PAVS_VOICE_PAR_STATE,
                                       NV_PAVS_VOICE_PAR_STATE_EACUR);
            if (eacur < NV_PAVS_VOICE_PAR_STATE_EFCUR_RELEASE) {
                voice_off(d, (uint16_t)v);
                return -1;
            }
        }

        assert(!loop);
        ssl_index = d->vp.ssl[v].ssl_index;
        ssl_seg = d->vp.ssl[v].ssl_seg;
        page = d->vp.ssl[v].base[ssl_index] + ssl_seg;
        count = d->vp.ssl[v].count[ssl_index];

        if (count == 0) {
            if (s_voice_log)
                voice_log_no_packets(v, ssl_index, persist);
            const bool cut_short = cbo != 0 || ssl_seg != 0;   /* the title emptied a list that was being played */
            voice_set_mask(d, (uint16_t)v, NV_PAVS_VOICE_PAR_OFFSET,
                           NV_PAVS_VOICE_PAR_OFFSET_CBO, 0);
            d->vp.ssl[v].ssl_seg = 0;
            if (!persist) {
                d->vp.ssl[v].ssl_index = 0;
                voice_off(d, (uint16_t)v);
            } else if (cut_short) {
                /* Not while merely waiting: the title may have filled the list since `count` was read, and a DONE now
                 * would report a packet that was never played. It drops the packet and fills the other list, this
                 * voice waits on this one, and the stream stands still (tests/test_apu_stream_wait.c). */
                set_notify_status(d, v, MCPX_HW_NOTIFIER_SSLA_DONE +
                                  d->vp.ssl[v].ssl_index,
                                  NV1BA0_NOTIFICATION_STATUS_DONE_SUCCESS);
            }
            return -1;
        }
        if (s_voice_log)
            s_voice_log_waits[v] = false;

        hwaddr addr = d->regs[NV_PAPU_VPSSLADDR] + page * 8;
        segment_offset = ldl_le_phys(address_space_memory, addr);
        segment_length = ldl_le_phys(address_space_memory, addr + 4);
        assert(segment_offset != 0);
        assert(segment_length != 0);
        seg_len = (segment_length >> 0) & 0xffff;
        seg_cs = (segment_length >> 16) & 3;
        seg_spb = (segment_length >> 18) & 0x1f;
        seg_s = (segment_length >> 23) & 1;
        container_size_index = seg_cs;
        if (seg_cs == NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE_ADPCM) {
            sample_size = NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S24;
        }
        assert(seg_len > 0);
        ebo = seg_len - 1;
    }

    bool adpcm =
        (container_size_index == NV_PAVS_VOICE_CFG_FMT_CONTAINER_SIZE_ADPCM);

    if (adpcm) {
        block_size = 36;
    } else {
        block_size = container_size;
    }
    block_size *= samples_per_block;

    int sample_count = 0;
    for (; (sample_count < num_samples_requested) && (cbo <= ebo);
         sample_count++, cbo++) {
        if (adpcm) {
            unsigned int block_index = cbo / ADPCM_SAMPLES_PER_BLOCK;
            unsigned int block_position = cbo % ADPCM_SAMPLES_PER_BLOCK;
            if (adpcm_block_index != (int)block_index) {
                uint32_t linear_addr = block_index * (uint32_t)block_size;
                if (stream) {
                    hwaddr addr = segment_offset + linear_addr;
                    memcpy(adpcm_block, apu_phys(addr), block_size);
                } else {
                    linear_addr += ba;
                    for (unsigned int word_index = 0;
                         word_index < (9 * samples_per_block); word_index++) {
                        hwaddr addr = get_data_ptr(d->regs[NV_PAPU_VPSGEADDR],
                                                   0xFFFFFFFF, linear_addr);
                        adpcm_block[word_index] =
                            ldl_le_phys(address_space_memory, addr);
                        linear_addr += 4;
                    }
                }
                adpcm_decode_block(adpcm_decoded, (uint8_t *)adpcm_block,
                                   block_size, channels);
                adpcm_block_index = block_index;
            }

            samples[sample_count][0] =
                int16_to_float(adpcm_decoded[block_position * channels]);
            if (stereo) {
                samples[sample_count][1] = int16_to_float(
                    adpcm_decoded[block_position * channels + 1]);
            }
        } else {
            hwaddr addr;
            if (stream) {
                addr = segment_offset + cbo * block_size;
            } else {
                uint32_t linear_addr = ba + cbo * (uint32_t)block_size;
                addr = get_data_ptr(d->regs[NV_PAPU_VPSGEADDR], 0xFFFFFFFF,
                                    linear_addr);
            }

            uint32_t raw[2] = { 0, 0 };
            for (unsigned int channel = 0; channel < channels; channel++) {
                uint32_t ival = 0;
                float fval;
                switch (sample_size) {
                case NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_U8:
                    ival = ldub_phys(address_space_memory, addr);
                    fval = uint8_to_float((uint8_t)(ival & 0xff));
                    break;
                case NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S16:
                    ival = lduw_le_phys(address_space_memory, addr);
                    fval = int16_to_float((int16_t)(ival & 0xffff));
                    break;
                case NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S24:
                    ival = ldl_le_phys(address_space_memory, addr);
                    fval = int24_to_float(ival);
                    break;
                case NV_PAVS_VOICE_CFG_FMT_SAMPLE_SIZE_S32:
                    ival = ldl_le_phys(address_space_memory, addr);
                    fval = int32_to_float(ival);
                    break;
                default:
                    fval = 0.0f;
                    break;
                }
                samples[sample_count][channel] = fval;
                addr += container_size;
                raw[channel] = ival;
            }
            if (ring_track)
                ring_watch_note(v, cbo, frame_fingerprint(raw, channels));
        }

        if (!stereo) {
            samples[sample_count][1] = samples[sample_count][0];
        }
    }

    /* Past the end only once sample EBO itself was read (the loop above reads
     * CBO..EBO inclusive). `cbo >= ebo` also fired when a block of requested
     * samples ended just before EBO, so EBO was skipped: a loop 32k+1 samples
     * long lost a sample every lap, and a stream segment its last one
     * (tests/test_apu_loop_end.c). xemu has the same check. */
    if (cbo > ebo) {
        if (stream) {
            d->vp.ssl[v].ssl_seg += 1;
            cbo = 0;
            if (d->vp.ssl[v].ssl_seg < d->vp.ssl[v].count[ssl_index]) {
                /* Move to next segment */
            } else {
                int next_index = (ssl_index + 1) % 2;
                d->vp.ssl[v].ssl_index = next_index;
                d->vp.ssl[v].ssl_seg = 0;
                set_notify_status(d, v, MCPX_HW_NOTIFIER_SSLA_DONE + ssl_index,
                                  NV1BA0_NOTIFICATION_STATUS_DONE_SUCCESS);
            }
        } else {
            if (loop) {
                cbo = lbo;
            } else {
                cbo = ebo;
                VOICE_LOG(v, "sample ended at %X, goes off", ebo);
                voice_off(d, (uint16_t)v);
            }
        }
    }

    voice_set_mask(d, (uint16_t)v, NV_PAVS_VOICE_PAR_OFFSET,
                   NV_PAVS_VOICE_PAR_OFFSET_CBO, cbo);
    return sample_count;
}

/* ============================================================
 * Voice resampling
 * ============================================================ */

/* Takes the next source frame, fetching a new NUM_SAMPLES_PER_FRAME block
 * from the voice when the last one is used up. Returns 0 if the voice is
 * inactive or has nothing to give. */
static int resampler_read(MCPXAPUState *d, uint16_t v, VoiceResampler *r, float frame[2])
{
    if (r->left == 0) {
        int got;
        if (!voice_get_mask(d, v, NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE))
            return 0;
        memset(r->src, 0, sizeof r->src);
        got = voice_get_samples(d, v, r->src, NUM_SAMPLES_PER_FRAME);
        if (got <= 0)
            return 0;
        r->next = 0;
        r->left = got;
    }
    frame[0] = r->src[r->next][0];
    frame[1] = r->src[r->next][1];
    r->next++;
    r->left--;
    return 1;
}

/* At startup, extend the first source sample across the history window. */
static void resampler_prime(VoiceResampler *r, const float frame[2])
{
    for (int k = 0; k < 4; k++) {
        r->hist[k][0] = frame[0];
        r->hist[k][1] = frame[1];
    }
    r->oldest = 0;
    r->primed = 1;
    r->pos = 0.0f;
}

/* Replaces the oldest history frame with the newest. */
static void resampler_push(VoiceResampler *r, const float frame[2])
{
    r->hist[r->oldest][0] = frame[0];
    r->hist[r->oldest][1] = frame[1];
    r->oldest = (r->oldest + 1) & 3;
}

/* voice_resample: up to requested_num outputs of voice v through
 * apu_hermite4. `rate` is output rate over source rate; the phase moves by
 * min(1/rate, 64) source frames per output, or by 1 when rate <= 0.
 *
 * Refill invariant: before each output the history holds four consecutive
 * source frames and 0 <= pos < 1 is the phase between the second and the
 * third. Each whole frame the phase passes shifts one new source frame in;
 * those come from voice_get_samples in blocks of NUM_SAMPLES_PER_FRAME, so the
 * voice's CBO moves in the block steps the guest sees on hardware. A (re)start
 * fills all four slots with the first frame read.
 *
 * Latency, as heard: two source frames. At unity rate output k is source
 * frame k - 2 (frame 0 for the first three outputs), and the voice still
 * consumes one source frame per output.
 *
 * Returns the outputs written, or -1 if none. */
static int voice_resample(MCPXAPUState *d, uint16_t v, float samples[][2],
                          int requested_num, float rate)
{
    VoiceResampler *r;
    float step = rate > 0.0f ? 1.0f / rate : 1.0f;
    float frame[2];
    int n = 0;

    assert(v < MCPX_HW_MAX_VOICES);
    r = &s_resampler[v];
    if (step > 64.0f)
        step = 64.0f;

    /* Seek requests are taken only here, at the start of a call: one that
     * arrives during the call waits for the next, so a call's outputs never
     * mix the history of two source positions. */
    uint32_t seek_cbo;
    if (seek_take(v, &seek_cbo)) {
        voice_set_mask(d, v, NV_PAVS_VOICE_PAR_OFFSET, NV_PAVS_VOICE_PAR_OFFSET_CBO, seek_cbo);
        r->left = 0;
        r->primed = 0;
    }
    while (n < requested_num) {
        if (!r->primed) {
            if (!resampler_read(d, v, r, frame))
                return n ? n : -1;
            resampler_prime(r, frame);
        }
        while (r->pos >= 1.0f) {
            if (!resampler_read(d, v, r, frame))
                return n ? n : -1;
            resampler_push(r, frame);
            r->pos -= 1.0f;
        }
        for (int ch = 0; ch < 2; ch++)
            samples[n][ch] = apu_hermite4(r->hist[r->oldest][ch],
                                          r->hist[(r->oldest + 1) & 3][ch],
                                          r->hist[(r->oldest + 2) & 3][ch],
                                          r->hist[(r->oldest + 3) & 3][ch], r->pos);
        r->pos += step;
        n++;
    }
    return n;
}

/* ============================================================
 * Voice processing (main per-voice function)
 * ============================================================ */

/* ---- RECOMP_APU_VOICE_DUMP=<voice hex>,<path>,<start s>,<secs> ----
 * Capture starts on a voice-frame boundary. Each record holds input stereo
 * followed by filtered stereo (four float32 values per sample, written raw).
 * Frames are counted per processed frame of the chosen voice, 1500 a second;
 * the file is written once, when the last frame of the range is in. */
#define VOICE_FRAMES_PER_SEC 1500

typedef struct {
    float in_l, in_r;            /* before the low-pass filter */
    float out_l, out_r;          /* after it */
} VoiceCaptureRecord;

typedef struct {
    unsigned voice;
    char     path[256];
    long     start_s, secs;
} VoiceCaptureRequest;

/* UNREAD until the first voice frame after VP init reads the switch; the
 * buffer is allocated only when the chosen voice plays. */
enum { VCAP_UNREAD, VCAP_OFF, VCAP_WAITING, VCAP_RECORDING };

static struct {
    int      state;
    VoiceCaptureRequest req;
    unsigned long first, end;    /* voice frames [first, end) are captured */
    unsigned long frame;         /* processed frames of the voice so far */
    VoiceCaptureRecord *rec;     /* (end - first) * NUM_SAMPLES_PER_FRAME */
    float    input[NUM_SAMPLES_PER_FRAME][2];
} s_voice_capture;

/* Field spans: the voice runs to the first comma, the seconds fields follow
 * the last two commas, and the path is everything in between. */
/* A whole, non-negative decimal number of seconds. */
static int voice_capture_seconds(const char *field, long *out)
{
    char *end;
    long n;

    errno = 0;
    n = strtol(field, &end, 10);
    if (end == field || *end != 0 || errno == ERANGE || n < 0)
        return 0;
    *out = n;
    return 1;
}

static int voice_capture_parse(const char *spec, VoiceCaptureRequest *req)
{
    char text[512];
    char *voice_end, *path_end, *start_end;

    if (!spec)
        return 0;
    if (strlen(spec) >= sizeof text) {
        fprintf(stderr, "[APU] voice capture off: RECOMP_APU_VOICE_DUMP longer than %zu characters\n",
                sizeof text - 1);
        return 0;
    }
    strcpy(text, spec);
    voice_end = strchr(text, ',');
    start_end = strrchr(text, ',');
    if (!voice_end || start_end == voice_end)
        return 0;
    *start_end = 0;
    path_end = strrchr(text, ',');
    if (!path_end || path_end == voice_end)
        return 0;
    *voice_end = 0;
    *path_end = 0;
    if (!voice_capture_seconds(path_end + 1, &req->start_s) || !voice_capture_seconds(start_end + 1, &req->secs)
        || req->secs == 0 || !voice_end[1])
        return 0;
    if (strlen(voice_end + 1) >= sizeof req->path) {
        /* a shortened path would name another file */
        fprintf(stderr, "[APU] voice capture off: path longer than %zu characters\n", sizeof req->path - 1);
        return 0;
    }
    req->voice = (unsigned)strtoul(text, NULL, 16);
    memcpy(req->path, voice_end + 1, strlen(voice_end + 1) + 1);
    return 1;
}

/* The frame interval [first, end) and the buffer size of a request, or 0
 * when any of them does not fit its type. */
static int voice_capture_plan(const VoiceCaptureRequest *req, unsigned long *first, unsigned long *end,
                              size_t *bytes)
{
    const unsigned long per_s = VOICE_FRAMES_PER_SEC;
    const size_t frame_bytes = NUM_SAMPLES_PER_FRAME * sizeof(VoiceCaptureRecord);
    unsigned long frames;

    if (req->start_s < 0 || req->secs <= 0)
        return 0;
    if ((unsigned long)req->start_s > ULONG_MAX / per_s || (unsigned long)req->secs > ULONG_MAX / per_s)
        return 0;
    *first = (unsigned long)req->start_s * per_s;
    frames = (unsigned long)req->secs * per_s;
    if (frames > ULONG_MAX - *first || frames > SIZE_MAX / frame_bytes)
        return 0;
    *end = *first + frames;
    *bytes = (size_t)frames * frame_bytes;
    return 1;
}

/* VP init: drop any capture of an earlier run; the switch is read again. */
static void voice_capture_reset(void)
{
    free(s_voice_capture.rec);
    memset(&s_voice_capture, 0, sizeof s_voice_capture);
}

static void voice_capture_start(void)
{
    const VoiceCaptureRequest *req = &s_voice_capture.req;
    unsigned long first, end;
    size_t bytes;

    if (!voice_capture_plan(req, &first, &end, &bytes)) {
        fprintf(stderr, "[APU] voice capture off: start=%ld s secs=%ld s is out of range\n", req->start_s, req->secs);
        s_voice_capture.state = VCAP_OFF;
        return;
    }
    s_voice_capture.rec = (VoiceCaptureRecord *)malloc(bytes);
    if (!s_voice_capture.rec) {
        fprintf(stderr, "[APU] voice capture off: no memory for %zu bytes\n", bytes);
        s_voice_capture.state = VCAP_OFF;
        return;
    }
    s_voice_capture.first = first;
    s_voice_capture.end = end;
    s_voice_capture.state = VCAP_RECORDING;
    fprintf(stderr, "[APU] voice capture armed: voice=%03X file=%s\n", req->voice, req->path);
}

static bool voice_capture_selected(uint16_t v)
{
    if (s_voice_capture.state == VCAP_UNREAD)
        s_voice_capture.state = voice_capture_parse(getenv("RECOMP_APU_VOICE_DUMP"), &s_voice_capture.req)
                                    ? VCAP_WAITING : VCAP_OFF;
    if (v != s_voice_capture.req.voice)
        return false;
    if (s_voice_capture.state == VCAP_WAITING)
        voice_capture_start();
    return s_voice_capture.state == VCAP_RECORDING;
}

/* Register snapshot of the captured voice, grouped as the VP uses it. */
typedef struct {
    uint32_t fmt, ba, ebo, cbo, phys;    /* source */
    float    rate;
    int      fmode;                      /* filter */
    uint32_t fca, fcb;
    float    ea;                         /* routing */
    uint16_t vol[8];
    int      bin[8];
} VoiceRegisterSnapshot;

static void voice_capture_registers(MCPXAPUState *d, uint16_t v, float rate, float ea, const uint16_t vol[8],
                                    const int bin[8])
{
    VoiceRegisterSnapshot r;
    bool stream = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT, NV_PAVS_VOICE_CFG_FMT_DATA_TYPE) != 0;

    r.fmt = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT, 0xFFFFFFFF);
    r.ba = voice_get_mask(d, v, NV_PAVS_VOICE_CUR_PSL_START, NV_PAVS_VOICE_CUR_PSL_START_BA);
    r.ebo = voice_get_mask(d, v, NV_PAVS_VOICE_PAR_NEXT, NV_PAVS_VOICE_PAR_NEXT_EBO);
    r.cbo = voice_get_mask(d, v, NV_PAVS_VOICE_PAR_OFFSET, NV_PAVS_VOICE_PAR_OFFSET_CBO);
    r.phys = stream ? 0 : (uint32_t)get_data_ptr(d->regs[NV_PAPU_VPSGEADDR], 0xFFFFFFFF, r.ba);
    r.rate = rate;
    r.fmode = (int)voice_get_mask(d, v, NV_PAVS_VOICE_CFG_MISC, NV_PAVS_VOICE_CFG_MISC_FMODE);
    r.fca = voice_get_mask(d, v, NV_PAVS_VOICE_TAR_FCA, 0xFFFFFFFF);
    r.fcb = voice_get_mask(d, v, NV_PAVS_VOICE_TAR_FCB, 0xFFFFFFFF);
    r.ea = ea;
    for (int i = 0; i < 8; i++) {
        r.vol[i] = vol[i] & 0xFFF;
        r.bin[i] = bin[i];
    }
    fprintf(stderr, "[apu-vd] voice=%03X source{fmt=%08X ba=%08X ebo=%X cbo=%X phys=%08X rate=%.6f}"
            " filter{mode=%d fca=%08X fcb=%08X}"
            " routing{ea=%.3f vol=%03X,%03X,%03X,%03X,%03X,%03X,%03X,%03X bins=%d,%d,%d,%d,%d,%d,%d,%d}\n",
            v, r.fmt, r.ba, r.ebo, r.cbo, r.phys, r.rate, r.fmode, r.fca, r.fcb, r.ea,
            r.vol[0], r.vol[1], r.vol[2], r.vol[3], r.vol[4], r.vol[5], r.vol[6], r.vol[7],
            r.bin[0], r.bin[1], r.bin[2], r.bin[3], r.bin[4], r.bin[5], r.bin[6], r.bin[7]);
}

static void voice_capture_write(void)
{
    const size_t bytes = (size_t)(s_voice_capture.end - s_voice_capture.first) * NUM_SAMPLES_PER_FRAME *
                         sizeof(VoiceCaptureRecord);

    if (apu_dump_write(s_voice_capture.req.path, s_voice_capture.rec, bytes))
        fprintf(stderr, "[APU] voice capture saved: file=%s bytes=%zu\n", s_voice_capture.req.path, bytes);
    else
        fprintf(stderr, "[APU] voice capture failed: file=%s (open, write or close)\n", s_voice_capture.req.path);
    free(s_voice_capture.rec);
    s_voice_capture.rec = NULL;
    s_voice_capture.state = VCAP_OFF;
}

/* Fills the records of capture frame `index` from the saved input and the
 * filtered `output`. */
static void voice_capture_store(unsigned long index, float output[NUM_SAMPLES_PER_FRAME][2])
{
    VoiceCaptureRecord *rec = s_voice_capture.rec + index * NUM_SAMPLES_PER_FRAME;

    for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
        rec[i].in_l = s_voice_capture.input[i][0];
        rec[i].in_r = s_voice_capture.input[i][1];
        rec[i].out_l = output[i][0];
        rec[i].out_r = output[i][1];
    }
    if (s_voice_capture.first + index + 1 == s_voice_capture.end)
        voice_capture_write();
}

/* ---- VP statistics ----
 * The host side may read these from another thread. Each VP frame offers
 * two numbers: how many voices it ran and the largest magnitude left in any
 * mix bin after them. apu_vp_get_stats returns the largest of each since its
 * previous call and starts a new interval.
 * RECOMP_APU_TRACE adds a report every second of wall time: how many voice
 * frames ran and how many of those carried signal, the largest bin sample,
 * and the registers behind the weakest and the strongest voice frame. */
static struct {
    _Atomic int   voices_max;
    _Atomic float mix_peak;
} s_vp_stats;

static void vp_stats_note(int voices, float peak)
{
    int v = atomic_load_explicit(&s_vp_stats.voices_max, memory_order_relaxed);
    float p = atomic_load_explicit(&s_vp_stats.mix_peak, memory_order_relaxed);

    while (voices > v && !atomic_compare_exchange_weak_explicit(&s_vp_stats.voices_max, &v, voices,
                                                                memory_order_relaxed, memory_order_relaxed)) {
    }
    while (peak > p && !atomic_compare_exchange_weak_explicit(&s_vp_stats.mix_peak, &p, peak,
                                                              memory_order_relaxed, memory_order_relaxed)) {
    }
}

/* What the trace shows of one voice frame, grouped by stage. */
typedef struct {
    uint16_t voice;
    float    level;                      /* largest |sample| of the frame */
    uint32_t base, pos, end, fmt;        /* source: BA, CBO, EBO, format word */
    float    step;                       /* resampler rate */
    float    env;                        /* amplitude envelope */
    uint32_t bins, vol_a, vol_b;         /* routing: VBIN, TAR_VOLA, TAR_VOLB */
} VpTraceVoice;

static struct {
    uint32_t     report_at_ms;           /* 0 until the first frame */
    int          frames_run, frames_signal;
    float        bin_peak;
    VpTraceVoice weakest, strongest;
} s_trace;

static float frame_peak(float samples[NUM_SAMPLES_PER_FRAME][2])
{
    float pk = 0.0f;
    for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
        float a = fabsf(samples[i][0]), b = fabsf(samples[i][1]);
        if (a > pk) pk = a;
        if (b > pk) pk = b;
    }
    return pk;
}

static float mixbin_peak(float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME])
{
    float pk = 0.0f;
    for (int b = 0; b < NUM_MIXBINS; b++)
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            float a = fabsf(mixbins[b][i]);
            if (a > pk) pk = a;
        }
    return pk;
}

static void trace_fill(MCPXAPUState *d, uint16_t v, float level, float env, float step, VpTraceVoice *t)
{
    t->voice = v;
    t->level = level;
    t->base = voice_get_mask(d, v, NV_PAVS_VOICE_CUR_PSL_START, NV_PAVS_VOICE_CUR_PSL_START_BA);
    t->pos = voice_get_mask(d, v, NV_PAVS_VOICE_PAR_OFFSET, NV_PAVS_VOICE_PAR_OFFSET_CBO);
    t->end = voice_get_mask(d, v, NV_PAVS_VOICE_PAR_NEXT, NV_PAVS_VOICE_PAR_NEXT_EBO);
    t->fmt = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT, 0xFFFFFFFF);
    t->step = step;
    t->env = env;
    t->bins = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, 0xFFFFFFFF);
    t->vol_a = voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLA, 0xFFFFFFFF);
    t->vol_b = voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLB, 0xFFFFFFFF);
}

static void trace_voice(MCPXAPUState *d, uint16_t v, float samples[NUM_SAMPLES_PER_FRAME][2], float ea, float rate)
{
    const float level = frame_peak(samples);
    const bool first = s_trace.frames_run++ == 0;

    if (level > 0.0f)
        s_trace.frames_signal++;
    if (first || level > s_trace.strongest.level)
        trace_fill(d, v, level, ea, rate, &s_trace.strongest);
    if (first || level < s_trace.weakest.level)
        trace_fill(d, v, level, ea, rate, &s_trace.weakest);
}

static void trace_print_voice(const char *which, const VpTraceVoice *t)
{
    if (!s_trace.frames_run) {
        fprintf(stderr, "[apu-vp] %s voice: no frames\n", which);
        return;
    }
    fprintf(stderr, "[apu-vp] %s voice %03X level %.4f | src base=%08X pos=%X end=%X fmt=%08X step=%.4f"
            " | mix env=%.3f vbin=%08X vol=%08X/%08X\n", which, t->voice, t->level, t->base, t->pos, t->end,
            t->fmt, t->step, t->env, t->bins, t->vol_a, t->vol_b);
}

static void trace_tick(void)
{
    const uint32_t now = (uint32_t)GetTickCount();

    if (!s_trace.report_at_ms) {
        s_trace.report_at_ms = now + 1000;
        return;
    }
    if ((int32_t)(now - s_trace.report_at_ms) < 0)
        return;
    fprintf(stderr, "[apu-vp] last second: %d voice frames, %d with signal, largest bin sample %.4f\n",
            s_trace.frames_run, s_trace.frames_signal, s_trace.bin_peak);
    trace_print_voice("strongest", &s_trace.strongest);
    trace_print_voice("weakest", &s_trace.weakest);
    s_trace.frames_run = 0;
    s_trace.frames_signal = 0;
    s_trace.bin_peak = 0.0f;
    s_trace.report_at_ms = now + 1000;
}

/* RECOMP_APU_RING_STATS: the stale-ring share every 10 s (the first call
 * only starts the timer). */
static void ring_report_tick(void)
{
    static uint32_t next_ms;
    uint32_t now = (uint32_t)GetTickCount();
    uint32_t stale, total;

    if (!next_ms) {
        next_ms = now + 10000;
        return;
    }
    if ((int32_t)(now - next_ms) < 0)
        return;
    mcpx_apu_ring_stats(&stale, &total);
    fprintf(stderr, "[APU] ring voices (10 s): stale=%u total=%u share=%.2f%%\n", stale, total,
            total ? 100.0 * stale / total : 0.0);
    next_ms = now + 10000;
}

static void voice_process(MCPXAPUState *d,
                          float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME],
                          float sample_buf[NUM_SAMPLES_PER_FRAME][2],
                          uint16_t v, int voice_list)
{
    assert(v < MCPX_HW_MAX_VOICES);
    bool stereo = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT,
                                 NV_PAVS_VOICE_CFG_FMT_STEREO) != 0;
    unsigned int channels = stereo ? 2 : 1;
    bool paused = voice_get_mask(d, v, NV_PAVS_VOICE_PAR_STATE,
                                 NV_PAVS_VOICE_PAR_STATE_PAUSED) != 0;

    struct McpxApuDebugVoice *dbg = &g_dbg.vp.v[v];
    dbg->active = true;
    dbg->stereo = stereo;
    dbg->paused = paused;

    if (paused) {
        s_gain_ramp[v].valid = 0;   /* a volume set while paused applies at once on resume */
        return;
    }

    /* Step filter envelope */
    float ef_value = voice_step_envelope(
        d, v, NV_PAVS_VOICE_CFG_ENV1, NV_PAVS_VOICE_CFG_ENVF,
        NV_PAVS_VOICE_CFG_MISC, NV_PAVS_VOICE_CFG_MISC_EF_RELEASERATE,
        NV_PAVS_VOICE_PAR_NEXT, NV_PAVS_VOICE_PAR_NEXT_EFLVL,
        NV_PAVS_VOICE_CUR_ECNT_EFCOUNT, NV_PAVS_VOICE_PAR_STATE_EFCUR);
    if (ef_value < 0.0f) ef_value = 0.0f;
    if (ef_value > 1.0f) ef_value = 1.0f;

    int16_t p = (int16_t)voice_get_mask(d, v, NV_PAVS_VOICE_TAR_PITCH_LINK,
                                         NV_PAVS_VOICE_TAR_PITCH_LINK_PITCH);
    int8_t ps = (int8_t)voice_get_mask(d, v, NV_PAVS_VOICE_CFG_ENV0,
                                        NV_PAVS_VOICE_CFG_ENV0_EF_PITCHSCALE);
    float rate = 1.0f / powf(2.0f, (p + ps * 32 * ef_value) / 4096.0f);
    dbg->rate = rate;

    /* Step amplitude envelope */
    float ea_value = voice_step_envelope(
        d, v, NV_PAVS_VOICE_CFG_ENV0, NV_PAVS_VOICE_CFG_ENVA,
        NV_PAVS_VOICE_TAR_LFO_ENV, NV_PAVS_VOICE_TAR_LFO_ENV_EA_RELEASERATE,
        NV_PAVS_VOICE_PAR_OFFSET, NV_PAVS_VOICE_PAR_OFFSET_EALVL,
        NV_PAVS_VOICE_CUR_ECNT_EACOUNT, NV_PAVS_VOICE_PAR_STATE_EACUR);
    if (ea_value < 0.0f) ea_value = 0.0f;
    if (ea_value > 1.0f) ea_value = 1.0f;

    float samples[NUM_SAMPLES_PER_FRAME][2];
    memset(samples, 0, sizeof(samples));

    bool multipass = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT,
                                    NV_PAVS_VOICE_CFG_FMT_MULTIPASS) != 0;
    dbg->multipass = multipass;

    if (multipass) {
        /* Read from multipass bin */
        int mp_bin = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT,
                                    NV_PAVS_VOICE_CFG_FMT_MULTIPASS_BIN);
        dbg->multipass_bin = (uint8_t)mp_bin;
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            samples[i][0] = mixbins[mp_bin][i];
            samples[i][1] = mixbins[mp_bin][i];
        }
        bool clear_mix = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT,
                                        NV_PAVS_VOICE_CFG_FMT_CLEAR_MIX) != 0;
        if (clear_mix) {
            memset(&mixbins[mp_bin][0], 0, sizeof(mixbins[0]));
        }
    } else {
        int sample_count = 0;
        while (sample_count < NUM_SAMPLES_PER_FRAME) {
            int active = voice_get_mask(d, v, NV_PAVS_VOICE_PAR_STATE,
                                        NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE);
            if (!active) break;
            int count = voice_resample(d, v, &samples[sample_count],
                                       NUM_SAMPLES_PER_FRAME - sample_count, rate);
            /* Keep the nonpositive check: retrying here would hold the
             * mutex, and the source can make progress only after this
             * frame releases it. */
            if (count <= 0) break;
            sample_count += count;
        }
        /* A one-shot that reached its end this frame still plays what it
         * rendered (the rest is silence); dropping the whole frame cut the
         * sound's last samples off, a click at its end. */
        if (!sample_count) return;
        for (int i = sample_count; i < NUM_SAMPLES_PER_FRAME; i++)
            samples[i][0] = samples[i][1] = 0.0f;
    }

    {   /* RECOMP_APU_BIN_STATS: a voice whose samples go past full scale (a decoder or format fault) */
        static int on = -1; static unsigned shown;
        if (on < 0) on = getenv("RECOMP_APU_BIN_STATS") != NULL;
        if (on && shown < 40) {
            float left_peak = 0.0f, right_peak = 0.0f, mean = 0.0f;
            for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
                left_peak = fmaxf(left_peak, fabsf(samples[i][0]));
                right_peak = fmaxf(right_peak, fabsf(samples[i][1]));
                mean += samples[i][0];
            }
            const float pk = fmaxf(left_peak, right_peak);
            if (pk > 1.01f) {
                shown++;
                const uint32_t format = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT, 0xFFFFFFFF);
                const uint32_t current_offset =
                    voice_get_mask(d, v, NV_PAVS_VOICE_PAR_OFFSET, NV_PAVS_VOICE_PAR_OFFSET_CBO);
                const uint32_t end_offset =
                    voice_get_mask(d, v, NV_PAVS_VOICE_PAR_NEXT, NV_PAVS_VOICE_PAR_NEXT_EBO);
                fprintf(stderr, "[APU] v%03X over full scale: peak %.2f mean %.2f rate %.3f fmt %08X cbo %X ebo %X\n", v,
                        pk, mean / NUM_SAMPLES_PER_FRAME, rate,
                        format, current_offset, end_offset);
            }
        }
    }
    if (s_vp_trace)
        trace_voice(d, v, samples, ea_value, rate);

    /* Get volume bins */
    int bin[8];
    bin[0] = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V0BIN);
    bin[1] = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V1BIN);
    bin[2] = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V2BIN);
    bin[3] = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V3BIN);
    bin[4] = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V4BIN);
    bin[5] = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_VBIN, NV_PAVS_VOICE_CFG_VBIN_V5BIN);
    bin[6] = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT, NV_PAVS_VOICE_CFG_FMT_V6BIN);
    bin[7] = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_FMT, NV_PAVS_VOICE_CFG_FMT_V7BIN);

    if (v < MCPX_HW_MAX_3D_VOICES) {
        bin[0] = d->vp.hrtf_submix[0];
        bin[1] = d->vp.hrtf_submix[1];
        bin[2] = d->vp.hrtf_submix[2];
        bin[3] = d->vp.hrtf_submix[3];
    }

    uint16_t vol[8];
    vol[0] = (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLA, NV_PAVS_VOICE_TAR_VOLA_VOLUME0);
    vol[1] = (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLA, NV_PAVS_VOICE_TAR_VOLA_VOLUME1);
    vol[2] = (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLB, NV_PAVS_VOICE_TAR_VOLB_VOLUME2);
    vol[3] = (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLB, NV_PAVS_VOICE_TAR_VOLB_VOLUME3);
    vol[4] = (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLC, NV_PAVS_VOICE_TAR_VOLC_VOLUME4);
    vol[5] = (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLC, NV_PAVS_VOICE_TAR_VOLC_VOLUME5);
    vol[6] = (uint16_t)(voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLC, NV_PAVS_VOICE_TAR_VOLC_VOLUME6_B11_8) << 8);
    vol[6] |= (uint16_t)(voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLB, NV_PAVS_VOICE_TAR_VOLB_VOLUME6_B7_4) << 4);
    vol[6] |= (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLA, NV_PAVS_VOICE_TAR_VOLA_VOLUME6_B3_0);
    vol[7] = (uint16_t)(voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLC, NV_PAVS_VOICE_TAR_VOLC_VOLUME7_B11_8) << 8);
    vol[7] |= (uint16_t)(voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLB, NV_PAVS_VOICE_TAR_VOLB_VOLUME7_B7_4) << 4);
    vol[7] |= (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_TAR_VOLA, NV_PAVS_VOICE_TAR_VOLA_VOLUME7_B3_0);

    for (int i = 0; i < 8; i++) {
        dbg->bin[i] = (uint8_t)bin[i];
        dbg->vol[i] = vol[i];
    }
    {   /* RECOMP_APU_BIN_STATS: a voice's eight routes when they change (bin and dB, - for silent) */
        static int on = -1; static uint32_t sig[MCPX_HW_MAX_VOICES];
        if (on < 0) on = getenv("RECOMP_APU_BIN_STATS") != NULL;
        if (on) {
            uint32_t h = 2166136261u;
            for (int i = 0; i < 8; i++) h = (h ^ (uint32_t)(bin[i] | vol[i] << 8)) * 16777619u;
            if (h != sig[v]) {
                char line[300]; int o = 0;
                for (int i = 0; i < 8; i++)
                    o += snprintf(line + o, sizeof line - (size_t)o, (vol[i] & 0xFFF) == 0xFFF ? " b%d -" : " b%d %.1f",
                                  bin[i], -(vol[i] & 0xFFF) / 64.0);
                fprintf(stderr, "[APU] v%03X %s routes:%s\n", v, stereo ? "stereo" : "mono", line);
                sig[v] = h;
            }
        }
    }

    if (voice_should_mute(v)) return;

    /* Voice capture: a register snapshot once a second of the voice's own
     * frames, and the input of every frame inside the range. */
    bool capture = false;
    unsigned long capture_frame = 0;
    if (voice_capture_selected(v)) {
        capture_frame = s_voice_capture.frame++;
        if (capture_frame % VOICE_FRAMES_PER_SEC == 0)
            voice_capture_registers(d, v, rate, ea_value, vol, bin);
        if (capture_frame >= s_voice_capture.first) {
            capture = true;
            memcpy(s_voice_capture.input, samples, sizeof s_voice_capture.input);
        }
    }

    /* Low-pass filter */
    int fmode = voice_get_mask(d, v, NV_PAVS_VOICE_CFG_MISC,
                               NV_PAVS_VOICE_CFG_MISC_FMODE);
    bool lpf = false;
    if (v < MCPX_HW_MAX_3D_VOICES) {
        lpf = (fmode == 1);
    } else {
        lpf = stereo ? (fmode == 1) : (fmode & 1) != 0;
    }
    if (lpf) {
        for (int ch = 0; ch < 2; ch++) {
            int16_t fc = (int16_t)voice_get_mask(
                d, v, NV_PAVS_VOICE_TAR_FCA + (ch % channels) * 4,
                NV_PAVS_VOICE_TAR_FCA_FC0);
            float fc_f = clampf(powf(2, fc / 4096.0f), 0.003906f, 1.0f);
            uint16_t q = (uint16_t)voice_get_mask(
                d, v, NV_PAVS_VOICE_TAR_FCA + (ch % channels) * 4,
                NV_PAVS_VOICE_TAR_FCA_FC1);
            float q_f = clampf(q / (1.0f * 0x8000), 0.079407f, 1.0f);
            sv_filter *filter = &d->vp.filters[v].svf[ch];
            setup_svf(filter, fc_f, q_f, F_LP);
            for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
                samples[i][ch] = run_svf(filter, samples[i][ch]);
                samples[i][ch] = fminf(fmaxf(samples[i][ch], -1.0f), 1.0f);
            }
        }
    }

    if (capture)
        voice_capture_store(capture_frame - s_voice_capture.first, samples);

    /* HRTF processing for 3D voices */
    if (v < MCPX_HW_MAX_3D_VOICES && g_config.audio.hrtf) {
        uint16_t hrtf_handle =
            (uint16_t)voice_get_mask(d, v, NV_PAVS_VOICE_CFG_HRTF_TARGET,
                                     NV_PAVS_VOICE_CFG_HRTF_TARGET_HANDLE);
        if (hrtf_handle != HRTF_NULL_HANDLE) {
            hrtf_filter_process(&d->vp.filters[v].hrtf, samples, samples);
        }
    }

    /* Mix into bins. Each route ramps from last frame's gain to this frame's
     * over the 32 samples, reaching it on the last one; a new route, or one
     * moved to another bin, starts at its target. */
    VoiceGainRamp *ramp = &s_gain_ramp[v];
    for (int b = 0; b < 8; b++) {
        float hr;
        if ((v < MCPX_HW_MAX_3D_VOICES) && (b < 4)) {
            hr = (float)(1 << d->vp.hrtf_headroom);
        } else {
            hr = (float)(1 << d->vp.submix_headroom[bin[b]]);
        }
        float g1 = attenuate(vol[b]) / hr;
        float g0 = (!ramp->valid || ramp->bin[b] != bin[b]) ? g1 : ramp->gain[b];
        ramp->gain[b] = g1;
        ramp->bin[b] = bin[b];
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            float g = g0 + (g1 - g0) * (float)(i + 1) / NUM_SAMPLES_PER_FRAME;
            mixbins[bin[b]][i] += ea_value * g * samples[i][b % channels];
        }
    }
    ramp->valid = 1;

    /* VP monitor mix */
    if (d->monitor.point == MCPX_APU_DEBUG_MON_VP) {
        float g = 0.0f;
        for (int b = 0; b < 8; b++) {
            float hr = (float)(1 << d->vp.submix_headroom[bin[b]]);
            float bg = attenuate(vol[b]) / hr;
            if (bg > g) g = bg;
        }
        g *= ea_value;
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            sample_buf[i][0] += g * samples[i][0];
            sample_buf[i][1] += g * samples[i][1];
        }
    }

    (void)voice_list;
}

/* ============================================================
 * VP Frame - Process all voice lists
 *
 * Simplified single-threaded version (no worker threads initially)
 * ============================================================ */

void apu_vp_get_stats(int *voices, float *mix_peak)
{
    *voices = atomic_exchange_explicit(&s_vp_stats.voices_max, 0, memory_order_relaxed);
    *mix_peak = atomic_exchange_explicit(&s_vp_stats.mix_peak, 0.0f, memory_order_relaxed);
}

void mcpx_apu_vp_frame(MCPXAPUState *d,
                        float mixbins[NUM_MIXBINS][NUM_SAMPLES_PER_FRAME])
{
    static int s_last_idle = -1;         /* the voice of the last idle trap */
    int first_idle = -1, next_idle = -1; /* in list order; next_idle: after s_last_idle */
    bool after_last = false;
    int voices = 0;

    memset(d->vp.sample_buf, 0, sizeof(d->vp.sample_buf));

    for (int list = 0; list < 3; list++) {
        hwaddr top, current, next;
        top = voice_list_regs[list].top;
        current = voice_list_regs[list].current;
        next = voice_list_regs[list].next;

        d->regs[current] = d->regs[top];

        for (int i = 0; d->regs[current] != 0xFFFF; i++) {
            if (i >= MCPX_HW_MAX_VOICES) {
                DPRINTF("Voice list contains invalid entry!\n");
                break;
            }

            uint16_t v = (uint16_t)d->regs[current];
            d->regs[next] = voice_get_mask(d, v, NV_PAVS_VOICE_TAR_PITCH_LINK,
                               NV_PAVS_VOICE_TAR_PITCH_LINK_NEXT_VOICE_HANDLE);

            if (!voice_get_mask(d, v, NV_PAVS_VOICE_PAR_STATE,
                                NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE)) {
                if (first_idle < 0)
                    first_idle = v;
                if (after_last && next_idle < 0)
                    next_idle = v;
            } else {
                /* Process voice directly (single-threaded) */
                voice_process(d, mixbins, d->vp.sample_buf, v, list);
                voices++;
            }
            if (v == s_last_idle)
                after_last = true;
            d->regs[current] = d->regs[next];
        }
    }
    /* One idle trap per frame: the front end stops while trapped, and a second
     * voice must not overwrite the pending trap's FEDECPARAM. The turn goes on
     * from the voice trapped last: DirectSound may leave a voice in the list
     * until the other voices of its buffer have trapped too, and those must
     * get their turn. */
    if (first_idle >= 0 &&
        (d->regs[NV_PAPU_FECTL] & NV_PAPU_FECTL_FEMETHMODE) != NV_PAPU_FECTL_FEMETHMODE_TRAPPED) {
        s_last_idle = next_idle >= 0 ? next_idle : first_idle;
        /* The title may have switched the voice on since the walk above met it. DirectSound trusts the report: it takes
         * the voice out of the list while it should play, and a title that paces itself by that voice stands still
         * (Underground's logo movies). The look and the report are one step; a method of the title that comes after it
         * overwrites FEDECMETH, and DirectSound's handler then drops the report (tests/test_apu_idle_report.c). */
        fe_guard_take();
        if (!voice_get_mask(d, (uint16_t)s_last_idle, NV_PAVS_VOICE_PAR_STATE, NV_PAVS_VOICE_PAR_STATE_ACTIVE_VOICE))
            fe_method(d, SE2FE_IDLE_VOICE, (uint32_t)s_last_idle);
        fe_guard_drop();
    }
    {
        const float pk = mixbin_peak(mixbins);
        vp_stats_note(voices, pk);
        if (s_vp_trace) {
            if (pk > s_trace.bin_peak) s_trace.bin_peak = pk;
            trace_tick();
        }
    }
    if (s_ring_report)
        ring_report_tick();

    /* VP monitor output */
    if (d->monitor.point == MCPX_APU_DEBUG_MON_VP) {
        int16_t isamp[NUM_SAMPLES_PER_FRAME * 2];
        src_float_to_short_array((float *)d->vp.sample_buf, isamp,
                                 NUM_SAMPLES_PER_FRAME * 2);
        int off = (d->ep_frame_div % 8) * NUM_SAMPLES_PER_FRAME;
        for (int i = 0; i < NUM_SAMPLES_PER_FRAME; i++) {
            d->monitor.frame_buf[off + i][0] += isamp[2 * i];
            d->monitor.frame_buf[off + i][1] += isamp[2 * i + 1];
        }
        memset(d->vp.sample_buf, 0, sizeof(d->vp.sample_buf));
        memset(mixbins, 0, sizeof(float) * NUM_MIXBINS * NUM_SAMPLES_PER_FRAME);
    }
}

/* ============================================================
 * VP Init / Finalize / Reset
 * ============================================================ */

void mcpx_apu_vp_init(MCPXAPUState *d)
{
    /* Single-threaded - no worker dispatch needed */
    const char *trace = getenv("RECOMP_APU_TRACE");

    (void)d;
    /* At least 4000 writes, more if the value asks for more. */
    s_fe_trace_budget = trace ? (atoi(trace) > 4000 ? atoi(trace) : 4000) : 0;
    s_vp_trace = trace != NULL;
    s_ring_report = getenv("RECOMP_APU_RING_STATS") != NULL;
    s_voice_log = getenv("RECOMP_APU_VOICE_LOG") != NULL;
    voice_capture_reset();
}

void mcpx_apu_vp_finalize(MCPXAPUState *d)
{
    (void)d;
}

void mcpx_apu_vp_reset(MCPXAPUState *d)
{
    d->vp.ssl_base_page = 0;
    d->vp.hrtf_headroom = 0;
    memset(d->vp.ssl, 0, sizeof(d->vp.ssl));
    memset(d->vp.hrtf_submix, 0, sizeof(d->vp.hrtf_submix));
    memset(d->vp.submix_headroom, 0, sizeof(d->vp.submix_headroom));
    memset(d->vp.voice_locked, 0, sizeof(d->vp.voice_locked));
    for (int v = 0; v < MCPX_HW_MAX_VOICES; v++) {
        hrtf_filter_init(&d->vp.filters[v].hrtf);
    }
}
