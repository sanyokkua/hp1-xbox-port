/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/* The Nt timer exports through the kernel bridge, the path a title runs: NtCreateTimer (194), NtSetTimerEx (229),
 * NtCancelTimer (185), and a wait on the timer through NtWaitForSingleObjectEx (234). Guest memory is a stand-in
 * buffer; each call pushes the stdcall arguments on a guest stack and checks the bridge pops them.
 *
 * NT semantics: TimerType 0 = NotificationTimer (stays signalled), 1 = SynchronizationTimer (a satisfied wait resets
 * it); DueTime in 100 ns units, negative relative, positive absolute; Period in ms re-arms the timer from its first due
 * time; PreviousState (BOOLEAN*, may be NULL) gets the signal state before a set or cancel.
 * Plain C; exit code 0 = pass. */
#include "kernel.h"
#include "xbox_memory_layout.h"   /* the guest registers (g_eax, g_esp) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Provided by a generated title; this harness has none and calls no guest function. */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return NULL; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }
extern recomp_func_t recomp_lookup_kernel(uint32_t xbox_va);
extern ptrdiff_t g_xbox_mem_offset;

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

enum { THUNK_VA = 0x10000, STACK_VA = 0x20000, DATA_VA = 0x30000 };
enum { I_CREATE, I_SET, I_CANCEL, I_WAIT, I_COUNT };
static const uint32_t k_ords[I_COUNT] = { 194, 229, 185, 234 };

static uint8_t *mem;

#define G32(va) (*(uint32_t *)(mem + (va)))
#define G8(va)  (*(uint8_t *)(mem + (va)))
#define G64(va) (*(int64_t *)(mem + (va)))

/* Guest data slots */
enum { V_HANDLE = DATA_VA, V_DUE = DATA_VA + 0x10, V_TIMEOUT = DATA_VA + 0x20, V_PREV = DATA_VA + 0x30 };

static int pops_ok = 1;

/* Calls a bridged import with n stdcall arguments; returns eax. */
static uint32_t call(int idx, int n, const uint32_t *args)
{
    recomp_func_t fn = recomp_lookup_kernel(G32(THUNK_VA + 4 * idx));
    uint32_t *sp = (uint32_t *)(mem + STACK_VA);
    int i;
    if (!fn) { failures++; fprintf(stderr, "FAIL: ordinal %u not bridged\n", k_ords[idx]); return 0xFFFFFFFFu; }
    sp[0] = 0xBEEF0001u;
    for (i = 0; i < n; i++) sp[1 + i] = args[i];
    g_esp = STACK_VA;
    g_eax = 0xDEADBEEFu;
    fn();
    if (g_esp != STACK_VA + 4 + 4u * (uint32_t)n) {
        fprintf(stderr, "FAIL: ordinal %u left esp at +%u, expected +%u\n", k_ords[idx], g_esp - STACK_VA, 4 + 4 * n);
        pops_ok = 0;
    }
    return g_eax;
}

static uint32_t create(uint32_t type)
{
    uint32_t a[3] = { V_HANDLE, 0, type };
    G32(V_HANDLE) = 0;
    return call(I_CREATE, 3, a);
}

/* NtSetTimerEx(Handle, &DueTime, ApcRoutine, ApcMode, Context, WakeTimer, Period, &PreviousState) */
static uint32_t set(uint32_t h, int64_t due100ns, uint32_t apc, int32_t period_ms, uint32_t prev_va)
{
    uint32_t a[8] = { h, V_DUE, apc, 1, 0, 0, (uint32_t)period_ms, prev_va };
    G64(V_DUE) = due100ns;
    return call(I_SET, 8, a);
}

static uint32_t cancel(uint32_t h, uint32_t prev_va)
{
    uint32_t a[2] = { h, prev_va };
    return call(I_CANCEL, 2, a);
}

