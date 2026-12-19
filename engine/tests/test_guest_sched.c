// SPDX-License-Identifier: MIT
/* Unit tests for guest_sched.c: the guest ticket lock, the dispatch lock,
 * kernel depth, the guest thread table, thread objects and deferred thread start.
 * Plain C; exit code 0 = pass. */
#include "kernel.h"

#include <stdio.h>
#include <stdlib.h>

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

/* ---- the ticket lock: mutual exclusion and nesting ---- */

#define WORKERS 6
#define ROUNDS  2000
static volatile long s_inside, s_overlaps;
static long s_counter;            /* changed only under the guest lock */

static DWORD WINAPI lock_worker(LPVOID p)
{
    int i;
    (void)p;
    for (i = 0; i < ROUNDS; i++) {
        xbox_gil_enter();
        xbox_gil_enter();                         /* nests */
        if (__atomic_add_fetch(&s_inside, 1, __ATOMIC_SEQ_CST) != 1)
            __atomic_add_fetch(&s_overlaps, 1, __ATOMIC_SEQ_CST);
        s_counter++;
        if ((i & 63) == 0)
            SwitchToThread();                     /* give others a chance to break in */
        __atomic_sub_fetch(&s_inside, 1, __ATOMIC_SEQ_CST);
        xbox_gil_leave();
        xbox_gil_leave();
    }
    return 0;
}

static void test_mutual_exclusion(void)
{
    HANDLE t[WORKERS];
    uint64_t before = guest_lock_tickets();
    int i;

    for (i = 0; i < WORKERS; i++)
        t[i] = CreateThread(NULL, 0, lock_worker, NULL, 0, NULL);
    WaitForMultipleObjects(WORKERS, t, TRUE, INFINITE);
    for (i = 0; i < WORKERS; i++)
        CloseHandle(t[i]);
    CHECK(s_overlaps == 0);
    CHECK(s_counter == (long)WORKERS * ROUNDS);
    /* One ticket per outermost acquire; the nested enter takes none. */
    CHECK(guest_lock_tickets() - before == (uint64_t)WORKERS * ROUNDS);
}

static void test_suspend_resume(void)
{
    int depth;

    CHECK(!xbox_gil_held_here());
    xbox_gil_enter();
    xbox_gil_enter();
    CHECK(xbox_gil_held_here());
    depth = xbox_gil_suspend();
    CHECK(depth == 2);
    CHECK(!xbox_gil_held_here());
    xbox_gil_resume(depth);
    CHECK(xbox_gil_held_here());
    xbox_gil_leave();
    CHECK(xbox_gil_held_here());
    xbox_gil_leave();
    CHECK(!xbox_gil_held_here());
    CHECK(xbox_gil_suspend() == 0);              /* not held: nothing to give up */
    xbox_gil_leave();                             /* unbalanced leave is ignored */
    CHECK(!xbox_gil_held_here());
}

/* ---- FIFO: waiters get the lock in the order they asked ---- */

#define FIFO_N 4
static volatile long s_order[FIFO_N], s_order_n;

static DWORD WINAPI fifo_worker(LPVOID p)
{
    xbox_gil_enter();
    s_order[__atomic_fetch_add(&s_order_n, 1, __ATOMIC_SEQ_CST)] = (long)(intptr_t)p;
    xbox_gil_leave();
    return 0;
}

static void test_fifo(void)
{
    HANDLE t[FIFO_N];
    uint64_t base;
    int i;

    xbox_gil_enter();
    base = guest_lock_tickets();
    for (i = 0; i < FIFO_N; i++) {
        t[i] = CreateThread(NULL, 0, fifo_worker, (LPVOID)(intptr_t)i, 0, NULL);
        while (guest_lock_tickets() < base + (uint64_t)i + 1)   /* it has its ticket */
            SwitchToThread();
    }
    Sleep(5);                                     /* waiters time out at 1 ms: */
    CHECK(g_gil_contended);                       /* the holder was asked to yield */
    xbox_gil_leave();
    WaitForMultipleObjects(FIFO_N, t, TRUE, INFINITE);
    for (i = 0; i < FIFO_N; i++) {
        CloseHandle(t[i]);
        CHECK(s_order[i] == i);
    }
}

/* ---- dispatch lock and kernel depth ---- */

static volatile long s_disp_got;

static DWORD WINAPI disp_worker(LPVOID p)
{
    (void)p;
    xbox_dispatch_transition(PASSIVE_LEVEL, DISPATCH_LEVEL);
    s_disp_got = 1;
    xbox_dispatch_transition(DISPATCH_LEVEL, PASSIVE_LEVEL);
    return 0;
}

