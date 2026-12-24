// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// mac_perf.m: the Mac host's performance report and frame-time capture.
//
// RECOMP_FPS_LOG=1 starts a thread named "perf" that prints, every 10 s:
//   [perf] CPU X% of a core: <name> Y% pN, ...; thermal nominal|fair|serious|critical|unknown, N threads
//   [perf] APU N frames/s (1500 = real time), frame thread X% busy
//   [perf] APU pacing: <text>
//   [perf] audio out: N queue underruns, N dropped, Q of T blocks queued, peak P      (when the output is open)
//   [perf] APU ring voices: S of T samples stale (X.XX%)
//   [perf] frames: N flips in S s (F fps), frame ms p50 A p95 B p99 C max D, stutters K (> L ms)
// CPU is user + system time of each thread since the last report (a new thread counts all of its time), the six busiest
// with their name (or id in hex) and base scheduling priority (47 user-interactive, 37 user-initiated, 31 default,
// 20 utility). The frames line covers the flips of the same 10 s; a stutter is a flip interval over twice the target
// (the step lock's 33.4 ms, or 16.7 ms with the 60 fps tweak; with the lock off 16.7 ms, 33.3 ms with
// RECOMP_FPS_CAP=30, or a lower RECOMP_FPS_LIMIT).
//
// RECOMP_FRAME_CSV=<path> writes one line per flip: flip index, host time in microseconds (mach absolute time, the
// clock of CLOCK_UPTIME_RAW), interval in microseconds (0 for the first flip). The header line is
// "flip,host_us,interval_us".
//
// The flip time is taken in the renderer's overlay hook (once per presented frame, on the render thread, after the
// drawable was acquired): the renderer offers no presented time to the host. The render thread only stores a time
// stamp in a ring; this thread does the rest (CSV writes, statistics), every 250 ms. With neither switch the hook is
// the overlay's own function: no cost at all.
//
// RECOMP_HITCH_PROF=<path> (a diagnostic, off by default) starts a thread named "hitchprof": while no flip has come
// for 1.5 flip periods (25 ms at 60 fps) it takes the stack of every other thread once a millisecond (suspend, registers, frame-pointer walk within
// the thread's own stack, resume; nothing is allocated or locked while a thread is held). When the flip comes and the
// interval was 3 flip periods or more (50 ms at 60 fps) the hitch's stacks go to the file: "B <image load address>" once, then per hitch
// "H <flip> <interval ms> <samples>" and "S <thread name> <pc> <pc> ..." (innermost first). tools/hitch_report.py
// counts and symbolises them.
#import <Foundation/Foundation.h>
#include <mach-o/dyld.h>

#include <mach/mach.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "apu.h"
#include "apu_xaudio2.h"
#include "host_calc.h"
#include "mac_host.h"
#include "overlay.h"

extern MCPXAPUState *g_apu_state;
int mcpx_apu_pacing_stats(char *buf, int cap);              // apu_core.c
void mcpx_apu_ring_stats(uint32_t *stale, uint32_t *total);  // apu_vp.c

#define TICK_NS (250ull * 1000 * 1000)
#define REPORT_US (10ull * 1000 * 1000)
#define RING 4096                     // flip stamps between two drains (250 ms): room for 16000 fps
#define WINDOW_MAX 32768              // flip intervals in one 10 s window
#define THREADS_MAX 512
#define TOP 6

static int s_log;                     // RECOMP_FPS_LOG=1
static FILE *s_csv;                   // RECOMP_FRAME_CSV
static FILE *s_hitch;                 // RECOMP_HITCH_PROF
static double s_target_ms;

// ---- flips: one writer (the render thread), one reader (under s_drain_lock) ----
static uint64_t s_ring[RING];
static _Atomic uint64_t s_written;
static pthread_mutex_t s_drain_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t s_read, s_prev_us;
static uint32_t s_window[WINDOW_MAX];
static unsigned s_window_n;

int game_steplock_on(void);   /* the game's step lock: 0 off, else its rate */

static uint64_t now_us(void)
{
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000;
}

