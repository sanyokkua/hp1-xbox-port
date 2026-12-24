// SPDX-License-Identifier: MIT
/*
 * guest_sched.c - how guest threads share the one emulated CPU.
 *
 *   guest lock      lifted code runs on one host thread at a time (FIFO tickets)
 *   dispatch lock   a thread at DISPATCH_LEVEL or above keeps ISRs and DPCs out
 *   kernel depth    where a thread may be suspended safely
 *   thread table    KTHREAD (the thread's TIB VA) <-> host thread
 *   deferred start  a new thread runs once its creator blocks or yields
 *
 * The Xbox has one CPU, and title code assumes that only one of its threads
 * runs at a time and that an interrupt or a DPC pre-empts a thread rather than
 * running beside it. Host threads give the guest lock up in every kernel call
 * that can block, at the periodic yield of a marked poll loop, and when another
 * thread has waited for it (g_gil_contended, read at every lifted function
 * entry).
 *
 * Lock order: the dispatch lock is never waited for while holding the guest
 * lock (a DPC holds the first and wants the second).
 */

#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <pthread.h>
#endif

/* The guest lock's wait is a condition-variable wait, a pthread cancellation
 * point, and TerminateThread is pthread_cancel on POSIX. Cancelled there, the
 * thread would leave the lock's mutex held. So cancellation is held off while
 * the mutex is held; a pending cancel acts at the thread's next cancellation
 * point outside it. */
static int cancel_off(void)
{
#ifndef _WIN32
    int old = 0;
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
    return old;
#else
    return 0;
#endif
}

static void cancel_restore(int old)
{
#ifndef _WIN32
    pthread_setcancelstate(old, NULL);
#else
    (void)old;
#endif
}

/* ==========================================================================
 * Guest lock
 * ========================================================================== */

volatile int g_gil_contended;

/* AArch64: the single lock taken by every lock-prefixed operation whose operand
 * is not 4-byte aligned (recomp_types.h, recomp_rmw32_locked). */
volatile unsigned char g_recomp_unaligned_rmw_lock;

static INIT_ONCE          s_gl_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION   s_gl_cs;
static CONDITION_VARIABLE s_gl_cv;
static uint64_t           s_gl_next;      /* tickets handed out */
static uint64_t           s_gl_serving;   /* ticket that may hold the lock */
static int                s_gl_on;
static int                s_gl_eager;
static int                s_gl_fast;
/* Eager mode only: waiters per guest priority (Win32 level + 16), and the
 * holder's priority. Under s_gl_cs. */
static int                s_gl_waiting[32];
static int                s_gl_holder_prio;

static XBOX_THREAD_LOCAL int t_gl_depth;       /* nesting; 0 = not held */
static XBOX_THREAD_LOCAL int t_gl_no_preempt;  /* inside an ISR or DPC */
static XBOX_THREAD_LOCAL int t_gl_main;

#define GL_TIME_CRITICAL (THREAD_PRIORITY_TIME_CRITICAL + 16)

static int env_starts(const char *name, char c)
{
    const char *v = getenv(name);
    return v && *v == c;
}

static BOOL CALLBACK gl_init(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&s_gl_cs);
    InitializeConditionVariable(&s_gl_cv);
    s_gl_on    = !env_starts("RECOMP_GIL", '0');
    s_gl_eager = s_gl_on && env_starts("RECOMP_GIL_EAGER", '1');
    s_gl_fast  = !env_starts("RECOMP_KERNEL_FAST", '0');
    if (s_gl_on)
        fprintf(stderr, "  [GIL] guest lock on: one guest thread runs at a time%s\n",
                s_gl_eager ? " (eager hand-over by priority)" : "");
    return TRUE;
}

static void gl_ready(void)
{
    InitOnceExecuteOnce(&s_gl_once, gl_init, NULL, NULL);
}

int guest_lock_enabled(void)
{
    gl_ready();
    return s_gl_on;
}

int guest_lock_kernel_fast(void)
{
    gl_ready();
    return s_gl_fast;
}

uint64_t guest_lock_tickets(void)
{
    return __atomic_load_n(&s_gl_next, __ATOMIC_ACQUIRE);
}

static int gl_my_priority(void)
{
    int p = GetThreadPriority(GetCurrentThread()) + 16;
    return p < 0 ? 0 : p > 31 ? 31 : p;
}

/* Eager mode: should this waiter make the holder yield now? */
static int gl_urgent(int prio)
{
    if (prio == GL_TIME_CRITICAL && prio > s_gl_holder_prio)
        return 1;
    return t_gl_main && prio >= s_gl_holder_prio;
}

