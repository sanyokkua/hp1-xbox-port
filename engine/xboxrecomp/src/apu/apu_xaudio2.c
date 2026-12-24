/**
 * XAudio2 Audio Output Backend
 *
 * Provides low-latency audio output via XAudio2 (Win7+).
 * Called from the APU monitor frame to submit mixed samples.
 * Falls back gracefully if XAudio2 is unavailable.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include <stdatomic.h>
#include "apu_mixmath.h"
#include "apu_xaudio2.h"

/* Output safety, for every output path: master volume, then a soft limiter
 * that is exactly linear up to 80 % of full scale and bends smoothly towards
 * full scale above it, so 100 % plays the game's own mix unchanged and only
 * its very loudest peaks (or a spike from a decoder glitch) are softened
 * instead of clipping.
 *
 * It used to be 16384 * tanh(x / 16384): a -6 dBFS ceiling that bent
 * everything, 0.8 dB off a sample at 8000 and 2.1 dB at 12000, with 7 to
 * 15 % of a FlatOut race's samples in the bend: loud engines came out
 * squashed and harsh (tests/test_apu_mixmath.c, PORTING-flatout.md). */
static volatile int g_xa2_mute;          /* xa2_set_mute */

static volatile float s_out_gain = 0.5f;   /* xa2_set_master_volume */
/* Written by the submitting thread, read and partly cleared by the host
 * reporter on another: every field is atomic, updates are relaxed adds. */
static struct {
    _Atomic uint64_t submitted, dropped, underruns, clipped, samples;
    _Atomic int      peak;
} s_out_counts;
static int g_xa2_trace = -1;                 /* RECOMP_APU_TRACE set */

static int xa2_trace_on(void)
{
    if (g_xa2_trace < 0)
        g_xa2_trace = getenv("RECOMP_APU_TRACE") != NULL;
    return g_xa2_trace;
}

void apu_output_safety(const int16_t *in, int16_t *out, int n)
{
    const float v = g_xa2_mute ? 0.0f : s_out_gain;
    const float knee = 0.8f * 32767.0f;
    for (int i = 0; i < n; i++) {
        float x = (float)in[i] * v;
        float y = apu_soft_limit(x, knee, 32767.0f);
        out[i] = (int16_t)y;   /* truncation toward zero */
    }
}

void xa2_set_mute(int on)
{
    g_xa2_mute = on != 0;
}

void xa2_set_master_volume(float v)
{
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    s_out_gain = v;
}

/* Input statistics of a block about to be submitted (n int16 values): a
 * sample on either rail (+32767, or -32767 and below) is a clip; the peak is
 * the larger magnitude of the block's signed extremes. */
static void count_add(_Atomic uint64_t *c, uint64_t n)
{
    atomic_fetch_add_explicit(c, n, memory_order_relaxed);
}

static void xa2_count_input(const int16_t *s, int n)
{
    int lo = 0, hi = 0, prev;
    uint64_t clipped = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] >= 32767 || s[i] <= -32767)
            clipped++;
        if (s[i] < lo)
            lo = s[i];
        if (s[i] > hi)
            hi = s[i];
    }
    if (-lo > hi)
        hi = -lo;                    /* -32768 gives 32768 */
    if (clipped)
        count_add(&s_out_counts.clipped, clipped);
    /* Raise the peak unless the reporter's reset or a larger value came first. */
    prev = atomic_load_explicit(&s_out_counts.peak, memory_order_relaxed);
    while (hi > prev && !atomic_compare_exchange_weak_explicit(&s_out_counts.peak, &prev, hi,
                                                               memory_order_relaxed, memory_order_relaxed)) {
    }
}

/* Queue check both backends run before a submit. `queued` is the depth seen
 * now, `limit` the depth at which a block is refused, `primed` whether any
 * block was accepted before. */
enum { QUEUE_ADMIT, QUEUE_STARVED, QUEUE_FULL };