int mac_perf_init(void)
{
    const char *csv = getenv("RECOMP_FRAME_CSV");
    s_log = hc_flag(getenv("RECOMP_FPS_LOG"), 0);
    s_target_ms = hc_target_ms(getenv("RECOMP_FPS_CAP"), getenv("RECOMP_FPS_LIMIT"));
    switch (game_steplock_on()) {   /* the step lock decides the flips: races at 30 fps, or 60 with the tweak */
    case 30: s_target_ms = 1001.0 / 30.0; break;
    case 61: s_target_ms = 1001.0 / 60.0; break;
    }
    {   // a host limit below the step lock's rate still sets the flips (RECOMP_FPS_LIMIT=15: 66.7 ms)
        double lim = hc_target_ms(NULL, getenv("RECOMP_FPS_LIMIT"));
        if (lim > s_target_ms)
            s_target_ms = lim;
    }
    if (csv && *csv) {
        s_csv = fopen(csv, "w");
        if (s_csv) {
            setvbuf(s_csv, NULL, _IOFBF, 1 << 16);
            fprintf(s_csv, "flip,host_us,interval_us\n");
            fprintf(stderr, "[perf] frame times to %s\n", csv);
        } else {
            fprintf(stderr, "[perf] cannot write %s\n", csv);
        }
    }
    const char *hp = getenv("RECOMP_HITCH_PROF");
    if (hp && *hp) {
        s_hitch = fopen(hp, "w");
        if (s_hitch) {
            fprintf(s_hitch, "B %p\n", (void *)_dyld_get_image_header(0));
            fprintf(stderr, "[perf] hitch stacks to %s\n", hp);
        } else {
            fprintf(stderr, "[perf] cannot write %s\n", hp);
        }
    }
    return s_log || s_csv || s_hitch;
}

void mac_perf_flip(void *command_buffer, void *texture)
{
    uint64_t n = atomic_load_explicit(&s_written, memory_order_relaxed);
    s_ring[n % RING] = now_us();
    atomic_store_explicit(&s_written, n + 1, memory_order_release);
    overlay_present_metal(command_buffer, texture);
}

// Takes the stamps written since the last drain: CSV lines, and intervals for the window.
static void drain(void)
{
    uint64_t end;
    pthread_mutex_lock(&s_drain_lock);
    end = atomic_load_explicit(&s_written, memory_order_acquire);
    if (end - s_read > RING) {            // the reader fell behind a whole ring: those stamps are gone (a gap in the CSV)
        s_read = end - RING;
        s_prev_us = 0;
    }
    for (; s_read < end; s_read++) {
        uint64_t t = s_ring[s_read % RING];
        uint64_t iv = s_prev_us && t > s_prev_us ? t - s_prev_us : 0;
        s_prev_us = t;
        if (s_csv)
            fprintf(s_csv, "%llu,%llu,%llu\n", (unsigned long long)s_read, (unsigned long long)t,
                    (unsigned long long)iv);
        if (iv && s_window_n < WINDOW_MAX)
            s_window[s_window_n++] = iv > UINT32_MAX ? UINT32_MAX : (uint32_t)iv;
    }
    if (s_csv)
        fflush(s_csv);
    pthread_mutex_unlock(&s_drain_lock);
}

void mac_perf_quit(void)
{
    if (s_csv)
        drain();
}

// ---- CPU per thread ----
typedef struct {
    uint64_t id, cpu_us;
} ThreadMark;

static ThreadMark s_marks[THREADS_MAX];
static int s_nmarks;

typedef struct {
    uint64_t busy_us[THREADS_MAX];
    int prio[THREADS_MAX];
    char name[THREADS_MAX][32];
    int n;
} ThreadSample;

static uint64_t mark_of(uint64_t id, int *found)
{
    for (int i = 0; i < s_nmarks; i++)
        if (s_marks[i].id == id) {
            *found = 1;
            return s_marks[i].cpu_us;
        }
    *found = 0;
    return 0;
}