/* Cancellation is turned off only for the condition-variable wait and the one
 * log line, the cancellation points under the mutex: pthread_setcancelstate is
 * a system call on macOS, twice per hand-over, and the uncontended acquire at
 * every kernel call has no cancellation point at all. Off the cost was ~14% of
 * the game thread's time in HP1 (2026-12-20). */
static void gl_acquire(void)
{
    uint64_t ticket;
    int prio = 0;
    int cancel = -1;                      /* -1: not turned off */

    EnterCriticalSection(&s_gl_cs);
    ticket = s_gl_next;
    __atomic_store_n(&s_gl_next, ticket + 1, __ATOMIC_RELEASE);
    if (s_gl_eager) {
        prio = gl_my_priority();
        s_gl_waiting[prio]++;
    }
    while (s_gl_serving != ticket) {
        if (cancel < 0)
            cancel = cancel_off();
        /* DISPATCH work runs before anything below it on the Xbox. */
        if (xbox_dispatch_held_here() || (s_gl_eager && gl_urgent(prio)))
            g_gil_contended = 1;
        if (!SleepConditionVariableCS(&s_gl_cv, &s_gl_cs, 1) && s_gl_serving != ticket)
            g_gil_contended = 1;          /* waited 1 ms: ask the holder to yield */
    }
    if (s_gl_eager) {
        s_gl_waiting[prio]--;
        if (prio != s_gl_holder_prio) {
            static unsigned seen;          /* bit per priority, printed once */
            if (!(seen & (1u << prio))) {
                seen |= 1u << prio;
                if (cancel < 0)
                    cancel = cancel_off();
                fprintf(stderr, "  [GIL] eager: first holder at priority %d\n", prio);
            }
        }
        s_gl_holder_prio = prio;
        g_gil_contended = prio < GL_TIME_CRITICAL && s_gl_waiting[GL_TIME_CRITICAL] > 0;
    } else if (s_gl_next - s_gl_serving <= 1) {
        g_gil_contended = 0;              /* nobody queued behind */
    }
    LeaveCriticalSection(&s_gl_cs);
    if (cancel >= 0)
        cancel_restore(cancel);
}

static void gl_release(void)
{
    EnterCriticalSection(&s_gl_cs);
    s_gl_serving++;
    WakeAllConditionVariable(&s_gl_cv);
    LeaveCriticalSection(&s_gl_cs);
}

void xbox_gil_enter(void)
{
    if (!guest_lock_enabled())
        return;
    if (t_gl_depth++ == 0)
        gl_acquire();
}

void xbox_gil_leave(void)
{
    if (!guest_lock_enabled() || t_gl_depth == 0)
        return;
    if (--t_gl_depth == 0)
        gl_release();
}

int xbox_gil_suspend(void)
{
    int depth = t_gl_depth;

    if (!guest_lock_enabled() || depth == 0)
        return 0;
    t_gl_depth = 0;
    gl_release();
    return depth;
}

void xbox_gil_resume(int depth)
{
    if (depth <= 0 || !guest_lock_enabled())
        return;
    if (t_gl_depth > 0) {          /* already held: only the count changes */
        t_gl_depth += depth;
        return;
    }
    gl_acquire();
    t_gl_depth = depth;
}

void xbox_gil_isr_begin(void)
{
    xbox_gil_enter();
    t_gl_no_preempt++;
}

void xbox_gil_isr_end(void)
{
    t_gl_no_preempt--;
    xbox_gil_leave();
}

void xbox_gil_mark_main(void)
{
    t_gl_main = 1;
}

int xbox_gil_is_main(void)
{
    return t_gl_main != 0;
}

int xbox_gil_held_here(void)
{
    return t_gl_depth > 0;
}

void recomp_spin_yield(void)
{
    int depth = xbox_gil_suspend();
    SwitchToThread();
    xbox_gil_resume(depth);
}

void recomp_preempt(void)
{
    int depth;

    if (t_gl_depth == 0 || t_gl_no_preempt || xbox_dispatch_held_here())
        return;
    depth = xbox_gil_suspend();
    SwitchToThread();
    xbox_gil_resume(depth);
}

/* ==========================================================================
 * Dispatch lock
 * ========================================================================== */

static INIT_ONCE        s_disp_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION s_disp_cs;
static XBOX_THREAD_LOCAL int t_disp_held;

static BOOL CALLBACK disp_init(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&s_disp_cs);
    return TRUE;
}

