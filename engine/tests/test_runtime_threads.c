/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/* The guest heap order of the threads that run guest code (the runtime's USB controller and timer DPC threads, and a
 * title's worker): each gets its TIB from the thread that creates it. So the creator's next heap address is the same
 * whether the new thread runs at once or late, and a thread that cannot start leaves no block or worker slot taken.
 * And a worker gives its stack back before it lets another guest thread run and before its thread object reads as
 * ended, so whoever comes next, or waited for the end, gets that stack however slowly the worker finishes.
 *
 * pthread_create below stands in front of the system's: it holds the new thread before its first instruction, lets it
 * run first, or fails; pthread_rwlock_wrlock (every lock of the heap and the thread tables) makes a finishing worker
 * slow. Each case is its own process, as both threads are made once per process.
 * Plain C; exit code 0 = pass. */
#include "kernel.h"
#include "xbox_memory_layout.h"
#include "usb/ohci.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* Provided by a generated title; the one guest function here is a worker's routine. */
typedef void (*recomp_func_t)(void);
enum { WORKER_VA = 0x30000 };
enum { WORKER_STAYS, WORKER_RETURNS, WORKER_TERMINATES };
enum { WORKER_STATUS = 0x1234, STACK_SIZE = 512 * 1024 };
static int s_worker = WORKER_STAYS;
static int s_wait_queued;                      /* the worker ends once another thread is queued for the guest lock */
static volatile int s_worker_runs;
static uint32_t s_worker_stack;                /* its lowest address */
extern uint64_t guest_lock_tickets(void);
static __thread int t_finishing;
static void terminate_thread(void);
/* Run by the creator (the first thread of a title, or no stack left) it returns; a worker stays and keeps its memory,
 * or ends in one of the two ways a title's does. */
static void worker_routine(void)
{
    if (!pthread_main_np()) {
        while (s_worker == WORKER_STAYS)
            pause();
        {
            uint64_t mine = guest_lock_tickets();
            s_worker_stack = g_esp + 12 + 16 - STACK_SIZE;     /* two arguments and a return address below the top */
            __atomic_store_n(&s_worker_runs, 1, __ATOMIC_RELEASE);
            while (s_wait_queued && guest_lock_tickets() == mine)
                usleep(1000);
        }
        t_finishing = 1;
        if (s_worker == WORKER_TERMINATES)
            terminate_thread();
        g_eax = WORKER_STATUS;
    }
    g_esp += 4;
}
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { return xbox_va == WORKER_VA ? worker_routine : NULL; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }
/* And by the title's input code: no pads here. */
int game_kit_pad_read(unsigned port, void *pad);
int game_kit_pad_read(unsigned port, void *pad) { (void)port; (void)pad; return 0; }
int game_kit_pad_present(unsigned port);
int game_kit_pad_present(unsigned port) { (void)port; return 0; }
void game_kit_pad_rumble(unsigned port, unsigned low, unsigned high);
void game_kit_pad_rumble(unsigned port, unsigned low, unsigned high) { (void)port; (void)low; (void)high; }
extern recomp_func_t recomp_lookup_kernel(uint32_t xbox_va);
extern ptrdiff_t g_xbox_mem_offset;

enum { SETTLE_US = 300 * 1000 };
enum { PASS_THROUGH, THREAD_LATE, THREAD_FIRST, CREATE_FAILS, MALLOC_FAILS };
static int s_mode = PASS_THROUGH;
static int s_created;

struct start { void *(*fn)(void *); void *arg; };

static void *late_start(void *p)
{
    struct start s = *(struct start *)p;
    free(p);
    usleep(SETTLE_US);
    return s.fn(s.arg);
}

int pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    int (*real)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *) =
        (int (*)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *))dlsym(RTLD_NEXT, "pthread_create");
    int rc;

    if (s_mode == PASS_THROUGH)
        return real(t, attr, fn, arg);
    s_created++;
    if (s_mode == CREATE_FAILS)
        return EAGAIN;
    if (s_mode == THREAD_LATE) {
        struct start *s = malloc(sizeof *s);
        s->fn = fn;
        s->arg = arg;
        return real(t, attr, late_start, s);
    }
    rc = real(t, attr, fn, arg);
    usleep(SETTLE_US);
    return rc;
}

/* The runtime's malloc, failing for small blocks (a lock made at its first use is larger, and never checked), and a count of its condition variables: each host object (event, thread) has some. */
void *malloc(size_t n)
{
    static void *(*real)(size_t);
    if (!real)
        real = (void *(*)(size_t))dlsym(RTLD_NEXT, "malloc");
    return s_mode == MALLOC_FAILS && n < sizeof(pthread_cond_t) ? NULL : real(n);
}

static int s_conds;

int pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a)
{
    s_conds++;
    return ((int (*)(pthread_cond_t *, const pthread_condattr_t *))dlsym(RTLD_NEXT, "pthread_cond_init"))(c, a);
}

int pthread_cond_destroy(pthread_cond_t *c)
{
    s_conds--;
    return ((int (*)(pthread_cond_t *))dlsym(RTLD_NEXT, "pthread_cond_destroy"))(c);
}