static int queue_admission(int queued, int limit, int primed)
{
    if (queued >= limit) {
        count_add(&s_out_counts.dropped, 1);
        return QUEUE_FULL;
    }
    if (queued == 0 && primed) {
        count_add(&s_out_counts.underruns, 1);
        return QUEUE_STARVED;
    }
    return QUEUE_ADMIT;
}

/* Starvations are described only with RECOMP_APU_TRACE, and only the first 19. */
static int starvation_report_due(void)
{
    return xa2_trace_on() && atomic_load_explicit(&s_out_counts.underruns, memory_order_relaxed) < 20;
}

/* An accepted block of `frames` stereo frames. */
static void count_accepted(int frames)
{
    count_add(&s_out_counts.submitted, 1);
    count_add(&s_out_counts.samples, (uint64_t)frames);
}

/* Each field is read on its own, so fields may come from slightly different
 * moments; the peak is taken and cleared in one exchange. */
void xa2_get_stats(Xa2Stats *out)
{
    out->submitted = atomic_load_explicit(&s_out_counts.submitted, memory_order_relaxed);
    out->dropped = atomic_load_explicit(&s_out_counts.dropped, memory_order_relaxed);
    out->underruns = atomic_load_explicit(&s_out_counts.underruns, memory_order_relaxed);
    out->clipped = atomic_load_explicit(&s_out_counts.clipped, memory_order_relaxed);
    out->samples = atomic_load_explicit(&s_out_counts.samples, memory_order_relaxed);
    out->peak = atomic_exchange_explicit(&s_out_counts.peak, 0, memory_order_relaxed);
}

/* One file holding `bytes` of `data`. 1 only if it opened, took every byte
 * and closed cleanly. */
int apu_dump_write(const char *path, const void *data, size_t bytes)
{
    FILE *f = fopen(path, "wb");
    int ok;

    if (!f)
        return 0;
    ok = fwrite(data, 1, bytes, f) == bytes;
    if (fclose(f) != 0)
        ok = 0;
    return ok;
}

#if defined(_WIN32)

#define COBJMACROS
#include <windows.h>
#include <xaudio2.h>

#pragma comment(lib, "xaudio2.lib")
#pragma comment(lib, "ole32.lib")

#define XA2_SAMPLE_RATE   48000
#define XA2_CHANNELS      2
#define XA2_BUF_SAMPLES   1024   /* ~21ms per submission */
#define XA2_NUM_BUFS      12

static IXAudio2               *g_xa2 = NULL;
static IXAudio2MasteringVoice *g_xa2_master = NULL;
static IXAudio2SourceVoice    *g_xa2_source = NULL;
static int16_t                 g_xa2_bufs[XA2_NUM_BUFS][XA2_BUF_SAMPLES][2];
static int                     g_xa2_next_buf = 0;
static int                     g_xa2_initialized = 0;
static int                     g_xa2_frames_written = 0;
static LARGE_INTEGER           g_xa2_last_submit;