void xbox_dispatch_transition(KIRQL old_irql, KIRQL new_irql)
{
    if (old_irql < DISPATCH_LEVEL && new_irql >= DISPATCH_LEVEL && !t_disp_held) {
        InitOnceExecuteOnce(&s_disp_once, disp_init, NULL, NULL);
        if (!TryEnterCriticalSection(&s_disp_cs)) {
            /* Busy: its holder may be a DPC waiting for the guest lock. */
            int depth = xbox_gil_suspend();
            EnterCriticalSection(&s_disp_cs);
            xbox_gil_resume(depth);
        }
        t_disp_held = 1;
        xbox_kernel_depth_add(1);
    } else if (old_irql >= DISPATCH_LEVEL && new_irql < DISPATCH_LEVEL && t_disp_held) {
        xbox_kernel_depth_add(-1);
        t_disp_held = 0;
        LeaveCriticalSection(&s_disp_cs);
    }
}

int xbox_dispatch_held_here(void)
{
    return t_disp_held;
}

/* A thread that ends while raised gives the dispatch lock back, or every
 * other thread's next raise would wait forever. */
static void dispatch_release_on_exit(void)
{
    if (t_disp_held) {
        t_disp_held = 0;
        LeaveCriticalSection(&s_disp_cs);
    }
}

/* ==========================================================================
 * Kernel depth
 * ========================================================================== */

#define DEPTH_SLOTS 256
static struct { volatile LONG tid; volatile LONG depth; } s_kdepth_tab[DEPTH_SLOTS];
static XBOX_THREAD_LOCAL int t_depth_slot = -1;   /* -2: the table was full */

static int depth_find(DWORD tid)
{
    int i;
    for (i = 0; i < DEPTH_SLOTS; i++)
        if ((DWORD)s_kdepth_tab[i].tid == tid)
            return i;
    return -1;
}

static int depth_own_slot(void)
{
    LONG me = (LONG)GetCurrentThreadId();
    int i;

    if (t_depth_slot != -1)
        return t_depth_slot;
    for (i = 0; i < DEPTH_SLOTS; i++)
        if (InterlockedCompareExchange(&s_kdepth_tab[i].tid, me, 0) == 0) {
            s_kdepth_tab[i].depth = 0;
            return t_depth_slot = i;
        }
    return t_depth_slot = -2;
}

void xbox_kernel_depth_add(int delta)
{
    int slot = depth_own_slot();
    if (slot >= 0)
        InterlockedExchangeAdd(&s_kdepth_tab[slot].depth, delta);
}

int xbox_kernel_depth_of(DWORD tid)
{
    int slot = tid ? depth_find(tid) : -1;
    return slot < 0 ? -1 : (int)InterlockedCompareExchange(&s_kdepth_tab[slot].depth, 0, 0);
}

void xbox_kernel_depth_forget(void)
{
    if (t_depth_slot >= 0) {
        s_kdepth_tab[t_depth_slot].depth = 0;
        InterlockedExchange(&s_kdepth_tab[t_depth_slot].tid, 0);
    }
    t_depth_slot = -1;
}

/* ==========================================================================
 * Guest thread table
 * ========================================================================== */

#define GT_SLOTS 64
static struct { uint32_t kthread; DWORD tid; HANDLE h; } s_gt[GT_SLOTS];
static SRWLOCK s_gt_lock = SRWLOCK_INIT;

/* A handle of our own to the thread, or NULL for a thread this layer did not
 * create (it has no object to hold). */
static HANDLE gt_dup(HANDLE thread)
{
    const HANDLE pseudo = (HANDLE)(LONG_PTR)-2;   /* NtCurrentThread() */
    HANDLE dup = NULL;
    if (!thread || thread == pseudo)
        return NULL;
    if (!DuplicateHandle(GetCurrentProcess(), thread, GetCurrentProcess(), &dup,
                         0, FALSE, DUPLICATE_SAME_ACCESS) || dup == pseudo)
        return NULL;
    return dup;
}

/* Under the exclusive lock: the slot of tid, or a free one, or -1. */
static int gt_slot_for(DWORD tid)
{
    int i, free_slot = -1;
    for (i = 0; i < GT_SLOTS; i++) {
        if (s_gt[i].tid == tid)
            return i;
        if (!s_gt[i].tid && free_slot < 0)
            free_slot = i;
    }
    return free_slot;
}

static void gt_put(uint32_t kthread, DWORD tid, HANDLE thread)
{
    int slot;

    AcquireSRWLockExclusive(&s_gt_lock);
    slot = gt_slot_for(tid);
    if (slot >= 0) {
        if (s_gt[slot].tid != tid) {      /* a free slot (its handle is NULL) */
            s_gt[slot].tid = tid;
            s_gt[slot].kthread = 0;
        }
        if (!s_gt[slot].h)
            s_gt[slot].h = gt_dup(thread);
        if (kthread)
            s_gt[slot].kthread = kthread;
    }
    ReleaseSRWLockExclusive(&s_gt_lock);
    if (slot < 0) {
        static int said;
        if (!said++)
            fprintf(stderr, "  [KERNEL] guest thread table full (%d): thread %lu not tracked\n",
                    GT_SLOTS, (unsigned long)tid);
    }
}