// Every thread's CPU time since the last call; the marks are replaced by the live threads (ended ones are forgotten).
static void sample_threads(ThreadSample *out)
{
    thread_act_array_t list;
    mach_msg_type_number_t count = 0;
    static ThreadMark next[THREADS_MAX];
    int nnext = 0;
    out->n = 0;
    if (task_threads(mach_task_self(), &list, &count) != KERN_SUCCESS)
        return;
    for (mach_msg_type_number_t i = 0; i < count; i++) {
        thread_identifier_info_data_t ident;
        thread_extended_info_data_t ext;
        mach_msg_type_number_t n1 = THREAD_IDENTIFIER_INFO_COUNT, n2 = THREAD_EXTENDED_INFO_COUNT;
        if (thread_info(list[i], THREAD_IDENTIFIER_INFO, (thread_info_t)&ident, &n1) == KERN_SUCCESS &&
            thread_info(list[i], THREAD_EXTENDED_INFO, (thread_info_t)&ext, &n2) == KERN_SUCCESS &&
            nnext < THREADS_MAX) {
            uint64_t cpu = (ext.pth_user_time + ext.pth_system_time) / 1000;
            int found;
            uint64_t before = mark_of(ident.thread_id, &found);
            int k = out->n++;
            out->busy_us[k] = found && cpu >= before ? cpu - before : found ? 0 : cpu;
            out->prio[k] = ext.pth_priority;
            if (ext.pth_name[0])
                snprintf(out->name[k], sizeof out->name[k], "%s", ext.pth_name);
            else
                snprintf(out->name[k], sizeof out->name[k], "0x%llx", (unsigned long long)ident.thread_id);
            next[nnext].id = ident.thread_id;
            next[nnext].cpu_us = cpu;
            nnext++;
        }
        mach_port_deallocate(mach_task_self(), list[i]);
    }
    vm_deallocate(mach_task_self(), (vm_address_t)list, count * sizeof(thread_act_t));
    memcpy(s_marks, next, (size_t)nnext * sizeof next[0]);
    s_nmarks = nnext;
}

static const char *thermal_text(void)
{
    @autoreleasepool {
        switch ([NSProcessInfo processInfo].thermalState) {
        case NSProcessInfoThermalStateNominal: return "nominal";
        case NSProcessInfoThermalStateFair: return "fair";
        case NSProcessInfoThermalStateSerious: return "serious";
        case NSProcessInfoThermalStateCritical: return "critical";
        }
    }
    return "unknown";
}

static void report_cpu(double wall_us)
{
    static ThreadSample s;
    int top[TOP], n;
    uint64_t total = 0;
    char line[1024];
    size_t at;
    sample_threads(&s);
    for (int i = 0; i < s.n; i++)
        total += s.busy_us[i];
    n = hc_top(s.busy_us, s.n, TOP, top);
    at = (size_t)snprintf(line, sizeof line, "[perf] CPU %.0f%% of a core:", 100.0 * total / wall_us);
    for (int i = 0; i < n && at < sizeof line; i++)
        at += (size_t)snprintf(line + at, sizeof line - at, "%s %s %.0f%% p%d", i ? "," : "", s.name[top[i]],
                               100.0 * s.busy_us[top[i]] / wall_us, s.prio[top[i]]);
    fprintf(stderr, "%s; thermal %s, %d threads\n", line, thermal_text(), s.n);
}

static void report_audio(void)
{
    static uint64_t underruns0, dropped0;
    char pacing[512];
    uint32_t stale = 0, total = 0;
    int apu_fps = 0;
    float apu_busy = 0.0f;
    if (!g_apu_state)
        return;
    mcpx_apu_rate_sample(&apu_fps, &apu_busy);
    fprintf(stderr, "[perf] APU %d frames/s (1500 = real time), frame thread %.0f%% busy\n",
            apu_fps, 100.0 * apu_busy);
    mcpx_apu_pacing_stats(pacing, sizeof pacing);
    fprintf(stderr, "[perf] APU pacing: %s\n", pacing);
    if (xa2_is_active()) {
        Xa2Stats st;
        xa2_get_stats(&st);
        fprintf(stderr, "[perf] audio out: %llu queue underruns, %llu dropped, %d of %d blocks queued, peak %d\n",
                (unsigned long long)(st.underruns - underruns0), (unsigned long long)(st.dropped - dropped0),
                xa2_queued(), xa2_queue_target(), st.peak);
        underruns0 = st.underruns;
        dropped0 = st.dropped;
    }
    mcpx_apu_ring_stats(&stale, &total);
    fprintf(stderr, "[perf] APU ring voices: %u of %u samples stale (%.2f%%)\n", stale, total,
            total ? 100.0 * stale / total : 0.0);
}