int xa2_init(void)
{
    HRESULT hr;
    int com_initialized;
    WAVEFORMATEX wfx = { 0 };

    if (g_xa2_initialized) return 1;

    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
        fprintf(stderr, "[XA2] CoInitializeEx failed: 0x%08lX\n", hr);
        return 0;
    }
    com_initialized = SUCCEEDED(hr);

    hr = XAudio2Create(&g_xa2, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (FAILED(hr) || !g_xa2) {
        fprintf(stderr, "[XA2] XAudio2Create failed: 0x%08lX\n", hr);
        goto fail;
    }

    hr = IXAudio2_CreateMasteringVoice(g_xa2, &g_xa2_master,
        XA2_CHANNELS, XA2_SAMPLE_RATE, 0, NULL, NULL, 0);
    if (FAILED(hr)) {
        fprintf(stderr, "[XA2] CreateMasteringVoice failed: 0x%08lX\n", hr);
        goto fail;
    }

    wfx.wFormatTag      = WAVE_FORMAT_PCM;
    wfx.nChannels       = XA2_CHANNELS;
    wfx.nSamplesPerSec  = XA2_SAMPLE_RATE;
    wfx.wBitsPerSample  = 16;
    wfx.nBlockAlign     = XA2_CHANNELS * 2;
    wfx.nAvgBytesPerSec = XA2_SAMPLE_RATE * wfx.nBlockAlign;

    hr = IXAudio2_CreateSourceVoice(g_xa2, &g_xa2_source,
        &wfx, 0, XAUDIO2_DEFAULT_FREQ_RATIO, NULL, NULL, NULL);
    if (FAILED(hr)) {
        fprintf(stderr, "[XA2] CreateSourceVoice failed: 0x%08lX\n", hr);
        goto fail;
    }

    hr = IXAudio2SourceVoice_Start(g_xa2_source, 0, XAUDIO2_COMMIT_NOW);
    if (FAILED(hr)) {
        fprintf(stderr, "[XA2] Start failed: 0x%08lX\n", hr);
        goto fail;
    }

    g_xa2_next_buf = 0;
    g_xa2_initialized = 1;
    g_xa2_frames_written = 0;

    fprintf(stderr, "[XA2] XAudio2 initialized (%d Hz stereo 16-bit, %d x %d-sample buffers)\n",
            XA2_SAMPLE_RATE, XA2_NUM_BUFS, XA2_BUF_SAMPLES);
    return 1;

fail:
    xa2_shutdown();
    /* Failed initialization still runs on the COM-initializing thread. */
    if (com_initialized) CoUninitialize();
    return 0;
}

void xa2_shutdown(void)
{
    if (g_xa2_source) {
        IXAudio2SourceVoice_Stop(g_xa2_source, 0, XAUDIO2_COMMIT_NOW);
        IXAudio2SourceVoice_FlushSourceBuffers(g_xa2_source);
        g_xa2_source->lpVtbl->DestroyVoice(g_xa2_source);
        g_xa2_source = NULL;
    }
    if (g_xa2_master) {
        g_xa2_master->lpVtbl->DestroyVoice(g_xa2_master);
        g_xa2_master = NULL;
    }
    if (g_xa2) {
        IXAudio2_Release(g_xa2);
        g_xa2 = NULL;
    }

    if (g_xa2_initialized)
        fprintf(stderr, "[XA2] Shut down (%d frames written)\n", g_xa2_frames_written);
    g_xa2_initialized = 0;
}

int xa2_is_active(void)
{
    return g_xa2_initialized;
}

/* Submit a buffer of mixed samples to XAudio2.
 * Called from APU frame thread. Returns 1 if buffer was submitted. */