uint32_t xbox_guest_thread_self(uint32_t kthread)
{
    DWORD me = GetCurrentThreadId();
    uint32_t known = 0;
    int i;

    AcquireSRWLockShared(&s_gt_lock);
    for (i = 0; i < GT_SLOTS; i++)
        if (s_gt[i].tid == me) {
            known = s_gt[i].kthread;
            break;
        }
    ReleaseSRWLockShared(&s_gt_lock);
    if (known && (known == kthread || !kthread))
        return known;
    gt_put(kthread, me, GetCurrentThread());
    return kthread ? kthread : known;
}

void xbox_guest_thread_register(uint32_t kthread, HANDLE thread)
{
    DWORD tid = GetThreadId(thread);
    if (tid)
        gt_put(kthread, tid, thread);
}

void xbox_guest_thread_forget(void)
{
    DWORD me = GetCurrentThreadId();
    HANDLE h = NULL;
    int i;

    AcquireSRWLockExclusive(&s_gt_lock);
    for (i = 0; i < GT_SLOTS; i++)
        if (s_gt[i].tid == me) {
            h = s_gt[i].h;
            s_gt[i].tid = 0;
            s_gt[i].kthread = 0;
            s_gt[i].h = NULL;
        }
    ReleaseSRWLockExclusive(&s_gt_lock);
    if (h)
        CloseHandle(h);
    xbox_kernel_depth_forget();
    dispatch_release_on_exit();
    if (t_gl_depth > 0) {            /* the same for the guest lock */
        t_gl_depth = 0;
        gl_release();
    }
}

/* A new handle to the thread, which the caller closes; NULL if unknown. It is
 * duplicated under the table lock: the thread can exit and its table handle be
 * closed (xbox_guest_thread_forget) at any moment after the lock is released. */
/* ==========================================================================
 * Thread objects
 *
 * A thread's TIB stands in for its KTHREAD everywhere else, but it is not
 * shaped like one: GetExitCodeThread reads the dispatcher header's signal
 * state at +4 (the TIB's TLS pointer, never 0, so every thread looked ended)
 * and the exit status at +0x120. So ObReferenceObjectByHandle hands out a
 * separate object, made by the bridge; this table only remembers which thread
 * it belongs to. An entry outlives its thread, which is when the exit code is
 * asked for; when the table is full an ended thread's entry is reused (its
 * guest block is left as it is), never a live one's. Thread ids come from a
 * counter and are not reused.
 * ========================================================================== */

#define TO_SLOTS 256
static struct { DWORD tid; uint32_t obj; int ended; } s_to[TO_SLOTS];

uint32_t xbox_thread_object_get(DWORD tid, uint32_t (*make)(void))
{
    uint32_t obj = 0;
    int i, slot = -1, ended = -1;

    if (!tid)
        return 0;
    AcquireSRWLockExclusive(&s_gt_lock);
    for (i = 0; i < TO_SLOTS; i++) {
        if (s_to[i].tid == tid) {
            obj = s_to[i].obj;
            break;
        }
        if (!s_to[i].tid && slot < 0)
            slot = i;
        if (s_to[i].tid && s_to[i].ended && ended < 0)
            ended = i;
    }
    if (!obj) {
        if (slot < 0)
            slot = ended;                    /* a live thread's object is never taken away */
        if (slot >= 0 && (obj = make()) != 0) {
            s_to[slot].tid = tid;
            s_to[slot].obj = obj;
            s_to[slot].ended = 0;
        }
    }
    ReleaseSRWLockExclusive(&s_gt_lock);
    if (!obj && slot < 0) {
        static int said;
        if (!said++)
            fprintf(stderr, "  [KERNEL] thread object table full (%d live threads)\n", TO_SLOTS);
    }
    return obj;
}

void xbox_thread_object_ended(DWORD tid)
{
    int i;

    AcquireSRWLockExclusive(&s_gt_lock);
    for (i = 0; i < TO_SLOTS; i++)
        if (tid && s_to[i].tid == tid)
            s_to[i].ended = 1;
    ReleaseSRWLockExclusive(&s_gt_lock);
}