static void report_frames(double wall_us)
{
    HcFrameStats st;
    pthread_mutex_lock(&s_drain_lock);
    switch (game_steplock_on()) {   /* the 60 fps row can change between races */
    case 30: s_target_ms = 1001.0 / 30.0; break;
    case 61: s_target_ms = 1001.0 / 60.0; break;
    }
    hc_frame_stats(s_window, s_window_n, wall_us / 1e6, s_target_ms, &st);
    s_window_n = 0;
    pthread_mutex_unlock(&s_drain_lock);
    fprintf(stderr, "[perf] frames: %u flips in %.1f s (%.1f fps), frame ms p50 %.2f p95 %.2f p99 %.2f max %.2f, "
            "stutters %u (> %.1f ms)\n", st.frames, wall_us / 1e6, st.fps, st.p50, st.p95, st.p99, st.max, st.stutters,
            2.0 * s_target_ms);
}

static void *perf_thread(void *arg)
{
    static ThreadSample baseline;
    uint64_t next_ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), window0 = now_us();
    (void)arg;
    pthread_setname_np("perf");
    if (s_log)
        sample_threads(&baseline);
    for (;;) {
        uint64_t now;
        struct timespec ts;
        next_ns += TICK_NS;
        now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (next_ns > now) {
            ts.tv_sec = (time_t)((next_ns - now) / 1000000000ull);
            ts.tv_nsec = (long)((next_ns - now) % 1000000000ull);
            nanosleep(&ts, NULL);
        } else {
            next_ns = now;            // a long stall (sleep, debugger): do not catch up tick by tick
        }
        drain();
        now = now_us();
        if (s_log && now - window0 >= REPORT_US) {
            double wall = (double)(now - window0);
            window0 = now;
            report_cpu(wall);
            report_audio();
            report_frames(wall);
        }
    }
    return NULL;
}

// ---- hitch stacks (RECOMP_HITCH_PROF) ----
#define HS_DEPTH 48
#define HS_MAX 6000                   // stacks kept for one hitch (about 250 ms of 24 threads)

typedef struct {
    uint16_t depth;
    uint64_t pc[HS_DEPTH];
} HitchStack;

static HitchStack s_hs[HS_MAX];
static char s_hs_names[HS_MAX][32];     // the thread's name, with each stack: threads come and go between samples

// The stack of one held thread: pc, then the return addresses along the frame-pointer chain, every frame inside
// [lo, hi) and above the one before.
static int hs_walk(thread_act_t th, uintptr_t lo, uintptr_t hi, uint64_t *pc)
{
#if defined(__arm64__)
    arm_thread_state64_t st;
    mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT;
    uintptr_t fp;
    int d = 0;
    if (thread_get_state(th, ARM_THREAD_STATE64, (thread_state_t)&st, &n) != KERN_SUCCESS)
        return 0;
    pc[d++] = arm_thread_state64_get_pc(st);
    pc[d++] = arm_thread_state64_get_lr(st);
    fp = arm_thread_state64_get_fp(st);
    while (d < HS_DEPTH && fp >= lo && fp + 16 <= hi && !(fp & 7)) {
        uintptr_t fr[2], next, ret;
        vm_size_t got = 0;
        // Read through the kernel, not a load: a thread that is exiting can have its stack unmapped already.
        if (vm_read_overwrite(mach_task_self(), fp, sizeof fr, (vm_address_t)fr, &got) != KERN_SUCCESS
                || got != sizeof fr)
            break;
        next = fr[0];
        ret = fr[1];
        if (!ret)
            break;
        pc[d++] = ret & 0x0000FFFFFFFFFFFFull;    // strip pointer authentication bits
        if (next <= fp)
            break;
        fp = next;
    }
    return d;
#else
    (void)th; (void)lo; (void)hi; (void)pc;
    return 0;
#endif
}