static void test_dispatch(void)
{
    DWORD me = GetCurrentThreadId();
    int d0 = xbox_kernel_depth_of(me);
    HANDLE t;

    xbox_kernel_depth_add(0);                     /* claims a slot */
    d0 = xbox_kernel_depth_of(me);
    CHECK(d0 == 0);
    xbox_dispatch_transition(PASSIVE_LEVEL, DISPATCH_LEVEL);
    CHECK(xbox_dispatch_held_here());
    CHECK(xbox_kernel_depth_of(me) == 1);         /* raised counts as in the kernel */
    xbox_dispatch_transition(DISPATCH_LEVEL, 28); /* above DISPATCH: no second take */
    CHECK(xbox_kernel_depth_of(me) == 1);

    t = CreateThread(NULL, 0, disp_worker, NULL, 0, NULL);
    Sleep(20);
    CHECK(s_disp_got == 0);                       /* another thread waits for DISPATCH */
    xbox_dispatch_transition(28, PASSIVE_LEVEL);
    CHECK(!xbox_dispatch_held_here());
    CHECK(xbox_kernel_depth_of(me) == 0);
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    CHECK(s_disp_got == 1);

    /* Waiting for DISPATCH gives the guest lock up, so a DPC holding DISPATCH
     * and wanting the guest lock cannot deadlock against us. */
    xbox_gil_enter();
    xbox_dispatch_transition(PASSIVE_LEVEL, DISPATCH_LEVEL);
    CHECK(xbox_gil_held_here());
    xbox_dispatch_transition(DISPATCH_LEVEL, PASSIVE_LEVEL);
    xbox_gil_leave();

    CHECK(xbox_kernel_depth_of(0) == -1);
    CHECK(xbox_kernel_depth_of(0x7FFFFFF0u) == -1);   /* never seen */
    xbox_kernel_depth_add(3);
    CHECK(xbox_kernel_depth_of(me) == 3);
    xbox_kernel_depth_add(-3);
    xbox_kernel_depth_forget();
    CHECK(xbox_kernel_depth_of(me) == -1);
}

/* A thread that ends while raised (and holding the guest lock) gives both back. */
static DWORD WINAPI raised_exit_worker(LPVOID p)
{
    (void)p;
    xbox_gil_enter();
    xbox_dispatch_transition(PASSIVE_LEVEL, DISPATCH_LEVEL);
    xbox_guest_thread_forget();                   /* what both exit paths call */
    return 0;
}

static void test_exit_while_raised(void)
{
    HANDLE t = CreateThread(NULL, 0, raised_exit_worker, NULL, 0, NULL);
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    xbox_gil_enter();                             /* would wait forever if kept */
    xbox_dispatch_transition(PASSIVE_LEVEL, DISPATCH_LEVEL);
    CHECK(xbox_dispatch_held_here());
    xbox_dispatch_transition(DISPATCH_LEVEL, PASSIVE_LEVEL);
    xbox_gil_leave();
}

/* ---- guest thread table ---- */

static volatile long s_go;
static volatile uint32_t s_self_seen;

static DWORD WINAPI table_worker(LPVOID p)
{
    s_self_seen = xbox_guest_thread_self(0);      /* known by its creator's registration */
    while (!s_go)
        Sleep(1);
    (void)p;
    xbox_guest_thread_forget();
    return 0;
}

static void test_thread_table(void)
{
    HANDLE t = CreateThread(NULL, 0, table_worker, NULL, CREATE_SUSPENDED, NULL);
    DWORD tid = GetThreadId(t);

    CHECK(tid != 0);
    xbox_guest_thread_register(0x00051000u, t);
    CHECK(xbox_guest_thread_of_tid(tid) == 0x00051000u);
    {
        HANDLE a = xbox_guest_thread_open(0x00051000u), b = xbox_guest_thread_open(0x00051000u);
        CHECK(a != NULL && b != NULL);                /* each caller holds its own reference */
        CHECK(GetThreadId(a) == tid);
        CloseHandle(a);
        CHECK(GetThreadId(b) == tid);                 /* closing one leaves the other */
        CloseHandle(b);
    }
    CHECK(xbox_guest_thread_open(0x00052000u) == NULL);
    CHECK(xbox_guest_thread_open(0) == NULL);
    ResumeThread(t);
    while (!s_self_seen)
        Sleep(1);
    CHECK(s_self_seen == 0x00051000u);
    s_go = 1;
    WaitForSingleObject(t, INFINITE);
    CHECK(xbox_guest_thread_of_tid(tid) == 0);    /* forgotten on exit */
    CHECK(xbox_guest_thread_open(0x00051000u) == NULL);
    CloseHandle(t);

    /* The main thread registers itself by its own TIB. */
    CHECK(xbox_guest_thread_self(0x00060000u) == 0x00060000u);
    CHECK(xbox_guest_thread_of_tid(GetCurrentThreadId()) == 0x00060000u);
    CHECK(xbox_guest_thread_self(0) == 0x00060000u);
    xbox_guest_thread_forget();
}

/* ---- deferred start ---- */

static volatile long s_ran;

static DWORD WINAPI defer_worker(LPVOID p)
{
    (void)p;
    s_ran++;
    return 0;
}