int xa2_submit_samples(const int16_t *samples, int num_samples)
{
    XAUDIO2_VOICE_STATE state;
    XAUDIO2_BUFFER xbuf;
    int idx;
    int copy_samples;
    int admission;
    HRESULT hr;

    if (!g_xa2_initialized || !g_xa2_source) return 0;

    IXAudio2SourceVoice_GetState(g_xa2_source, &state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    admission = queue_admission((int)state.BuffersQueued, XA2_NUM_BUFS, g_xa2_frames_written > 0);
    if (admission == QUEUE_FULL)
        return 0;                 /* every ring slot is still queued */
    if (admission == QUEUE_STARVED && starvation_report_due()) {
        LARGE_INTEGER now, freq;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        fprintf(stderr, "[XA2] playback queue empty (last submit %.1f ms ago)\n",
                (double)(now.QuadPart - g_xa2_last_submit.QuadPart) * 1000.0 / (double)freq.QuadPart);
    }

    idx = g_xa2_next_buf;
    copy_samples = (num_samples > XA2_BUF_SAMPLES) ? XA2_BUF_SAMPLES : num_samples;
    xa2_count_input(samples, copy_samples * XA2_CHANNELS);
    apu_output_safety(samples, &g_xa2_bufs[idx][0][0], copy_samples * XA2_CHANNELS);

    memset(&xbuf, 0, sizeof(xbuf));
    xbuf.AudioBytes = copy_samples * XA2_CHANNELS * sizeof(int16_t);
    xbuf.pAudioData = (const BYTE *)g_xa2_bufs[idx];

    hr = IXAudio2SourceVoice_SubmitSourceBuffer(g_xa2_source, &xbuf, NULL);
    if (FAILED(hr)) return 0;

    g_xa2_next_buf = (idx + 1) % XA2_NUM_BUFS;
    g_xa2_frames_written++;
    count_accepted(copy_samples);
    QueryPerformanceCounter(&g_xa2_last_submit);
    return 1;
}

int xa2_get_buffer_size(void)
{
    return XA2_BUF_SAMPLES;
}

int xa2_queued(void)
{
    XAUDIO2_VOICE_STATE state;
    if (!g_xa2_initialized || !g_xa2_source)
        return 0;
    IXAudio2SourceVoice_GetState(g_xa2_source, &state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
    return (int)state.BuffersQueued;
}

int xa2_queue_target(void)
{
    return 8;
}

#else /* !_WIN32 */

/* This backend copies completed stereo blocks into SDL's push queue
 * (SDL_QueueAudio; sdl2-compat provides it on SDL3). SDL's audio thread
 * consumes the queue at the device rate. Only the APU frame thread calls in,
 * so there is no lock here. */
#include <SDL.h>

#define SDL_OUT_RATE        48000
#define SDL_OUT_CHANNELS    2
#define SDL_OUT_BLOCK       256                       /* frames per APU block */
#define SDL_OUT_BLOCK_BYTES (SDL_OUT_BLOCK * SDL_OUT_CHANNELS * 2)
#define SDL_OUT_MAX_FRAMES  1024                      /* largest submit */

static SDL_AudioDeviceID output_device;
static int g_sdl_started_audio;      /* this file initialised the subsystem */
static int queue_goal_blocks = 8;    /* RECOMP_AUDIO_BLOCKS */
static uint64_t g_sdl_blocks;        /* blocks accepted since the device opened */

/* ---- RECOMP_AUDIO_DUMP=<path>,<start s>,<secs> ----
 * Capture a range of post-limiter frames. Defer disk I/O until capture ends.
 * Positions count the stream frames SDL accepted since the device opened;
 * the file is raw interleaved s16 stereo. */
typedef struct {
    char path[256];
    int  start_s;
    int  secs;
} CaptureRequest;

static struct {
    int      on;
    char     path[256];
    uint64_t first, end;             /* frames [first, end) are kept */
    uint64_t pos;                    /* stream frames seen so far */
    int16_t *buf;                    /* end - first stereo frames */
} g_dump;

/* The last two commas end the path, so the path itself may contain commas.
 * A spec or path too long for its buffer is refused with a log line: a
 * shortened path would make the writer open a different file. */
static int parse_capture_request(const char *spec, CaptureRequest *req)
{
    char text[1024];
    char *start_field, *secs_field;

    if (!spec)
        return 0;
    if (strlen(spec) >= sizeof text) {
        fprintf(stderr, "[AUDIO] PCM capture off: RECOMP_AUDIO_DUMP longer than %zu characters\n", sizeof text - 1);
        return 0;
    }
    strcpy(text, spec);
    secs_field = strrchr(text, ',');
    if (!secs_field)
        return 0;
    *secs_field++ = 0;
    start_field = strrchr(text, ',');
    if (!start_field)
        return 0;
    *start_field++ = 0;
    req->start_s = atoi(start_field);
    req->secs = atoi(secs_field);
    if (!text[0] || req->secs <= 0 || req->start_s < 0)
        return 0;
    if (strlen(text) >= sizeof req->path) {
        fprintf(stderr, "[AUDIO] PCM capture off: path longer than %zu characters\n", sizeof req->path - 1);
        return 0;
    }
    memcpy(req->path, text, strlen(text) + 1);
    return 1;
}

static void capture_release(void)
{
    free(g_dump.buf);
    memset(&g_dump, 0, sizeof g_dump);
}

static void pcm_capture_setup(void)
{
    CaptureRequest req;
    size_t frames;

    capture_release();
    if (!parse_capture_request(getenv("RECOMP_AUDIO_DUMP"), &req))
        return;
    frames = (size_t)req.secs * SDL_OUT_RATE;
    g_dump.buf = (int16_t *)malloc(frames * SDL_OUT_CHANNELS * sizeof(int16_t));
    if (!g_dump.buf)
        return;
    g_dump.first = (uint64_t)req.start_s * SDL_OUT_RATE;
    g_dump.end = g_dump.first + frames;
    memcpy(g_dump.path, req.path, sizeof g_dump.path);
    g_dump.on = 1;
    fprintf(stderr, "[AUDIO] PCM capture armed: file=%s start=%ds length=%ds\n", g_dump.path, req.start_s, req.secs);
}

static void capture_finish(void)
{
    const size_t bytes = (size_t)(g_dump.end - g_dump.first) * SDL_OUT_CHANNELS * sizeof(int16_t);

    if (apu_dump_write(g_dump.path, g_dump.buf, bytes))
        fprintf(stderr, "[AUDIO] PCM capture saved: file=%s bytes=%zu\n", g_dump.path, bytes);
    else
        fprintf(stderr, "[AUDIO] PCM capture lost: file=%s could not be opened, fully written or closed\n",
                g_dump.path);
    capture_release();
}

/* Keep the part of this block that lies inside the capture interval. */
static void capture_feed(const int16_t *pcm, int frames)
{
    uint64_t block_end, lo, hi;

    if (!g_dump.on)
        return;
    block_end = g_dump.pos + (uint64_t)frames;
    lo = g_dump.pos > g_dump.first ? g_dump.pos : g_dump.first;
    hi = block_end < g_dump.end ? block_end : g_dump.end;
    if (lo < hi)
        memcpy(g_dump.buf + (size_t)(lo - g_dump.first) * SDL_OUT_CHANNELS,
               pcm + (size_t)(lo - g_dump.pos) * SDL_OUT_CHANNELS,
               (size_t)(hi - lo) * SDL_OUT_CHANNELS * sizeof(int16_t));
    g_dump.pos = block_end;
    if (block_end >= g_dump.end)
        capture_finish();
}

/* ---- device ---- */

typedef struct {
    int enabled;                     /* RECOMP_AUDIO is not "0" */
    int queue_blocks;                /* RECOMP_AUDIO_BLOCKS, 2..64, else 8 */
    int has_volume;                  /* RECOMP_AUDIO_VOLUME given ... */
    int volume_pct;                  /* ... as an integer percent */
    SDL_AudioSpec spec;
} OutputRequest;

static void read_output_request(OutputRequest *req)
{
    const char *e;

    memset(req, 0, sizeof *req);
    e = getenv("RECOMP_AUDIO");
    req->enabled = !(e && strcmp(e, "0") == 0);
    req->queue_blocks = 8;
    e = getenv("RECOMP_AUDIO_BLOCKS");
    if (e) {
        int n = atoi(e);
        if (n >= 2 && n <= 64)
            req->queue_blocks = n;
    }
    e = getenv("RECOMP_AUDIO_VOLUME");
    if (e && *e) {
        req->has_volume = 1;
        req->volume_pct = atoi(e);
    }
    SDL_zero(req->spec);
    req->spec.freq = SDL_OUT_RATE;
    req->spec.format = AUDIO_S16SYS;
    req->spec.channels = SDL_OUT_CHANNELS;
    req->spec.samples = 1024;
    req->spec.callback = NULL;       /* push model */
}

int xa2_init(void)
{
    OutputRequest req;
    SDL_AudioSpec have;
    const char *drv;

    if (output_device)
        return 1;
    read_output_request(&req);
    if (!req.enabled) {
        fprintf(stderr, "[AUDIO] RECOMP_AUDIO=0: no device opened, APU blocks paced by wall time\n");
        return 0;
    }
    queue_goal_blocks = req.queue_blocks;
    if (req.has_volume)
        xa2_set_master_volume((float)req.volume_pct / 100.0f);

    g_sdl_started_audio = 0;
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            fprintf(stderr, "[AUDIO] cannot start SDL audio (%s)\n", SDL_GetError());
            return 0;
        }
        g_sdl_started_audio = 1;
    }

    SDL_zero(have);
    /* Keep the application's PCM format fixed: with no allowed changes SDL
     * converts to whatever the device uses. */
    output_device = SDL_OpenAudioDevice(NULL, 0, &req.spec, &have, 0);
    if (!output_device) {
        fprintf(stderr, "[AUDIO] cannot open the SDL output device (%s)\n", SDL_GetError());
        if (g_sdl_started_audio)
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        g_sdl_started_audio = 0;
        return 0;
    }
    /* The device opens paused: set up the capture and counters first. */
    pcm_capture_setup();
    g_sdl_blocks = 0;
    SDL_PauseAudioDevice(output_device, 0);
    drv = SDL_GetCurrentAudioDriver();
    fprintf(stderr, "[AUDIO] SDL output started: driver=%s rate=%d channels=%d device_frames=%d queue_frames=%d\n",
            drv ? drv : "?", have.freq, have.channels, have.samples, queue_goal_blocks * SDL_OUT_BLOCK);
    return 1;
}