// One stack of every thread but this one, appended at *n (up to HS_MAX).
static void hs_sample_all(int *n)
{
    thread_act_array_t list;
    mach_msg_type_number_t count = 0;
    thread_act_t self = mach_thread_self();
    if (task_threads(mach_task_self(), &list, &count) != KERN_SUCCESS) {
        mach_port_deallocate(mach_task_self(), self);
        return;
    }
    for (mach_msg_type_number_t i = 0; i < count; i++) {
        pthread_t pt;
        uintptr_t hi, lo;
        if (list[i] == self || *n >= HS_MAX)
            goto next;
        pt = pthread_from_mach_thread_np(list[i]);
        if (!pt)
            goto next;
        hi = (uintptr_t)pthread_get_stackaddr_np(pt);
        lo = hi - pthread_get_stacksize_np(pt);
        {
            char *name = s_hs_names[*n];
            pthread_getname_np(pt, name, sizeof s_hs_names[0]);
            if (!name[0])
                snprintf(name, sizeof s_hs_names[0], "t%u", i);
            for (char *c = name; *c; c++)
                if (*c == ' ')
                    *c = '_';              // one word per field in the file
        }
        if (thread_suspend(list[i]) == KERN_SUCCESS) {
            HitchStack *h = &s_hs[*n];
            h->depth = (uint16_t)hs_walk(list[i], lo, hi, h->pc);
            thread_resume(list[i]);
            if (h->depth)
                (*n)++;
        }
    next:
        mach_port_deallocate(mach_task_self(), list[i]);
    }
    vm_deallocate(mach_task_self(), (vm_address_t)list, count * sizeof(thread_act_t));
    mach_port_deallocate(mach_task_self(), self);
}

static void *hitch_thread(void *arg)
{
    uint64_t seen = 0, last_us = now_us(), start_us, report_us;
    int n = 0;
    (void)arg;
    pthread_setname_np("hitchprof");
    hc_hitch_limits(s_target_ms, &start_us, &report_us);   // 1.5 and 3 flip periods (25 and 50 ms at 60 fps)
    for (;;) {
        struct timespec ts = { 0, 1000000 };
        uint64_t flips, now, iv, flip;
        nanosleep(&ts, NULL);
        // After the sleep: a flip that came during it ends the wait before any stack is taken for it.
        flips = atomic_load_explicit(&s_written, memory_order_acquire);
        now = now_us();
        if (flips != seen) {
            // The stacks belong to the wait for the first new flip; a second one in the same look is not joined to it.
            flip = hc_hitch_next(s_ring, RING, seen, flips, &last_us, &iv);
            if (iv >= report_us && n > 0) {
                fprintf(s_hitch, "H %llu %.1f %d\n", (unsigned long long)flip, iv / 1000.0, n);
                for (int k = 0; k < n; k++) {
                    fprintf(s_hitch, "S %s", s_hs_names[k]);
                    for (int d = 0; d < s_hs[k].depth; d++)
                        fprintf(s_hitch, " %llx", (unsigned long long)s_hs[k].pc[d]);
                    fputc('\n', s_hitch);
                }
                fflush(s_hitch);
            }
            seen = flips;
            n = 0;
            continue;
        }
        if (now - last_us >= start_us && n < HS_MAX)
            hs_sample_all(&n);
    }
    return NULL;
}

void mac_perf_start(void)
{
    pthread_t t;
    if (s_hitch) {
        if (pthread_create(&t, NULL, hitch_thread, NULL) == 0)
            pthread_detach(t);
        else
            fprintf(stderr, "[perf] cannot start the hitch thread\n");
    }
    if (!s_log && !s_csv)
        return;
    if (pthread_create(&t, NULL, perf_thread, NULL) == 0)
        pthread_detach(t);
    else
        fprintf(stderr, "[perf] cannot start the perf thread\n");
}