static void test_deferred_start(void)
{
    HANDLE t = CreateThread(NULL, 0, defer_worker, NULL, CREATE_SUSPENDED, NULL);

    CHECK(xbox_deferred_start_add(t));
    Sleep(20);
    CHECK(s_ran == 0);
    xbox_deferred_start_older_than(10000);        /* not that old */
    Sleep(20);
    CHECK(s_ran == 0);
    xbox_deferred_start_mine();                   /* the creator blocks: it starts */
    WaitForSingleObject(t, INFINITE);
    CHECK(s_ran == 1);
    CloseHandle(t);

    t = CreateThread(NULL, 0, defer_worker, NULL, CREATE_SUSPENDED, NULL);
    CHECK(xbox_deferred_start_add(t));
    Sleep(10);
    xbox_deferred_start_older_than(5);            /* the timer thread's 5 ms rule */
    WaitForSingleObject(t, INFINITE);
    CHECK(s_ran == 2);
    CloseHandle(t);
}

/* ---- thread objects: what ObReferenceObjectByHandle hands out ---- */

static uint32_t s_next_obj = 0x00071000u;
static int s_made;

static uint32_t make_obj(void)
{
    s_made++;
    return s_next_obj += 0x200;
}

static uint32_t make_none(void) { return 0; }

static DWORD WINAPI object_worker(LPVOID p)
{
    (void)p;
    while (!s_go)
        Sleep(1);
    xbox_guest_thread_forget();
    return 0;
}

static void test_thread_objects(void)
{
    HANDLE t = CreateThread(NULL, 0, object_worker, NULL, CREATE_SUSPENDED, NULL);
    DWORD tid = GetThreadId(t);
    uint32_t obj;
    HANDLE h;
    int i;

    s_go = 0;
    CHECK(xbox_thread_object_of_tid(tid) == 0);
    xbox_guest_thread_register(0x00053000u, t);
    obj = xbox_thread_object_get(tid, make_obj);
    CHECK(obj != 0 && s_made == 1);
    CHECK(xbox_thread_object_get(tid, make_obj) == obj && s_made == 1);   /* made once */
    CHECK(xbox_thread_object_of_tid(tid) == obj);
    /* The priority calls are given the object and must still reach the thread. */
    h = xbox_guest_thread_open(obj);
    CHECK(h != NULL && GetThreadId(h) == tid);
    if (h)
        CloseHandle(h);
    h = xbox_guest_thread_open(0x00053000u);      /* and the TIB still does too */
    CHECK(h != NULL);
    if (h)
        CloseHandle(h);

    ResumeThread(t);
    s_go = 1;
    WaitForSingleObject(t, INFINITE);
    xbox_thread_object_ended(tid);
    /* GetExitCodeThread asks after the thread is gone: the object outlives it. */
    CHECK(xbox_thread_object_of_tid(tid) == obj);
    CHECK(xbox_guest_thread_open(obj) == NULL);
    CloseHandle(t);

    CHECK(xbox_thread_object_get(0, make_obj) == 0);
    CHECK(xbox_thread_object_get(0x7FFF0000u, make_none) == 0);     /* nothing made: nothing kept */
    CHECK(xbox_thread_object_of_tid(0x7FFF0000u) == 0);

    /* Full of live threads: a new one gets no object, and no live one is evicted. */
    for (i = 0; i < 300; i++)
        xbox_thread_object_get(0x10000000u + (DWORD)i, make_obj);
    CHECK(xbox_thread_object_of_tid(0x10000000u) != 0);
    CHECK(xbox_thread_object_of_tid(0x10000000u + 299) == 0);
    /* An ended one makes room. */
    xbox_thread_object_ended(0x10000005u);
    CHECK(xbox_thread_object_get(0x20000000u, make_obj) != 0);
    CHECK(xbox_thread_object_of_tid(0x10000006u) != 0);
}

/* ---- the guest main thread mark ---- */

static volatile long s_main_seen[2];

static DWORD WINAPI main_mark_worker(LPVOID p)
{
    (void)p;
    s_main_seen[0] = xbox_gil_is_main();
    xbox_gil_mark_main();
    s_main_seen[1] = xbox_gil_is_main();
    return 0;
}

static void test_main_mark(void)
{
    HANDLE h = CreateThread(NULL, 0, main_mark_worker, NULL, 0, NULL);
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
    CHECK(s_main_seen[0] == 0);       /* before the mark */
    CHECK(s_main_seen[1] == 1);       /* the marked thread */
    CHECK(xbox_gil_is_main() == 0);   /* another thread */
}

int main(void)
{
    CHECK(guest_lock_enabled());
    test_suspend_resume();
    test_mutual_exclusion();
    test_fifo();
    test_dispatch();
    test_exit_while_raised();
    test_thread_table();
    test_thread_objects();
    test_deferred_start();
    test_main_mark();
    if (failures) {
        fprintf(stderr, "guest_sched: %d failure(s)\n", failures);
        return 1;
    }
    printf("guest_sched: all passed\n");
    return 0;
}
