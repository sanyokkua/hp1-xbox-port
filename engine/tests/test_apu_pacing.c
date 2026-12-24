/* SPDX-License-Identifier: MIT */
/* The APU frame thread's host side (apu_core.c): wall-clock pacing of the 256-sample blocks with its catch-up and
 * restart rules, the [perf] pacing line and its reset, the frame-rate accessors, the interrupt line, the guest-side
 * lock taker and the microsecond clock. The test includes apu_core.c to reach the static parts. No output device is
 * opened: the device queue seen by the pacing is a fake (fake_active, fake_queued, and a delay inside the queue query
 * that stands for a slow query or a preemption there). */
#include <pthread.h>
#include <sched.h>
#include <time.h>

#define xa2_is_active fake_xa2_is_active
#define xa2_queued fake_xa2_queued
#define xa2_queue_target fake_xa2_queue_target
#define xbox_set_irq_line fake_set_irq_line
#include "apu_core.c"
#undef xa2_is_active
#undef xa2_queued
#undef xa2_queue_target
#undef xbox_set_irq_line

#include <stdio.h>

static int fake_active, fake_queued, fake_query_delay_us;

/* The interrupt line as the APU writes it: forwarded to the runtime's line, the last level kept. A publication of
 * level 1 (irq_hold_high) or 0 (irq_hold_low) can be held inside the write until the test says go or 100 ms pass: that stands for the
 * publishing thread being preempted between computing the level and writing it. */
void xbox_set_irq_line(uint32_t vector, int level);   /* the runtime's line (xbox_devbus.c) */
static _Atomic int irq_last_level = -1;
static _Atomic int irq_hold_high, irq_hold_low, irq_held, irq_go;
void fake_set_irq_line(uint32_t vector, int level)
{
    if (atomic_exchange(level ? &irq_hold_high : &irq_hold_low, 0)) {
        atomic_store(&irq_held, 1);
        for (int i = 0; i < 100 && !atomic_load(&irq_go); i++) {
            struct timespec ts = { 0, 1000000L };
            nanosleep(&ts, NULL);
        }
    }
    atomic_store(&irq_last_level, level);
    xbox_set_irq_line(vector, level);
}

int fake_xa2_is_active(void) { return fake_active; }
int fake_xa2_queue_target(void) { return 8; }
int fake_xa2_queued(void)
{
    if (fake_query_delay_us) {
        struct timespec ts = { 0, fake_query_delay_us * 1000L };
        nanosleep(&ts, NULL);
    }
    return fake_queued;
}