static int s_slow_finish;

int pthread_rwlock_wrlock(pthread_rwlock_t *l)
{
    static int (*real)(pthread_rwlock_t *);
    if (!real)
        real = (int (*)(pthread_rwlock_t *))dlsym(RTLD_NEXT, "pthread_rwlock_wrlock");
    if (t_finishing && s_slow_finish)
        usleep(SETTLE_US);
    return real(l);
}

/* An image of headers only, with a TLS directory (a thread has a TIB of its own only then) and four imports. */
enum { IMAGE_VA = 0x10000, TLS_VA = IMAGE_VA + 0x400, THUNK_VA = IMAGE_VA + 0x500, TIMER_VA = 0x20000,
       HANDLE_VA = 0x20100, OBJECT_VA = 0x20110 };
enum { I_SET_TIMER, I_CREATE_THREAD, I_REFERENCE, I_TERMINATE };

static uint8_t *mem(uint32_t va) { return (uint8_t *)((uintptr_t)va + g_xbox_mem_offset); }

static int boot(void)
{
    static uint32_t xbe[0x1000 / 4];
    xbe[0x104 / 4] = IMAGE_VA;
    xbe[0x108 / 4] = sizeof xbe;
    xbe[0x120 / 4] = IMAGE_VA + 0x200;
    xbe[0x12C / 4] = TLS_VA;
    xbe[0x158 / 4] = THUNK_VA ^ 0x5B6D40B6u;
    xbe[(TLS_VA - IMAGE_VA) / 4 + 4] = 16;                    /* zero-filled thread data */
    xbe[(THUNK_VA - IMAGE_VA) / 4] = 0x80000000u | 149;       /* KeSetTimer */
    xbe[(THUNK_VA - IMAGE_VA) / 4 + 1] = 0x80000000u | 255;   /* PsCreateSystemThreadEx */
    xbe[(THUNK_VA - IMAGE_VA) / 4 + 2] = 0x80000000u | 246;   /* ObReferenceObjectByHandle */
    xbe[(THUNK_VA - IMAGE_VA) / 4 + 3] = 0x80000000u | 258;   /* PsTerminateSystemThread */
    if (!xbox_MemoryLayoutInit(xbe, sizeof xbe))
        return 0;
    g_xbox_mem_offset = xbox_GetMemoryOffset();
    xbox_kernel_bridge_init();
    return 1;
}

static void start_usb(void)
{
    setenv("RECOMP_USB", "1", 1);
    xbox_OhciInit();
}

/* Calls import i with n stdcall arguments on this thread's guest stack. */
static void call(int i, int n, const uint32_t *args)
{
    recomp_func_t fn = recomp_lookup_kernel(*(uint32_t *)mem(THUNK_VA + 4u * (uint32_t)i));

    if (!fn)
        _exit(3);
    g_esp -= 0x100;
    *(uint32_t *)mem(g_esp) = 0xBEEF0001u;
    memcpy(mem(g_esp + 4), args, (size_t)n * 4);
    fn();
    g_esp += 0x100 - 4 - 4 * (uint32_t)n;      /* the callee popped its own */
}

/* KeSetTimer(Timer, DueTime = -1 hour, Dpc = NULL): the first timer set starts the timer thread. */
static void start_timer(void)
{
    uint64_t due = (uint64_t)-36000000000LL;
    uint32_t a[4] = { TIMER_VA, (uint32_t)due, (uint32_t)(due >> 32), 0 };
    call(I_SET_TIMER, 4, a);
}

/* PsCreateSystemThreadEx twice: the first call is the title itself and runs on this thread, the second is a worker. */
static void start_worker(void)
{
    uint32_t a[10] = { HANDLE_VA };
    a[9] = WORKER_VA;
    call(I_CREATE_THREAD, 10, a);
    call(I_CREATE_THREAD, 10, a);
}

static void terminate_thread(void)
{
    uint32_t a[1] = { WORKER_STATUS };
    call(I_TERMINATE, 1, a);
}

/* A worker that ends, and this thread waiting for it: queued for the guest lock the worker holds, or as
 * GetExitCodeThread does, reading the thread object's signal state until it is set. */
static void run_worker_to_its_end(int queued)
{
    uint32_t a[3] = { 0, 0, OBJECT_VA }, obj;
    int i;

    s_wait_queued = queued;
    start_worker();
    a[0] = *(uint32_t *)mem(HANDLE_VA);
    call(I_REFERENCE, 3, a);                    /* a released kernel call: the worker starts here */
    obj = *(uint32_t *)mem(OBJECT_VA);
    if (!obj)
        _exit(5);
    if (queued) {
        while (!__atomic_load_n(&s_worker_runs, __ATOMIC_ACQUIRE))
            usleep(1000);
        xbox_gil_enter();
        return;
    }
    for (i = 0; !__atomic_load_n((uint32_t *)mem(obj + 4), __ATOMIC_ACQUIRE); i++) {
        if (i > 10000)
            _exit(6);
        usleep(1000);
    }
    if (*(uint32_t *)mem(obj + 0x120) != WORKER_STATUS)
        _exit(7);
}