uint32_t xbox_thread_object_of_tid(DWORD tid)
{
    uint32_t obj = 0;
    int i;

    if (!tid)
        return 0;
    AcquireSRWLockShared(&s_gt_lock);
    for (i = 0; i < TO_SLOTS; i++)
        if (s_to[i].tid == tid) {
            obj = s_to[i].obj;
            break;
        }
    ReleaseSRWLockShared(&s_gt_lock);
    return obj;
}

/* Under the lock: the thread a thread object belongs to, or 0. */
static DWORD to_tid_of(uint32_t obj)
{
    int i;
    for (i = 0; i < TO_SLOTS; i++)
        if (s_to[i].tid && s_to[i].obj == obj)
            return s_to[i].tid;
    return 0;
}

HANDLE xbox_guest_thread_open(uint32_t kthread)
{
    HANDLE h = NULL;
    DWORD by_obj;
    int i;

    if (!kthread)
        return NULL;
    AcquireSRWLockShared(&s_gt_lock);
    by_obj = to_tid_of(kthread);             /* given the thread object, not the TIB */
    for (i = 0; i < GT_SLOTS; i++)
        if (s_gt[i].tid && (s_gt[i].kthread == kthread || s_gt[i].tid == by_obj)) {
            if (s_gt[i].h)
                h = gt_dup(s_gt[i].h);
            break;
        }
    ReleaseSRWLockShared(&s_gt_lock);
    return h;
}

uint32_t xbox_guest_thread_of_tid(DWORD tid)
{
    uint32_t k = 0;
    int i;

    if (!tid)
        return 0;
    AcquireSRWLockShared(&s_gt_lock);
    for (i = 0; i < GT_SLOTS; i++)
        if (s_gt[i].tid == tid) {
            k = s_gt[i].kthread;
            break;
        }
    ReleaseSRWLockShared(&s_gt_lock);
    return k;
}

/* ==========================================================================
 * Deferred thread start
 *
 * On the Xbox a new thread does not run until its creator blocks or yields,
 * and CRI's movie scheduler stores the new thread's handle after the create
 * returns, for the thread to use. So a new thread is created suspended and
 * started at its creator's next released kernel call, or after 5 ms.
 * ========================================================================== */

#define DEFER_SLOTS 16
static struct { HANDLE h; DWORD creator; ULONGLONG at; } s_def[DEFER_SLOTS];
static INIT_ONCE        s_def_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION s_def_cs;
static volatile LONG    s_def_count;

static BOOL CALLBACK def_init(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&s_def_cs);
    return TRUE;
}

int xbox_deferred_start_add(HANDLE thread)
{
    HANDLE dup = NULL;
    int i;

    if (!DuplicateHandle(GetCurrentProcess(), thread, GetCurrentProcess(), &dup,
                         0, FALSE, DUPLICATE_SAME_ACCESS))
        return 0;
    InitOnceExecuteOnce(&s_def_once, def_init, NULL, NULL);
    EnterCriticalSection(&s_def_cs);
    for (i = 0; i < DEFER_SLOTS; i++)
        if (!s_def[i].h) {
            s_def[i].h = dup;
            s_def[i].creator = GetCurrentThreadId();
            s_def[i].at = GetTickCount64();
            InterlockedIncrement(&s_def_count);
            LeaveCriticalSection(&s_def_cs);
            return 1;
        }
    LeaveCriticalSection(&s_def_cs);
    CloseHandle(dup);
    return 0;
}

/* Start the entries that match: mine (creator == me) or older than ms. */
static void def_start(DWORD me, unsigned ms)
{
    HANDLE go[DEFER_SLOTS];
    ULONGLONG now;
    int i, n = 0;

    if (!InterlockedCompareExchange(&s_def_count, 0, 0))
        return;
    now = GetTickCount64();
    EnterCriticalSection(&s_def_cs);
    for (i = 0; i < DEFER_SLOTS; i++)
        if (s_def[i].h && (s_def[i].creator == me || now - s_def[i].at >= ms)) {
            go[n++] = s_def[i].h;
            s_def[i].h = NULL;
            InterlockedDecrement(&s_def_count);
        }
    LeaveCriticalSection(&s_def_cs);
    for (i = 0; i < n; i++) {
        ResumeThread(go[i]);
        CloseHandle(go[i]);
    }
}

void xbox_deferred_start_mine(void)
{
    def_start(GetCurrentThreadId(), ~0u);
}

void xbox_deferred_start_older_than(unsigned ms)
{
    def_start(0, ms);
}

/* ==========================================================================
 * Core pin: macOS has no thread affinity, so there is nothing to do.
 * ========================================================================== */

void xbox_guest_pin(int interrupt)
{
    (void)interrupt;
}