/* Reading the report clears the counters. */
static void pace_clear(void)
{
    char none[1];
    mcpx_apu_pacing_stats(none, 0);
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

uint32_t xbox_irq_pending_mask(void);

static int64_t now_us(void) { return qemu_clock_get_us(QEMU_CLOCK_REALTIME); }

static void test_clock(void)
{
    int64_t a = qemu_clock_get_ns(QEMU_CLOCK_REALTIME) / 1000;
    int64_t b = qemu_clock_get_us(QEMU_CLOCK_REALTIME);
    int64_t c = qemu_clock_get_ns(QEMU_CLOCK_REALTIME) / 1000;
    CHECK(a <= b && b <= c);
    CHECK(c - a < 1000);
}

/* The portable count * unit / freq against the 128-bit one: the clock rates and units the runtime uses, the edges,
 * negative counts, a product past 2^64 in the rest term, and random inputs whose result fits. */
static void test_qpc_scale(void)
{
#if defined(__SIZEOF_INT128__)
    static const int64_t freqs[] = { 1, 3, 1000, 24000000, 10000000, 1000000000, 3000000007LL, INT64_MAX };
    static const int64_t units[] = { 0, 1, 1000, 1000000, 1000000000, 4000000000LL, INT64_MAX };
    uint64_t seed = 0x9E3779B97F4A7C15ull;
    int bad = 0;

    for (unsigned f = 0; f < sizeof freqs / sizeof freqs[0]; f++)
        for (unsigned u = 0; u < sizeof units / sizeof units[0]; u++) {
            const int64_t counts[] = { 0, 1, -1, freqs[f] - 1, freqs[f], -freqs[f] + 1, 123456789012345LL,
                                       -987654321098LL, INT64_MAX, INT64_MIN + 1 };
            for (unsigned c = 0; c < sizeof counts / sizeof counts[0]; c++) {
                __int128 wide = (__int128)counts[c] * units[u] / freqs[f];
                if (wide > INT64_MAX || wide < INT64_MIN)
                    continue;                                   /* the result itself does not fit: no contract */
                if (qemu_qpc_scale_portable(counts[c], freqs[f], units[u]) != (int64_t)wide)
                    bad++;
            }
        }
    for (int i = 0; i < 200000; i++) {
        int64_t count, freq, unit;
        __int128 wide;
        seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
        count = (int64_t)seed >> (seed & 31);
        seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
        freq = (int64_t)(seed >> 1 >> (seed & 63)) | 1;
        seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
        unit = (int64_t)(seed >> 1 >> (seed & 63));
        wide = (__int128)count * unit / freq;
        if (wide > INT64_MAX || wide < INT64_MIN)
            continue;
        if (qemu_qpc_scale_portable(count, freq, unit) != (int64_t)wide)
            bad++;
    }
    CHECK(bad == 0);
    CHECK(qemu_qpc_scale(10000000LL * 3600 * 24, 10000000LL, 1000000000LL) == 86400LL * 1000000000LL);
#endif
}

static void test_throttle(MCPXAPUState *d)
{
    char line[512];
    long long blocks, waits, asked, slept, lowq, restarts, lost, worst;

    pace_clear();
    d->ep_frame_div = 0;

    /* first block: the clock starts now, no wait, no restart counted */
    int64_t t0 = now_us();
    throttle(d);
    CHECK(d->next_frame_time_us >= t0 + EP_FRAME_US && d->next_frame_time_us <= now_us() + EP_FRAME_US);
    CHECK(g_pace.blocks == 1 && g_pace.restarts == 0 && g_pace.waits == 0);

    /* right after: about 5 ms to the deadline, waited in whole ms; the deadline moves one block on */
    int64_t deadline = d->next_frame_time_us;
    t0 = now_us();
    throttle(d);
    int64_t t1 = now_us();
    CHECK(g_pace.waits >= 1);
    CHECK(t1 >= deadline - 1000);                       /* under 1 ms left is not waited */
    CHECK(t1 - t0 < 100000);
    CHECK(d->next_frame_time_us == deadline + EP_FRAME_US);
    CHECK(g_pace.asked_us % 1000 == 0 && g_pace.asked_us >= 4000);

    /* 50 ms late: made up, no wait and no restart, the deadline still one block on */
    pace_clear();
    d->next_frame_time_us = now_us() - 50000;
    deadline = d->next_frame_time_us;
    throttle(d);
    CHECK(g_pace.waits == 0 && g_pace.restarts == 0);
    CHECK(d->next_frame_time_us == deadline + EP_FRAME_US);
    CHECK(g_pace.worst_late_us >= 50000 && g_pace.worst_late_us < 150000);

    /* 200 ms late: the clock restarts at now, the lateness counted as lost */
    d->next_frame_time_us = now_us() - 200000;
    t0 = now_us();
    throttle(d);
    CHECK(g_pace.restarts == 1);
    CHECK(g_pace.lost_us >= 200000 && g_pace.lost_us < 300000);
    CHECK(d->next_frame_time_us >= t0 + EP_FRAME_US && d->next_frame_time_us <= now_us() + EP_FRAME_US);
    CHECK(g_pace.worst_late_us >= 200000);

    /* only every 8th EP frame paces */
    d->ep_frame_div = 3;
    deadline = d->next_frame_time_us;
    throttle(d);
    CHECK(g_pace.blocks == 2 && d->next_frame_time_us == deadline);
    d->ep_frame_div = 0;

    /* the [perf] line, then everything back to zero */
    int n = mcpx_apu_pacing_stats(line, sizeof line);
    CHECK(n == (int)strlen(line));
    CHECK(sscanf(line, "blocks=%lld waits=%lld wait_asked_ms=%lld wait_slept_ms=%lld low_queue_blocks=%lld"
                       " restarts=%lld restart_lost_ms=%lld worst_late_ms=%lld", &blocks, &waits, &asked, &slept,
                 &lowq, &restarts, &lost, &worst) == 8);
    CHECK(blocks == 2 && waits == 0 && lowq == 0 && restarts == 1 && lost >= 200 && worst >= 200);
    mcpx_apu_pacing_stats(line, sizeof line);
    CHECK(strcmp(line, "blocks=0 waits=0 wait_asked_ms=0 wait_slept_ms=0 low_queue_blocks=0 restarts=0"
                       " restart_lost_ms=0 worst_late_ms=0 fe_traps=0 fe_trap_ms=0 idle_frames=0 idle_counter_off=0"
                       " idle_fe_stopped=0 gap_waits_1ms=0") == 0);
    g_pace.idle_counter_off = 2;
    g_pace.idle_front_end = 3;
    g_pace.traps = 1;
    g_pace.trap_us = 4999;
    mcpx_apu_pacing_stats(line, sizeof line);
    CHECK(strstr(line, " fe_traps=1 fe_trap_ms=4 idle_frames=5 idle_counter_off=2 idle_fe_stopped=3 ") != NULL);

    /* a short buffer is cut, the length says so */
    char tiny[10];
    CHECK(mcpx_apu_pacing_stats(tiny, sizeof tiny) == 9 && strcmp(tiny, "blocks=0 ") == 0);
}

/* The wait is decided on a clock read after the queue query: a query that used up the time left must not be followed
 * by a wait for that time. */
static void test_throttle_device(MCPXAPUState *d)
{
    pace_clear();
    d->ep_frame_div = 0;
    fake_active = 1;

    /* queue at its goal, 2.5 ms to the deadline, the query takes 4 ms: the block is due when the wait is decided */
    fake_queued = 8;
    fake_query_delay_us = 4000;
    d->next_frame_time_us = now_us() + 2500;
    int64_t deadline = d->next_frame_time_us;
    throttle(d);
    CHECK(g_pace.waits == 0 && g_pace.asked_us == 0);
    CHECK(g_pace.low_queue == 0);
    CHECK(d->next_frame_time_us == deadline + EP_FRAME_US);

    /* under half the goal: out at once, the deadline stays where it was */
    pace_clear();
    fake_query_delay_us = 0;
    fake_queued = 3;
    d->next_frame_time_us = now_us() + 4000;
    deadline = d->next_frame_time_us;
    throttle(d);
    CHECK(g_pace.low_queue == 1 && g_pace.waits == 0);
    CHECK(d->next_frame_time_us == deadline);
    CHECK(g_pace.restarts == 0 && g_pace.lost_us == 0);

    /* under half the goal and 200 ms late: the deadline restarts at now, and that restart is counted with its
     * lost time exactly as on the full-queue path */
    pace_clear();
    d->next_frame_time_us = now_us() - 200000;
    int64_t t0 = now_us();
    throttle(d);
    CHECK(g_pace.low_queue == 1 && g_pace.waits == 0);
    CHECK(g_pace.restarts == 1);
    CHECK(g_pace.lost_us >= 200000 && g_pace.lost_us < 300000);
    CHECK(d->next_frame_time_us >= t0 && d->next_frame_time_us <= now_us());

    fake_active = 0;
    fake_queued = 0;
    pace_clear();
}

/* Why a frame ran as a monitor-only frame. A test-tone frame with the front end running is neither reason. */
static void test_monitor_only_reasons(void)
{
    pace_clear();
    count_monitor_only_frame(true, 0);
    CHECK(g_pace.idle_counter_off == 1 && g_pace.idle_front_end == 0);
    count_monitor_only_frame(false, NV_PAPU_FECTL_FEMETHMODE_TRAPPED);
    count_monitor_only_frame(false, NV_PAPU_FECTL_FEMETHMODE_HALTED);
    CHECK(g_pace.idle_counter_off == 1 && g_pace.idle_front_end == 2);
    count_monitor_only_frame(false, 0);                /* test tone, front end running */
    CHECK(g_pace.idle_counter_off == 1 && g_pace.idle_front_end == 2);
    pace_clear();
}

/* The reporter takes and clears the counters while the frame thread adds to them: no count may be lost or doubled. */
enum { RACE_ADDS = 200000 };

static void *race_producer(void *arg)
{
    (void)arg;
    for (int i = 0; i < RACE_ADDS; i++) {
        pace_add(&g_pace.blocks, 1);
        pace_add(&g_pace.slept_us, 1000);
    }
    return NULL;
}

static void test_report_race(void)
{
    pthread_t t;
    char line[512];
    long long blocks = 0, slept = 0, b, w, a, s;

    pace_clear();
    CHECK(pthread_create(&t, NULL, race_producer, NULL) == 0);
    for (int i = 0; i < 2000; i++) {
        mcpx_apu_pacing_stats(line, sizeof line);
        if (sscanf(line, "blocks=%lld waits=%lld wait_asked_ms=%lld wait_slept_ms=%lld", &b, &w, &a, &s) == 4) {
            blocks += b;
            slept += s;
        }
    }
    pthread_join(t, NULL);
    mcpx_apu_pacing_stats(line, sizeof line);
    CHECK(sscanf(line, "blocks=%lld waits=%lld wait_asked_ms=%lld wait_slept_ms=%lld", &b, &w, &a, &s) == 4);
    blocks += b;
    slept += s;
    CHECK(blocks == RACE_ADDS);
    CHECK(slept == RACE_ADDS);   /* 1 ms per add */
}

/* The rate word: both values come from the same publication, also while the frame thread replaces it. */
static _Atomic int rate_stop;
static void *rate_writer(void *arg)
{
    (void)arg;
    for (int i = 0; !atomic_load(&rate_stop); i = (i + 1) % 1000)
        rate_publish(1000 + i, (float)i / 1000.0f);   /* busy is always (frames - 1000) / 1000 */
    return NULL;
}

static void test_accessors(void)
{
    pthread_t t;
    int f, torn = 0;
    float b;

    rate_publish(1499, 0.25f);
    CHECK(mcpx_apu_frames_per_second() == 1499);
    CHECK(mcpx_apu_utilization() == 0.25f);
    mcpx_apu_rate_sample(&f, &b);
    CHECK(f == 1499 && b == 0.25f);
    rate_publish(-1, 1.0f);
    mcpx_apu_rate_sample(&f, NULL);
    CHECK(f == -1);

    CHECK(pthread_create(&t, NULL, rate_writer, NULL) == 0);
    for (int i = 0; i < 200000; i++) {
        mcpx_apu_rate_sample(&f, &b);
        if (f >= 1000 && b != (float)(f - 1000) / 1000.0f)
            torn++;
    }
    atomic_store(&rate_stop, 1);
    pthread_join(t, NULL);
    CHECK(torn == 0);
}

static void test_irq(MCPXAPUState *d)
{
    d->regs[NV_PAPU_IEN] = NV_PAPU_ISTS_GINTSTS | NV_PAPU_ISTS_FEVINTSTS;
    d->regs[NV_PAPU_ISTS] = NV_PAPU_ISTS_FEVINTSTS;
    update_irq(d);
    CHECK(xbox_irq_pending_mask() & (1u << 5));
    CHECK(d->regs[NV_PAPU_ISTS] & NV_PAPU_ISTS_GINTSTS);
    d->regs[NV_PAPU_ISTS] = 0;
    update_irq(d);
    CHECK(!(xbox_irq_pending_mask() & (1u << 5)));
}

/* The frame thread publishes a raised interrupt and is held between computing level 1 and writing it; meanwhile the
 * guest acknowledges the bit. Whatever the timing, the line ends at the level ISTS gives: low, nothing pending. */
static void *irq_frame_side(void *arg)
{
    update_irq((MCPXAPUState *)arg);
    return NULL;
}

static void test_irq_publication_order(MCPXAPUState *d)
{
    pthread_t t;

    d->regs[NV_PAPU_IEN] = NV_PAPU_ISTS_GINTSTS | NV_PAPU_ISTS_FEVINTSTS;
    d->regs[NV_PAPU_ISTS] = NV_PAPU_ISTS_FEVINTSTS;
    atomic_store(&irq_held, 0);
    atomic_store(&irq_go, 0);
    atomic_store(&irq_hold_high, 1);
    if (pthread_create(&t, NULL, irq_frame_side, d) != 0) {
        CHECK(!"no thread");
        return;      /* nobody to wait for */
    }
    while (!atomic_load(&irq_held)) {
        struct timespec ts = { 0, 100000L };
        nanosleep(&ts, NULL);
    }
    mcpx_apu_write(d, NV_PAPU_ISTS, NV_PAPU_ISTS_FEVINTSTS, 4);   /* the guest's acknowledgment */
    atomic_store(&irq_go, 1);
    pthread_join(t, NULL);
    CHECK((d->regs[NV_PAPU_ISTS] & ~NV_PAPU_ISTS_GINTSTS) == 0);
    CHECK(!(d->regs[NV_PAPU_ISTS] & NV_PAPU_ISTS_GINTSTS));
    CHECK(atomic_load(&irq_last_level) == 0);
    CHECK(!(xbox_irq_pending_mask() & (1u << 5)));
}

/* The other order: the guest's acknowledgment has computed level 0 and is held before writing it; meanwhile the frame
 * thread raises another bit and publishes. The raised bit must not be lost: the line ends high. */
static void *irq_guest_side(void *arg)
{
    mcpx_apu_write(arg, NV_PAPU_ISTS, NV_PAPU_ISTS_FEVINTSTS, 4);
    return NULL;
}

static void test_irq_raised_during_acknowledge(MCPXAPUState *d)
{
    pthread_t guest, frame;

    d->regs[NV_PAPU_IEN] = NV_PAPU_ISTS_GINTSTS | NV_PAPU_ISTS_FEVINTSTS | NV_PAPU_ISTS_FETINTSTS;
    d->regs[NV_PAPU_ISTS] = NV_PAPU_ISTS_FEVINTSTS;
    update_irq(d);
    atomic_store(&irq_held, 0);
    atomic_store(&irq_go, 0);
    atomic_store(&irq_hold_low, 1);
    if (pthread_create(&guest, NULL, irq_guest_side, d) != 0) {
        CHECK(!"no thread");
        return;      /* nobody to wait for */
    }
    while (!atomic_load(&irq_held)) {
        struct timespec ts = { 0, 100000L };
        nanosleep(&ts, NULL);
    }
    qatomic_or(&d->regs[NV_PAPU_ISTS], NV_PAPU_ISTS_FETINTSTS);     /* as the front end's trap does */
    if (pthread_create(&frame, NULL, irq_frame_side, d) != 0) {
        CHECK(!"no thread");
        return;      /* nobody to wait for */
    }
    struct timespec ts = { 0, 5000000L };                           /* time to publish, if nothing stops it */
    nanosleep(&ts, NULL);
    atomic_store(&irq_go, 1);
    pthread_join(guest, NULL);
    pthread_join(frame, NULL);
    CHECK(d->regs[NV_PAPU_ISTS] == (NV_PAPU_ISTS_FETINTSTS | NV_PAPU_ISTS_GINTSTS));
    CHECK(atomic_load(&irq_last_level) == 1);
    CHECK(xbox_irq_pending_mask() & (1u << 5));
}

/* Free-running rounds: the frame side raises a trap while the guest acknowledges a notification (even rounds) or the
 * trap itself (odd rounds). After each round the line is what ISTS gives, and a bit nobody acknowledged is still up. */
enum { IRQ_ROUNDS = 20000 };
static _Atomic int irq_round, irq_round_done;

static void *irq_raiser(void *arg)
{
    MCPXAPUState *d = arg;
    for (int r = 1; r <= IRQ_ROUNDS; r++) {
        while (atomic_load(&irq_round) != r)
            sched_yield();
        qatomic_or(&d->regs[NV_PAPU_ISTS], NV_PAPU_ISTS_FETINTSTS);
        update_irq(d);
        atomic_store(&irq_round_done, r);
    }
    return NULL;
}

static void test_irq_rounds(MCPXAPUState *d)
{
    pthread_t t;
    int lost = 0, stuck = 0;

    d->regs[NV_PAPU_IEN] = NV_PAPU_ISTS_GINTSTS | NV_PAPU_ISTS_FEVINTSTS | NV_PAPU_ISTS_FETINTSTS;
    if (pthread_create(&t, NULL, irq_raiser, d) != 0) {
        CHECK(!"no thread");
        return;      /* nobody to wait for */
    }
    for (int r = 1; r <= IRQ_ROUNDS; r++) {
        const uint32_t ack = r & 1 ? NV_PAPU_ISTS_FETINTSTS : NV_PAPU_ISTS_FEVINTSTS;
        qatomic_set(&d->regs[NV_PAPU_ISTS], NV_PAPU_ISTS_FEVINTSTS);
        atomic_store(&irq_round, r);
        mcpx_apu_write(d, NV_PAPU_ISTS, ack, 4);
        while (atomic_load(&irq_round_done) != r)
            sched_yield();
        const uint32_t ists = qatomic_read(&d->regs[NV_PAPU_ISTS]);
        const int high = (xbox_irq_pending_mask() & (1u << 5)) != 0;
        const int pending = (ists & ~NV_PAPU_ISTS_GINTSTS) != 0;
        if (!(ists & (r & 1 ? NV_PAPU_ISTS_FEVINTSTS : NV_PAPU_ISTS_FETINTSTS)) || (pending && !high))
            lost++;
        if (!pending && high)
            stuck++;
    }
    pthread_join(t, NULL);
    CHECK(lost == 0);
    CHECK(stuck == 0);
}

static void test_lock_guest(MCPXAPUState *d)
{
    apu_guest_lock_enter(d);
    CHECK(d->guest_lock_wanted == 0);
    qemu_mutex_unlock(&d->lock);
}

int main(void)
{
    static MCPXAPUState d;

    unsetenv("RECOMP_APU_TRACE");
    qemu_mutex_init(&d.lock);
    qemu_cond_init(&d.cond);
    test_clock();
    test_qpc_scale();
    qemu_mutex_lock(&d.lock);
    test_throttle(&d);
    test_throttle_device(&d);
    qemu_mutex_unlock(&d.lock);
    test_monitor_only_reasons();
    test_report_race();
    test_accessors();
    test_irq(&d);
    test_irq_publication_order(&d);
    test_irq_raised_during_acknowledge(&d);
    test_irq_rounds(&d);
    test_lock_guest(&d);
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("apu_pacing: ok");
    return 0;
}