/* NtWaitForSingleObjectEx(Handle, WaitMode, Alertable, &Timeout) with a relative timeout in ms */
static uint32_t wait_ms(uint32_t h, int ms)
{
    uint32_t a[4] = { h, 1, 0, V_TIMEOUT };
    G64(V_TIMEOUT) = -(int64_t)ms * 10000;
    return call(I_WAIT, 4, a);
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

#define MS(x) (-(int64_t)(x) * 10000)

static void test_types(void)
{
    uint32_t n, s;
    CHECK(create(0) == STATUS_SUCCESS);
    n = G32(V_HANDLE);
    CHECK(create(1) == STATUS_SUCCESS);
    s = G32(V_HANDLE);
    CHECK(n && s && n != s);
    CHECK(create(2) != STATUS_SUCCESS);                  /* no such TIMER_TYPE */

    CHECK(wait_ms(n, 0) == STATUS_TIMEOUT);              /* created unsignalled */
    CHECK(set(n, MS(10), 0, 0, 0) == STATUS_SUCCESS);
    CHECK(set(s, MS(10), 0, 0, 0) == STATUS_SUCCESS);
    CHECK(wait_ms(n, 1000) == STATUS_SUCCESS);
    CHECK(wait_ms(n, 0) == STATUS_SUCCESS);              /* notification: stays signalled */
    CHECK(wait_ms(s, 1000) == STATUS_SUCCESS);
    CHECK(wait_ms(s, 0) == STATUS_TIMEOUT);              /* synchronization: the wait reset it */
}

static void test_period_and_state(void)
{
    uint32_t s, n;
    long long t0, t = 0;
    int k, ok = 1;
    CHECK(create(1) == STATUS_SUCCESS);
    s = G32(V_HANDLE);
    CHECK(create(0) == STATUS_SUCCESS);
    n = G32(V_HANDLE);

    /* 100 Hz, as Goblet of Fire's tick thread arms it */
    G8(V_PREV) = 0xAA;
    t0 = now_ms();
    CHECK(set(s, MS(10), 0, 10, V_PREV) == STATUS_SUCCESS);
    CHECK(G8(V_PREV) == 0);                               /* PreviousState written: was not signalled */
    for (k = 0; k < 10; k++)
        if (wait_ms(s, 500) != STATUS_SUCCESS) { ok = 0; break; }
    t = now_ms() - t0;
    CHECK(ok);
    CHECK(t >= 99 && t < 99 + 300);                       /* ten ticks of 10 ms, never early */

    /* cancel: PreviousState, then no more ticks */
    G8(V_PREV) = 0xAA;
    CHECK(cancel(s, V_PREV) == STATUS_SUCCESS);
    CHECK(G8(V_PREV) == 0 || G8(V_PREV) == 1);
    wait_ms(s, 0);                                        /* a tick latched before the cancel stays: take it */
    CHECK(wait_ms(s, 40) == STATUS_TIMEOUT);
    CHECK(cancel(s, 0) == STATUS_SUCCESS);                /* NULL PreviousState */

    /* a fired notification timer: set reports TRUE, then it is unsignalled until due */
    CHECK(set(n, MS(5), 0, 0, 0) == STATUS_SUCCESS);
    CHECK(wait_ms(n, 1000) == STATUS_SUCCESS);
    G8(V_PREV) = 0xAA;
    CHECK(cancel(n, V_PREV) == STATUS_SUCCESS);
    CHECK(G8(V_PREV) == 1);
    CHECK(wait_ms(n, 0) == STATUS_SUCCESS);               /* cancel keeps the signal */
    G8(V_PREV) = 0xAA;
    CHECK(set(n, MS(2000), 0, 0, V_PREV) == STATUS_SUCCESS);
    CHECK(G8(V_PREV) == 1);
    CHECK(wait_ms(n, 0) == STATUS_TIMEOUT);
    /* set while armed replaces the due time */
    CHECK(set(n, MS(20), 0, 0, 0) == STATUS_SUCCESS);
    CHECK(wait_ms(n, 500) == STATUS_SUCCESS);
    /* absolute due times count from the guest's KeQuerySystemTime */
    {
        LARGE_INTEGER now;
        long long t1;
        xbox_KeQuerySystemTime(&now);
        t1 = now_ms();
        CHECK(set(n, now.QuadPart + 300 * 10000, 0, 0, 0) == STATUS_SUCCESS);
        CHECK(wait_ms(n, 0) == STATUS_TIMEOUT);
        CHECK(wait_ms(n, 2000) == STATUS_SUCCESS);
        CHECK(now_ms() - t1 >= 290);
        CHECK(set(n, now.QuadPart - 10000000, 0, 0, 0) == STATUS_SUCCESS);   /* in the past: at once */
        CHECK(wait_ms(n, 0) == STATUS_SUCCESS);
    }
    /* an absolute due time in the past with a period: fires at once, then on the grid of that due time
     * (250 ms ago, 100 ms period: next in 50 ms, not 100) */
    {
        LARGE_INTEGER now;
        long long t1, dt;
        CHECK(create(1) == STATUS_SUCCESS);
        s = G32(V_HANDLE);
        xbox_KeQuerySystemTime(&now);
        t1 = now_ms();
        CHECK(set(s, now.QuadPart - 250 * 10000, 0, 100, 0) == STATUS_SUCCESS);
        CHECK(wait_ms(s, 0) == STATUS_SUCCESS);
        CHECK(wait_ms(s, 1000) == STATUS_SUCCESS);
        dt = now_ms() - t1;
        CHECK(dt >= 45 && dt < 95);
        CHECK(cancel(s, 0) == STATUS_SUCCESS);
    }
    /* an APC routine is accepted (not delivered: logged once); the timer still signals */
    CHECK(set(n, MS(5), 0x00012340u, 0, 0) == STATUS_SUCCESS);
    CHECK(wait_ms(n, 1000) == STATUS_SUCCESS);
}

static void test_bad_arguments(void)
{
    uint32_t a[8] = { 0, 0, 0, 1, 0, 0, 0, 0 };
    CHECK(create(1) == STATUS_SUCCESS);
    a[0] = G32(V_HANDLE);
    CHECK(call(I_SET, 8, a) == STATUS_INVALID_PARAMETER);   /* no DueTime */
    CHECK(set(0, MS(5), 0, 0, 0) == STATUS_INVALID_HANDLE);
    CHECK(cancel(0, 0) == STATUS_INVALID_HANDLE);
    CHECK(set(G32(V_HANDLE), MS(5), 0, -1, 0) != STATUS_SUCCESS);  /* negative period */
}

int main(void)
{
    uint32_t i;
    setvbuf(stdout, NULL, _IONBF, 0);
    mem = VirtualAlloc(NULL, 16 * 1024 * 1024, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem) { fprintf(stderr, "FAIL: no guest memory\n"); return 1; }
    g_xbox_mem_offset = (ptrdiff_t)mem;
    for (i = 0; i < I_COUNT; i++)
        G32(THUNK_VA + 4 * i) = 0x80000000u | k_ords[i];
    xbox_kernel_set_thunk_address(THUNK_VA, I_COUNT);
    xbox_kernel_bridge_init();

    test_types();
    test_period_and_state();
    test_bad_arguments();
    CHECK(pops_ok);

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("kernel_timer: all checks passed\n");
    return 0;
}