struct result { uint32_t next; int slot, created, conds; };

/* The heap address, and the worker slot, the creating thread gets next after `start` (NULL: nothing started). */
static struct result run_case(void (*start)(void), int mode, int heap_full)
{
    struct result r = { 0, -1, 0, 0 };
    int fd[2], status = -1;
    pid_t pid;

    if (pipe(fd) || (pid = fork()) < 0)
        return r;
    if (!pid) {
        uint32_t big = 0;
        if (!boot())
            _exit(2);
        if (heap_full)
            big = xbox_HeapAlloc(XBOX_HEAP_TOP - XBOX_HEAP_BASE, 16);
        s_mode = mode;
        s_conds = 0;
        if (start)
            start();
        s_mode = PASS_THROUGH;
        r.conds = s_conds;
        if (big)
            xbox_HeapFree(big);
        r.next = xbox_HeapAlloc(16, 16);        /* small: a block given back is found again */
        r.slot = xbox_worker_stack_alloc();
        r.created = s_created;
        _exit(write(fd[1], &r, sizeof r) == (ssize_t)sizeof r && (!heap_full || big) ? 0 : 4);
    }
    close(fd[1]);
    if (read(fd[0], &r, sizeof r) != (ssize_t)sizeof r)
        r.next = 0;
    close(fd[0]);
    waitpid(pid, &status, 0);
    if (status)
        r.next = 0;
    return r;
}

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

static void test_thread(const char *name, void (*start)(void))
{
    struct result none  = run_case(NULL, PASS_THROUGH, 0);
    struct result late  = run_case(start, THREAD_LATE, 0);
    struct result first = run_case(start, THREAD_FIRST, 0);
    struct result fails = run_case(start, CREATE_FAILS, 0);
    struct result full  = run_case(start, THREAD_FIRST, 1);

    printf("%s: next heap address %08X without it, %08X thread late, %08X thread first, %08X not created, "
           "%08X heap full\n", name, none.next, late.next, first.next, fails.next, full.next);
    CHECK(none.next && late.next && first.next && fails.next && full.next);
    CHECK(late.created == 1 && first.created == 1 && fails.created == 1);
    CHECK(late.next == first.next && late.slot == first.slot);
    CHECK(late.next > none.next);                                      /* the thread's block came before it */
    CHECK(fails.next == none.next && fails.slot == none.slot);         /* given back */
    CHECK(full.created == 0 && full.next == none.next && full.slot == none.slot);    /* no TIB: no thread */
}

/* A stack-sized block taken right after the wait for a worker's end: is it the worker's stack? */
static void test_worker_end(const char *name, int how, int queued, int slow)
{
    uint32_t va[2] = { 0, 0 };
    int fd[2], status = -1;
    pid_t pid;

    if (pipe(fd) || (pid = fork()) < 0) {
        CHECK(!"no child process");
        return;
    }
    if (!pid) {
        if (!boot())
            _exit(2);
        s_worker = how;
        s_slow_finish = slow;
        run_worker_to_its_end(queued);
        va[0] = xbox_HeapAlloc(STACK_SIZE, 4096);
        va[1] = s_worker_stack;
        _exit(write(fd[1], va, sizeof va) == (ssize_t)sizeof va ? 0 : 4);
    }
    close(fd[1]);
    if (read(fd[0], va, sizeof va) != (ssize_t)sizeof va)
        va[0] = 0;
    close(fd[0]);
    waitpid(pid, &status, 0);
    printf("worker that %s, %s%s: its stack %08X, next stack-sized block %08X\n", name,
           queued ? "next thread queued" : "its end awaited", slow ? ", worker slow" : "", va[1], va[0]);
    CHECK(!status && va[1] && va[0] == va[1]);
}

/* Nothing of a thread that could not be made stays: the USB controller's wake event, a worker's stack. */
static void test_failures(void)
{
    struct result none = run_case(NULL, PASS_THROUGH, 0);
    struct result usb  = run_case(start_usb, CREATE_FAILS, 0);
    struct result full = run_case(start_usb, PASS_THROUGH, 1);
    struct result wrk  = run_case(start_worker, MALLOC_FAILS, 0);

    printf("host objects left by the USB controller: %d not created, %d heap full; next heap address %08X, "
           "%08X after a worker without host memory\n", usb.conds, full.conds, none.next, wrk.next);
    CHECK(usb.next && full.next && usb.conds == 0 && full.conds == 0);
    CHECK(wrk.next && wrk.next == none.next && wrk.created == 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    test_thread("USB controller thread", start_usb);
    test_thread("timer DPC thread", start_timer);
    test_thread("worker thread", start_worker);
    test_failures();
    for (int i = 0; i < 4; i++) {
        test_worker_end("returns", WORKER_RETURNS, i & 1, i >> 1);
        test_worker_end("calls PsTerminateSystemThread", WORKER_TERMINATES, i & 1, i >> 1);
    }
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("runtime_threads: all checks passed\n");
    return 0;
}