void xa2_shutdown(void)
{
    if (!output_device)
        return;
    SDL_CloseAudioDevice(output_device);
    output_device = 0;
    capture_release();               /* an unfinished capture is dropped */
    if (g_sdl_started_audio)
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    g_sdl_started_audio = 0;
    fprintf(stderr, "[AUDIO] SDL output closed: rejected=%llu starved=%llu accepted=%llu blocks\n",
            (unsigned long long)atomic_load(&s_out_counts.dropped),
            (unsigned long long)atomic_load(&s_out_counts.underruns),
            (unsigned long long)g_sdl_blocks);
}

int xa2_is_active(void)
{
    return output_device != 0;
}

int xa2_queued(void)
{
    if (!output_device)
        return 0;
    return (int)(SDL_GetQueuedAudioSize(output_device) / SDL_OUT_BLOCK_BYTES);
}

int xa2_queue_target(void)
{
    return queue_goal_blocks;
}

#if defined(__APPLE__)
void xa2_pause(int on)
{
    if (!output_device)
        return;
    if (!on)
        SDL_ClearQueuedAudio(output_device);     /* resume with fresh audio, not a stale backlog */
    SDL_PauseAudioDevice(output_device, on ? 1 : 0);
}
#endif

/* The PCM handed to the device: input statistics, then volume and limiter.
 * The capture sees the limited samples once SDL has taken them. */
static void prepare_block(const int16_t *in, int16_t *out, int frames)
{
    xa2_count_input(in, frames * SDL_OUT_CHANNELS);
    apu_output_safety(in, out, frames * SDL_OUT_CHANNELS);
}

int xa2_submit_samples(const int16_t *samples, int num_samples)
{
    int16_t out[SDL_OUT_MAX_FRAMES][SDL_OUT_CHANNELS];
    int n = num_samples;

    if (!output_device || n <= 0)
        return 0;
    if (n > SDL_OUT_MAX_FRAMES)
        n = SDL_OUT_MAX_FRAMES;

    /* Cap pending audio at four target windows. */
    switch (queue_admission(xa2_queued(), 4 * queue_goal_blocks, g_sdl_blocks > 0)) {
    case QUEUE_FULL:
        return 0;
    case QUEUE_STARVED:
        if (starvation_report_due())
            fprintf(stderr, "[AUDIO] playback queue empty\n");
        break;
    default:
        break;
    }

    prepare_block(samples, &out[0][0], n);
    if (SDL_QueueAudio(output_device, out, (Uint32)(n * SDL_OUT_CHANNELS * (int)sizeof(int16_t))) != 0)
        return 0;

    capture_feed(&out[0][0], n);
    g_sdl_blocks++;
    count_accepted(n);
    return 1;
}

int xa2_get_buffer_size(void) { return SDL_OUT_BLOCK; }

#endif /* _WIN32 */
