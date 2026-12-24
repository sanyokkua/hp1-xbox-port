/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/* Unit tests for win32_compat.c: waitable timers (types, due times, period, cancel), the handle registry, PulseEvent and the event
 * waiter count, delete on close, InterlockedOr/And and GetThreadId.
 * Plain C; exit code 0 = pass. */
#include "win32_compat.h"

#include <errno.h>
#include <stdatomic.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <mach/mach.h>

extern int w32_event_waiters(HANDLE h);   /* kernel_bridge.c declares it the same way */
extern unsigned w32_event_wakes(HANDLE h);
extern void w32_event_last_set(int *waiters, unsigned *wakes);

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

/* An invalid handle fails with ERROR_INVALID_HANDLE. */
static int rejects(HANDLE h)
{
    SetLastError(0);
    return !SetEvent(h) && GetLastError() == ERROR_INVALID_HANDLE;
}

static void test_registry(void)
{
    int on_stack = 0;
    CHECK(rejects(NULL));
    CHECK(rejects(INVALID_HANDLE_VALUE));
    CHECK(rejects((HANDLE)(uintptr_t)1));          /* the tombstone value */
    CHECK(rejects((HANDLE)(uintptr_t)0x00123450)); /* a guest-VA-like value */
    CHECK(rejects((HANDLE)&on_stack));

    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    CHECK(ev != NULL);
    CHECK(SetEvent(ev));
    CHECK(WaitForSingleObject(ev, 0) == WAIT_OBJECT_0);

    /* Wrong kind is an invalid handle too. */
    SetLastError(0);
    CHECK(!ReleaseSemaphore(ev, 1, NULL) && GetLastError() == ERROR_INVALID_HANDLE);
    CHECK(GetThreadId(ev) == 0);

    /* A duplicate keeps the object alive across one close. */
    HANDLE dup = NULL;
    CHECK(DuplicateHandle(GetCurrentProcess(), ev, GetCurrentProcess(), &dup, 0, FALSE, 0));
    CHECK(CloseHandle(ev));
    CHECK(SetEvent(dup));
    CHECK(CloseHandle(dup));

    /* Closed: nothing resolves, a second close fails, a wait fails. */
    CHECK(rejects(ev));
    SetLastError(0);
    CHECK(!CloseHandle(ev) && GetLastError() == ERROR_INVALID_HANDLE);
    CHECK(WaitForSingleObject(ev, 0) == WAIT_FAILED);
    {
        HANDLE two[2] = { CreateEventA(NULL, TRUE, TRUE, NULL), (HANDLE)(uintptr_t)0x00123450 };
        CHECK(WaitForMultipleObjects(2, two, FALSE, 0) == WAIT_FAILED);
        CloseHandle(two[0]);
    }

    /* Churn well past the table size with live entries around: removed slots
     * (tombstones) must be reused and probing must still find every entry. */
    enum { LIVE = 1000, ROUNDS = 300000 };
    static HANDLE live[LIVE];
    for (int i = 0; i < LIVE; i++) live[i] = CreateSemaphoreA(NULL, 0, 10, NULL);
    for (int r = 0; r < ROUNDS; r++) {
        int i = (int)(((unsigned)r * 7919u) % LIVE);
        CHECK(CloseHandle(live[i]));
        live[i] = CreateSemaphoreA(NULL, 0, 10, NULL);
        if (!ReleaseSemaphore(live[i], 1, NULL)) { CHECK(!"new handle resolves"); break; }
    }
    for (int i = 0; i < LIVE; i++) {
        LONG prev = -1;
        CHECK(ReleaseSemaphore(live[i], 1, &prev));
        CHECK(CloseHandle(live[i]));
    }
}

/* A handle held through w32_handle_get_fd outlives a close: the fd stays open
 * for the holder, while the handle itself stops resolving. */
static void test_held_fd(void)
{
    char path[] = "/tmp/w32testXXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    HANDLE h = w32_open_handle(fd, path);
    void *ref = NULL;
    CHECK(w32_handle_get_fd(h, &ref) == fd && ref != NULL);
    CHECK(CloseHandle(h));
    CHECK(w32_handle_fd(h) == -1);
    CHECK(fcntl(fd, F_GETFD) != -1);    /* still open for the holder */
    w32_handle_put(ref);
    CHECK(fcntl(fd, F_GETFD) == -1);    /* closed at the last release */
    unlink(path);
}

static void test_delete_on_close(void)
{
    char path[] = "/tmp/w32testXXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    HANDLE h = w32_open_handle(fd, path);
    w32_handle_set_delete_on_close(h, 1);
    CHECK(access(path, F_OK) == 0);
    CHECK(CloseHandle(h));
    CHECK(access(path, F_OK) == -1 && errno == ENOENT);

    /* Set and then cleared: the file stays. */
    char keep[] = "/tmp/w32testXXXXXX";
    fd = mkstemp(keep);
    h = w32_open_handle(fd, keep);
    w32_handle_set_delete_on_close(h, 1);
    w32_handle_set_delete_on_close(h, 0);
    CHECK(CloseHandle(h));
    CHECK(access(keep, F_OK) == 0);
    unlink(keep);

    /* A bad handle is ignored. */
    w32_handle_set_delete_on_close((HANDLE)(uintptr_t)0x00123450, 1);
}

static HANDLE        s_ev;
static volatile LONG s_woken;

static DWORD WINAPI waiter(LPVOID arg)
{
    (void)arg;
    if (WaitForSingleObject(s_ev, 3000) == WAIT_OBJECT_0)
        InterlockedIncrement(&s_woken);
    return 0;
}

/* Poll until the event has n blocked waiters (or 2 s pass). */
static int wait_waiters(HANDLE ev, int n)
{
    for (int i = 0; i < 2000; i++) {
        if (w32_event_waiters(ev) == n) return 1;
        Sleep(1);
    }
    return 0;
}

static void start_waiters(HANDLE *th, int n)
{
    for (int i = 0; i < n; i++) th[i] = CreateThread(NULL, 0, waiter, NULL, 0, NULL);
}

static void join_waiters(HANDLE *th, int n)
{
    for (int i = 0; i < n; i++) {
        CHECK(WaitForSingleObject(th[i], 5000) == WAIT_OBJECT_0);
        CloseHandle(th[i]);
    }
}

static void test_pulse(void)
{
    HANDLE th[3];

    /* No waiter: nothing happens and the event stays unsignaled. */
    s_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    CHECK(w32_event_waiters(s_ev) == 0);
    CHECK(PulseEvent(s_ev));
    CHECK(WaitForSingleObject(s_ev, 0) == WAIT_TIMEOUT);
    CHECK(w32_event_waiters(s_ev) == 0);       /* a poll does not count */

    /* Auto-reset: one of three waiters wakes. */
    s_woken = 0;
    start_waiters(th, 3);
    CHECK(wait_waiters(s_ev, 3));
    CHECK(PulseEvent(s_ev));
    CHECK(wait_waiters(s_ev, 2));
    Sleep(200);
    CHECK(InterlockedCompareExchange(&s_woken, 0, 0) == 1);
    CHECK(w32_event_waiters(s_ev) == 2);
    CHECK(WaitForSingleObject(s_ev, 0) == WAIT_TIMEOUT);
    SetEvent(s_ev);                             /* release the other two, one each */
    CHECK(wait_waiters(s_ev, 1));
    SetEvent(s_ev);
    join_waiters(th, 3);
    CHECK(InterlockedCompareExchange(&s_woken, 0, 0) == 3);
    CHECK(w32_event_waiters(s_ev) == 0);
    CloseHandle(s_ev);

    /* Manual-reset: all current waiters wake, the event ends unsignaled. */
    s_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    s_woken = 0;
    start_waiters(th, 3);
    CHECK(wait_waiters(s_ev, 3));
    CHECK(PulseEvent(s_ev));
    join_waiters(th, 3);
    CHECK(InterlockedCompareExchange(&s_woken, 0, 0) == 3);
    CHECK(w32_event_waiters(s_ev) == 0);
    CHECK(WaitForSingleObject(s_ev, 0) == WAIT_TIMEOUT);

    /* A signaled event that is pulsed with no waiter ends unsignaled. */
    SetEvent(s_ev);
    CHECK(PulseEvent(s_ev));
    CHECK(WaitForSingleObject(s_ev, 0) == WAIT_TIMEOUT);
    CloseHandle(s_ev);

    CHECK(w32_event_waiters((HANDLE)(uintptr_t)0x00123450) == 0);
}

/* A waiter that waits again at once (HP1's loader and game thread): the count of waiters reads 1 before and after
 * the set, the count of satisfied waits moves. NtSetEvent's hand-off watches the latter. */
static volatile LONG s_rewait_stop;
static DWORD WINAPI rewaiter(LPVOID p)
{
    (void)p;
    while (!InterlockedCompareExchange(&s_rewait_stop, 0, 0))
        if (WaitForSingleObject(s_ev, 3000) == WAIT_OBJECT_0)
            InterlockedIncrement(&s_woken);
    return 0;
}

static void test_wakes(void)
{
    HANDLE th;
    unsigned before;

    s_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    CHECK(w32_event_wakes(s_ev) == 0);
    CHECK(WaitForSingleObject(s_ev, 0) == WAIT_TIMEOUT);
    CHECK(w32_event_wakes(s_ev) == 0);          /* a poll that fails is no wake */
    SetEvent(s_ev);
    CHECK(WaitForSingleObject(s_ev, 0) == WAIT_OBJECT_0);
    CHECK(w32_event_wakes(s_ev) == 0);          /* a poll that takes the signal is none: it was not a waiter */
    SetEvent(s_ev);
    CHECK(WaitForSingleObject(s_ev, 100) == WAIT_OBJECT_0);
    CHECK(w32_event_wakes(s_ev) == 0);          /* nor a wait that found the event set (it came after the set) */

    s_woken = 0;
    s_rewait_stop = 0;
    th = CreateThread(NULL, 0, rewaiter, NULL, 0, NULL);
    CHECK(wait_waiters(s_ev, 1));
    before = w32_event_wakes(s_ev);
    SetEvent(s_ev);
    {
        int w; unsigned k;
        w32_event_last_set(&w, &k);
        CHECK(w == 1 && k == before);           /* what the set found, under the lock */
    }
    for (int i = 0; i < 2000 && InterlockedCompareExchange(&s_woken, 0, 0) == 0; i++)
        Sleep(1);
    CHECK(wait_waiters(s_ev, 1));               /* back in its wait: the waiter count alone says nothing happened */
    CHECK(w32_event_wakes(s_ev) == before + 1);
    InterlockedExchange(&s_rewait_stop, 1);
    SetEvent(s_ev);
    CHECK(WaitForSingleObject(th, 5000) == WAIT_OBJECT_0);
    CloseHandle(th);
    CloseHandle(s_ev);
    CHECK(w32_event_wakes((HANDLE)(uintptr_t)0x00123450) == 0);

    /* The set's own waiter is blocked; a zero-time poll right after the set takes the signal first (most rounds):
     * the count must stay, as the waiter the set found is still blocked (review 2026-12-21: the poll ended the
     * hand-off). When the waiter wins, it moves by one. */
    {
        int poll_won = 0, waiter_won = 0;
        s_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
        s_woken = 0;
        s_rewait_stop = 0;
        th = CreateThread(NULL, 0, rewaiter, NULL, 0, NULL);
        for (int round = 0; round < 200; round++) {
            CHECK(wait_waiters(s_ev, 1));
            LONG woken0 = InterlockedCompareExchange(&s_woken, 0, 0);
            before = w32_event_wakes(s_ev);
            SetEvent(s_ev);
            if (WaitForSingleObject(s_ev, 0) == WAIT_OBJECT_0) {
                poll_won++;
                Sleep(1);
                CHECK(w32_event_wakes(s_ev) == before);                    /* the waiter did not leave */
                CHECK(InterlockedCompareExchange(&s_woken, 0, 0) == woken0);
            } else {
                waiter_won++;
                for (int i = 0; i < 2000 && InterlockedCompareExchange(&s_woken, 0, 0) == woken0; i++)
                    Sleep(1);
                CHECK(w32_event_wakes(s_ev) == before + 1);
            }
        }
        /* how often each side won is the scheduler's choice: printed, not checked */
        printf("  wakes: the poll won %d of 200 rounds, the waiter %d\n", poll_won, waiter_won);
        InterlockedExchange(&s_rewait_stop, 1);
        SetEvent(s_ev);
        CHECK(WaitForSingleObject(th, 5000) == WAIT_OBJECT_0);
        CloseHandle(th);
        CloseHandle(s_ev);
    }

    /* A set of an event already set releases nobody new: it merged. */
    s_ev = CreateEventA(NULL, FALSE, TRUE, NULL);
    SetEvent(s_ev);
    {
        int w; unsigned k;
        w32_event_last_set(&w, &k);
        CHECK(w == 0);
    }
    CloseHandle(s_ev);
}

static void test_interlocked(void)
{
    volatile LONG v = 0x0F;
    CHECK(InterlockedOr(&v, 0xF0) == 0x0F);
    CHECK(v == 0xFF);
    CHECK(InterlockedAnd(&v, 0x3C) == 0xFF);
    CHECK(v == 0x3C);
    v = -1;
    CHECK(InterlockedAnd(&v, 0x7FFFFFFF) == -1);
    CHECK(v == 0x7FFFFFFF);
}

static volatile LONG s_self_id, s_self_tid;

static DWORD WINAPI self_id(LPVOID arg)
{
    HANDLE go = (HANDLE)arg;
    WaitForSingleObject(go, 3000);           /* after the creator closed our handle */
    InterlockedExchange(&s_self_id, (LONG)GetThreadId(GetCurrentThread()));
    InterlockedExchange(&s_self_tid, (LONG)GetCurrentThreadId());
    return 0;
}

static void test_thread_id(void)
{
    CHECK(GetThreadId(GetCurrentThread()) == GetCurrentThreadId());
    CHECK(GetThreadId((HANDLE)(uintptr_t)0x00123450) == 0);
    CHECK(GetThreadId(NULL) == 0);

    HANDLE go = CreateEventA(NULL, TRUE, FALSE, NULL);
    DWORD id = 0;
    HANDLE th = CreateThread(NULL, 0, self_id, go, 0, &id);
    CHECK(th != NULL && id != 0);
    CHECK(GetThreadId(th) == id);
    CHECK(CloseHandle(th));
    CHECK(GetThreadId(th) == 0);              /* closed */
    SetEvent(go);
    for (int i = 0; i < 2000 && !InterlockedCompareExchange(&s_self_tid, 0, 0); i++) Sleep(1);
    CHECK((DWORD)InterlockedCompareExchange(&s_self_tid, 0, 0) == id);
    CHECK((DWORD)InterlockedCompareExchange(&s_self_id, 0, 0) == id);
    CloseHandle(go);
}

/* MEM_COMMIT inside a reservation at a 4 KB page that is not a host page
 * boundary (Apple Silicon pages are 16 KB). Win32 commits the pages that
 * hold the range; FlatOut's first heap above RAM committed 0x74001000 and
 * every such commit failed. */
static void test_commit_small_page(void)
{
    uint8_t *base = VirtualAlloc(NULL, 0x40000, MEM_RESERVE, PAGE_NOACCESS);
    uint8_t *p;
    CHECK(base != NULL);
    p = VirtualAlloc(base + 0x1000, 0x1000, MEM_COMMIT, PAGE_READWRITE);
    CHECK(p == base + 0x1000);
    if (p) {
        p[0] = 0x5A;
        p[0xFFF] = 0xA5;
        CHECK(p[0] == 0x5A && p[0xFFF] == 0xA5);
    }
    /* A range across a host page boundary. */
    p = VirtualAlloc(base + 0x3000, 0x2000, MEM_COMMIT, PAGE_READWRITE);
    CHECK(p == base + 0x3000);
    if (p) {
        p[0] = 1;
        p[0x1FFF] = 2;
        CHECK(p[0] == 1 && p[0x1FFF] == 2);
    }
    VirtualFree(base, 0, MEM_RELEASE);
}

/* Two games started in the same instant (four test runs at once, 2026-12-19) each named their first mapping
 * "/xbox_map_1": the loser's CreateFileMapping failed and the game stopped with "Failed to initialise the Xbox memory
 * layout". A name another process holds must never make a mapping fail. */
static void test_filemap_names_shared_by_processes(void)
{
    char name[64];
    int held[8], i, ok = 1;
    for (i = 0; i < 8; i++) {   /* what another process holds while it builds its layout */
        snprintf(name, sizeof name, "/xbox_map_%d", i + 1);
        held[i] = shm_open(name, O_CREAT | O_RDWR, 0600);
    }
    for (i = 0; i < 8; i++) {
        HANDLE m = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 0x10000, NULL);
        if (!m) ok = 0; else CloseHandle(m);
    }
    CHECK(ok);
    for (i = 0; i < 8; i++) {
        snprintf(name, sizeof name, "/xbox_map_%d", i + 1);
        if (held[i] >= 0) { close(held[i]); shm_unlink(name); }
    }
    /* Many processes at once, each making many mappings. */
    pid_t kids[6];
    for (i = 0; i < 6; i++) {
        kids[i] = fork();
        if (kids[i] == 0) {
            int bad = 0;
            for (int k = 0; k < 40; k++) {
                HANDLE m = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 0x10000, NULL);
                if (!m) bad = 1;   /* kept open: the names stay taken while the others run */
            }
            _exit(bad);
        }
    }
    for (i = 0; i < 6; i++) {
        int st = 1;
        if (kids[i] > 0) waitpid(kids[i], &st, 0);
        CHECK(kids[i] > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
}

/* GlobalMemoryStatusEx (MmQueryStatistics) keeps no host-port send right per call: mach_host_self() adds a user
 * reference every time, and the counter of a name is finite (audit 2026-12-20). */
/* The host port's send-right count, or 0 when it cannot be read (the test then fails rather than compare zeros). */
static unsigned host_port_refs(void)
{
    mach_port_t host = mach_host_self();
    mach_port_urefs_t refs = 0;
    kern_return_t kr = mach_port_get_refs(mach_task_self(), host, MACH_PORT_RIGHT_SEND, &refs);
    mach_port_deallocate(mach_task_self(), host);
    return kr == KERN_SUCCESS ? (unsigned)refs : 0;
}

static void test_memory_status_keeps_no_port_reference(void)
{
    MEMORYSTATUSEX ms;
    unsigned before, after;
    int i, ok = 1;
    GlobalMemoryStatusEx(&ms);
    before = host_port_refs();
    for (i = 0; i < 200; i++)
        ok &= GlobalMemoryStatusEx(&ms) != 0;
    after = host_port_refs();
    CHECK(ok && ms.ullTotalPhys > 0);
    CHECK(before > 0 && after > 0);          /* the count was read at all */
    CHECK(after <= before + 1);
}

/* Waitable timers, as NtCreateTimer / NtSetTimerEx / NtCancelTimer use them (NT semantics): a notification
 * (manual-reset) timer stays signalled until it is set again; a synchronization (auto-reset) timer is reset by the
 * wait it satisfies. Due time in 100 ns units, negative = relative, positive = absolute FILETIME; period in ms. A
 * periodic timer's deadlines are due + k * period (no drift), and periods missed while nobody waited give one
 * signal, not one per period. Setting replaces the old due time and resets the signal; cancelling disarms and
 * keeps the signal state. */
extern BOOL w32_waitable_timer_set(HANDLE h, const LARGE_INTEGER *dueTime, LONG period, int *prevSignaled);
extern BOOL w32_waitable_timer_cancel(HANDLE h, int *prevSignaled);
extern BOOL w32_waitable_timer_query(HANDLE h, int *signaled, LONGLONG *remaining100ns);
/* Test hook: called with no lock held each time a wait on a timer wakes from its sleep, before it re-tests. */
extern void (*w32_test_timer_wake_hook)(void);
extern int w32_test_object_exists(HANDLE h);
/* Due time in NT form (negative relative, positive absolute against system_time(), both in 100 ns). */
extern BOOL w32_waitable_timer_set_ex(HANDLE h, LONGLONG due100ns, LONGLONG (*system_time)(void), LONG period,
                                      int *prevSignaled);

static LONGLONG now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (LONGLONG)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static LARGE_INTEGER rel_ms(LONGLONG ms)
{
    LARGE_INTEGER li;
    li.QuadPart = -ms * 10000;
    return li;
}

static int timer_signaled(HANDLE h)
{
    int s = -1;
    LONGLONG rem = 0;
    return w32_waitable_timer_query(h, &s, &rem) ? s : -1;
}

static LONGLONG timer_remaining_ms(HANDLE h)
{
    int s = 0;
    LONGLONG rem = -1;
    return w32_waitable_timer_query(h, &s, &rem) ? rem / 10000 : -1;
}

/* Timing checks: lower bounds (a timer never fires early) are strict; upper bounds are loose, so a loaded machine
 * does not fail them. "Not yet due" and "cancelled before due" use due times of 300 ms or more. */
static void test_timer_types(void)
{
    HANDLE n = CreateWaitableTimerW(NULL, TRUE, NULL);    /* notification */
    HANDLE s = CreateWaitableTimerW(NULL, FALSE, NULL);   /* synchronization */
    LARGE_INTEGER d = rel_ms(300);
    CHECK(n && s);
    CHECK(WaitForSingleObject(n, 0) == WAIT_TIMEOUT);     /* created unsignalled */
    CHECK(SetWaitableTimer(n, &d, 0, NULL, NULL, FALSE));
    CHECK(SetWaitableTimer(s, &d, 0, NULL, NULL, FALSE));
    CHECK(WaitForSingleObject(n, 0) == WAIT_TIMEOUT);     /* not yet due */
    CHECK(WaitForSingleObject(n, 2000) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(n, 0) == WAIT_OBJECT_0);    /* stays signalled */
    CHECK(WaitForSingleObject(n, 0) == WAIT_OBJECT_0);
    CHECK(timer_signaled(n) == 1);
    CHECK(WaitForSingleObject(s, 2000) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(s, 0) == WAIT_TIMEOUT);     /* the wait reset it */
    CHECK(timer_signaled(s) == 0);
    CHECK(WaitForSingleObject(s, 50) == WAIT_TIMEOUT);    /* one-shot: no second signal */
    /* re-set resets a notification timer's signal */
    d = rel_ms(2000);
    CHECK(SetWaitableTimer(n, &d, 0, NULL, NULL, FALSE));
    CHECK(WaitForSingleObject(n, 0) == WAIT_TIMEOUT);
    CloseHandle(n);
    CloseHandle(s);
}

static void test_timer_due_times(void)
{
    HANDLE h = CreateWaitableTimerW(NULL, FALSE, NULL);
    LARGE_INTEGER d = rel_ms(300);
    FILETIME ft;
    LONGLONG t0 = now_ms(), rem;
    CHECK(SetWaitableTimer(h, &d, 0, NULL, NULL, FALSE));
    rem = timer_remaining_ms(h);
    CHECK(rem > 0 && rem <= 300);
    CHECK(WaitForSingleObject(h, 2000) == WAIT_OBJECT_0);
    CHECK(now_ms() - t0 >= 299);
    /* absolute: now + 300 ms as a FILETIME */
    GetSystemTimeAsFileTime(&ft);
    d.QuadPart = (LONGLONG)(((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime) + 300 * 10000;
    t0 = now_ms();
    CHECK(SetWaitableTimer(h, &d, 0, NULL, NULL, FALSE));
    rem = timer_remaining_ms(h);
    CHECK(rem > 0 && rem <= 300);
    CHECK(WaitForSingleObject(h, 2000) == WAIT_OBJECT_0);
    CHECK(now_ms() - t0 >= 299);
    /* due times at the ends of the range neither wrap nor fire */
    d.QuadPart = INT64_MIN + 1;
    CHECK(SetWaitableTimer(h, &d, 0, NULL, NULL, FALSE));
    CHECK(WaitForSingleObject(h, 0) == WAIT_TIMEOUT);
    d.QuadPart = INT64_MAX;
    CHECK(SetWaitableTimer(h, &d, 0, NULL, NULL, FALSE));
    CHECK(WaitForSingleObject(h, 20) == WAIT_TIMEOUT);
    d.QuadPart = 1;                                        /* 1601: long past, fires at once */
    CHECK(SetWaitableTimer(h, &d, 0, NULL, NULL, FALSE));
    CHECK(WaitForSingleObject(h, 0) == WAIT_OBJECT_0);
    /* an absolute time in the past fires at once */
    d.QuadPart = (LONGLONG)(((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 10000000;
    CHECK(SetWaitableTimer(h, &d, 0, NULL, NULL, FALSE));
    CHECK(WaitForSingleObject(h, 0) == WAIT_OBJECT_0);
    CloseHandle(h);
}

/* Ten periods of 20 ms: no wake comes before due + k * period, and the period keeps the timer firing. */
static void test_timer_period(void)
{
    HANDLE h = CreateWaitableTimerW(NULL, FALSE, NULL);
    LARGE_INTEGER d = rel_ms(20);
    LONGLONG t0 = now_ms(), t = 0;
    int k, ok = 1;
    CHECK(SetWaitableTimer(h, &d, 20, NULL, NULL, FALSE));
    for (k = 0; k < 10; k++) {
        if (WaitForSingleObject(h, 1000) != WAIT_OBJECT_0) { ok = 0; break; }
        t = now_ms() - t0;
        if (t < 20 + 20 * k - 1) ok = 0;                 /* never early */
        usleep(3000);                                     /* a little work between waits */
    }
    CHECK(ok);
    CHECK(t >= 199 && t < 199 + 300);
    CHECK(CancelWaitableTimer(h));
    WaitForSingleObject(h, 0);                            /* a tick latched before the cancel stays: take it */
    CHECK(WaitForSingleObject(h, 60) == WAIT_TIMEOUT);    /* cancel stops the period */
    CloseHandle(h);
}

/* The next due time, as ms from t0, read so that no pause falls between the clock and the query (-1 if not). */
static LONGLONG next_due_ms(HANDLE h, LONGLONG t0)
{
    int i;
    for (i = 0; i < 20; i++) {
        LONGLONG a = now_ms(), rem = timer_remaining_ms(h), b = now_ms();
        if (rem >= 0 && b - a <= 1)
            return a - t0 + rem;
    }
    return -1;
}

/* Nobody waits for five periods: one signal, then the next deadline is in the future and on the period grid of the
 * first due time (deadlines counted from the late wake would be 20 ms off it). */
static void test_timer_missed_periods(void)
{
    HANDLE h = CreateWaitableTimerW(NULL, FALSE, NULL);
    HANDLE n = CreateWaitableTimerW(NULL, TRUE, NULL);
    LARGE_INTEGER d = rel_ms(100);
    LONGLONG t0 = now_ms(), rem, next;
    CHECK(SetWaitableTimer(h, &d, 100, NULL, NULL, FALSE));
    CHECK(SetWaitableTimer(n, &d, 100, NULL, NULL, FALSE));
    usleep(520000);
    CHECK(timer_signaled(h) == 1);                         /* a query does not consume it */
    CHECK(WaitForSingleObject(h, 0) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(h, 0) == WAIT_TIMEOUT);      /* only one signal for the missed periods */
    rem = timer_remaining_ms(h);
    CHECK(rem >= 0 && rem <= 100);
    next = next_due_ms(h, t0);
    CHECK(next > 0 && (next % 100 <= 3 || next % 100 >= 97));
    CHECK(WaitForSingleObject(h, 1000) == WAIT_OBJECT_0);  /* and it keeps going */
    /* a periodic notification timer stays signalled */
    CHECK(WaitForSingleObject(n, 0) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(n, 0) == WAIT_OBJECT_0);
    CloseHandle(h);
    CloseHandle(n);
}

static void test_timer_set_cancel_state(void)
{
    HANDLE h = CreateWaitableTimerW(NULL, TRUE, NULL);
    LARGE_INTEGER d = rel_ms(5);
    int prev = -1;
    CHECK(w32_waitable_timer_set(h, &d, 0, &prev));
    CHECK(prev == 0);
    CHECK(WaitForSingleObject(h, 1000) == WAIT_OBJECT_0);
    /* cancel keeps the signal and reports it */
    prev = -1;
    CHECK(w32_waitable_timer_cancel(h, &prev));
    CHECK(prev == 1);
    CHECK(WaitForSingleObject(h, 0) == WAIT_OBJECT_0);
    /* set reports the old state, then resets it */
    d = rel_ms(2000);
    prev = -1;
    CHECK(w32_waitable_timer_set(h, &d, 0, &prev));
    CHECK(prev == 1);
    CHECK(timer_signaled(h) == 0);
    /* set while armed replaces the due time: 2 s becomes 20 ms */
    d = rel_ms(20);
    CHECK(w32_waitable_timer_set(h, &d, 0, NULL));
    CHECK(WaitForSingleObject(h, 1000) == WAIT_OBJECT_0);
    /* and the other way: 20 ms becomes 2 s */
    CHECK(w32_waitable_timer_set(h, &d, 0, NULL));
    d = rel_ms(2000);
    CHECK(w32_waitable_timer_set(h, &d, 0, NULL));
    CHECK(WaitForSingleObject(h, 100) == WAIT_TIMEOUT);
    /* cancel before the due time: it never fires */
    d = rel_ms(300);
    CHECK(w32_waitable_timer_set(h, &d, 0, NULL));
    prev = -1;
    CHECK(w32_waitable_timer_cancel(h, &prev));
    CHECK(prev == 0);
    CHECK(WaitForSingleObject(h, 400) == WAIT_TIMEOUT);
    /* not a timer */
    {
        HANDLE e = CreateEventW(NULL, TRUE, FALSE, NULL);
        CHECK(!w32_waitable_timer_set(e, &d, 0, NULL));
        CHECK(!w32_waitable_timer_cancel(e, NULL));
        CloseHandle(e);
    }
    CloseHandle(h);
}

/* A thread blocked on a periodic synchronization timer wakes once per period at most (the guest tick-thread
 * pattern): ~20 wakes in 205 ms at 100 Hz, never more. */
static HANDLE     s_tick_timer;
static atomic_int s_ticks, s_tick_stop;
static DWORD WINAPI ticker(LPVOID p)
{
    (void)p;
    while (!atomic_load(&s_tick_stop))
        if (WaitForSingleObject(s_tick_timer, 200) == WAIT_OBJECT_0)
            atomic_fetch_add(&s_ticks, 1);
    return 0;
}

static void test_timer_tick_thread(void)
{
    LARGE_INTEGER d = rel_ms(10);
    HANDLE th;
    LONG n;
    s_tick_timer = CreateWaitableTimerW(NULL, FALSE, NULL);
    atomic_store(&s_ticks, 0);
    atomic_store(&s_tick_stop, 0);
    CHECK(SetWaitableTimer(s_tick_timer, &d, 10, NULL, NULL, FALSE));
    th = CreateThread(NULL, 0, ticker, NULL, 0, NULL);
    usleep(205000);
    n = atomic_load(&s_ticks);
    atomic_store(&s_tick_stop, 1);
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    CloseHandle(s_tick_timer);
    CHECK(n >= 10 && n <= 21);
}

/* A set that comes after the old due time passed, but before the waiters blocked on that due time have re-tested:
 * the expiration belongs to the old arming, so it releases them (NT): one waiter per expiration for a synchronization
 * timer, every waiter blocked then for a notification timer. PreviousState reports it. The hook holds each waiter
 * woken at or after the hold time outside the lock until the test lets go, which forces that order; an earlier wake
 * (spurious, or the broadcast of the first set) passes through. */
#define REARM_MAX 2
static HANDLE     s_rearm_timer;
static atomic_int s_rearm_ready, s_rearm_held, s_rearm_go, s_rearm_result[REARM_MAX];
static _Atomic LONGLONG s_rearm_hold_from;               /* now_ms() from which wakes are held; 0 = none */

static void rearm_hook(void)
{
    LONGLONG from = atomic_load(&s_rearm_hold_from);
    if (!from || now_ms() < from || atomic_load(&s_rearm_go))
        return;
    atomic_fetch_add(&s_rearm_held, 1);
    while (!atomic_load(&s_rearm_go))
        usleep(1000);
}

static DWORD WINAPI rearm_waiter(LPVOID p)
{
    int i = (int)(intptr_t)p;
    atomic_fetch_add(&s_rearm_ready, 1);
    atomic_store(&s_rearm_result[i], (int)WaitForSingleObject(s_rearm_timer, 3000));
    return 0;
}

static int wait_until(atomic_int *v, int n)
{
    int i;
    for (i = 0; i < 3000 && atomic_load(v) < n; i++)
        usleep(1000);
    return atomic_load(v) >= n;
}

/* waiters threads blocked; cycles expire+set rounds before any of them resumes */
static void rearm_case(BOOL manual, int waiters, int cycles)
{
    LARGE_INTEGER d;
    HANDLE th[REARM_MAX];
    int prev, i, c;
    s_rearm_timer = CreateWaitableTimerW(NULL, manual, NULL);
    atomic_store(&s_rearm_ready, 0);
    atomic_store(&s_rearm_held, 0);
    atomic_store(&s_rearm_go, 0);
    atomic_store(&s_rearm_hold_from, 0);
    for (i = 0; i < waiters; i++)
        atomic_store(&s_rearm_result[i], -1);
    w32_test_timer_wake_hook = rearm_hook;
    for (i = 0; i < waiters; i++)
        th[i] = CreateThread(NULL, 0, rearm_waiter, (LPVOID)(intptr_t)i, 0, NULL);
    CHECK(wait_until(&s_rearm_ready, waiters));         /* the workers run before the timer is armed */
    usleep(20000);                                       /* and are blocked in the wait */
    atomic_store(&s_rearm_hold_from, now_ms() + 50);
    d = rel_ms(50);
    CHECK(SetWaitableTimer(s_rearm_timer, &d, 0, NULL, NULL, FALSE));
    CHECK(wait_until(&s_rearm_held, waiters));          /* every waiter woke at the due time and is held */
    for (c = 0; c < cycles; c++) {
        if (c > 0) usleep(80000);                        /* the 30 ms arming below has expired */
        d = rel_ms(c + 1 < cycles ? 30 : 5000);
        prev = -1;
        CHECK(w32_waitable_timer_set(s_rearm_timer, &d, 0, &prev));
        CHECK(prev == 1);                                /* the old arming had expired */
    }
    atomic_store(&s_rearm_go, 1);
    for (i = 0; i < waiters; i++) {
        WaitForSingleObject(th[i], INFINITE);
        CloseHandle(th[i]);
        CHECK(atomic_load(&s_rearm_result[i]) == (int)WAIT_OBJECT_0);   /* released by an old expiration */
    }
    w32_test_timer_wake_hook = NULL;
    CHECK(WaitForSingleObject(s_rearm_timer, 0) == WAIT_TIMEOUT);       /* the last arming is not due */
    CloseHandle(s_rearm_timer);
}

static void test_timer_rearm_releases_waiter(void)
{
    rearm_case(TRUE, 1, 1);
    rearm_case(FALSE, 1, 1);
    rearm_case(TRUE, 2, 1);      /* notification: one expiration releases every waiter blocked then */
    rearm_case(FALSE, 2, 2);     /* synchronization: two expirations, two waiters, both before either resumes */
}

/* A waiter released by a re-arm takes only its release: the new arming's signal, expired by the time the waiter
 * resumes, stays for the next wait. */
static atomic_int s_one_result;
static DWORD s_one_ms;
static DWORD WINAPI one_waiter(LPVOID p)
{
    (void)p;
    atomic_fetch_add(&s_rearm_ready, 1);
    atomic_store(&s_one_result, (int)WaitForSingleObject(s_rearm_timer, s_one_ms));
    return 0;
}

static HANDLE one_waiter_start(BOOL manual, DWORD ms)
{
    HANDLE th;
    s_rearm_timer = CreateWaitableTimerW(NULL, manual, NULL);
    atomic_store(&s_rearm_ready, 0);
    atomic_store(&s_rearm_held, 0);
    atomic_store(&s_rearm_go, 0);
    atomic_store(&s_rearm_hold_from, 0);
    atomic_store(&s_one_result, -1);
    s_one_ms = ms;
    w32_test_timer_wake_hook = rearm_hook;
    th = CreateThread(NULL, 0, one_waiter, NULL, 0, NULL);
    CHECK(wait_until(&s_rearm_ready, 1));
    usleep(20000);                                       /* blocked in the wait */
    return th;
}

static void one_waiter_finish(HANDLE th)
{
    atomic_store(&s_rearm_go, 1);
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    w32_test_timer_wake_hook = NULL;
}

static void test_timer_release_keeps_new_signal(void)
{
    LARGE_INTEGER d = rel_ms(50);
    int prev = -1;
    HANDLE th = one_waiter_start(FALSE, 3000);
    atomic_store(&s_rearm_hold_from, now_ms() + 50);
    CHECK(SetWaitableTimer(s_rearm_timer, &d, 0, NULL, NULL, FALSE));
    CHECK(wait_until(&s_rearm_held, 1));
    d = rel_ms(30);
    CHECK(w32_waitable_timer_set(s_rearm_timer, &d, 0, &prev));   /* releases the held waiter */
    CHECK(prev == 1);
    usleep(80000);                                       /* the new arming has expired too */
    one_waiter_finish(th);
    CHECK(atomic_load(&s_one_result) == (int)WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(s_rearm_timer, 0) == WAIT_OBJECT_0);  /* the new arming's signal is still there */
    CHECK(WaitForSingleObject(s_rearm_timer, 0) == WAIT_TIMEOUT);
    CloseHandle(s_rearm_timer);
}

/* A release wins over the waiter's own timeout: the waiter wakes at its 100 ms timeout and is held; meanwhile an
 * expiration is re-armed over, which releases it. */
static void test_timer_release_beats_timeout(void)
{
    LARGE_INTEGER d = rel_ms(5000);
    int prev = -1;
    HANDLE th;
    LONGLONG t0 = now_ms();
    th = one_waiter_start(FALSE, 100);
    CHECK(SetWaitableTimer(s_rearm_timer, &d, 0, NULL, NULL, FALSE));   /* far: the wait is bound by its timeout */
    atomic_store(&s_rearm_hold_from, t0 + 100);
    CHECK(wait_until(&s_rearm_held, 1));                 /* woke by its timeout, held */
    d = rel_ms(10);
    CHECK(w32_waitable_timer_set(s_rearm_timer, &d, 0, NULL));
    usleep(40000);
    d = rel_ms(5000);
    CHECK(w32_waitable_timer_set(s_rearm_timer, &d, 0, &prev));   /* re-arm over the expiration: releases it */
    CHECK(prev == 1);
    one_waiter_finish(th);
    CHECK(atomic_load(&s_one_result) == (int)WAIT_OBJECT_0);
    CloseHandle(s_rearm_timer);
}

/* TerminateThread cancels a thread blocked on a timer: its waiter record goes and the timer's lock is let go, so
 * another thread can still set the timer and wait on it. */
static HANDLE     s_term_timer;
static atomic_int s_term_ok;
static DWORD WINAPI term_victim(LPVOID p)
{
    (void)p;
    atomic_fetch_add(&s_rearm_ready, 1);
    WaitForSingleObject(s_term_timer, INFINITE);         /* unarmed: blocks until cancelled */
    return 0;
}

static DWORD WINAPI term_user(LPVOID p)
{
    LARGE_INTEGER d = rel_ms(10);
    (void)p;
    if (SetWaitableTimer(s_term_timer, &d, 0, NULL, NULL, FALSE) &&
        WaitForSingleObject(s_term_timer, 1000) == WAIT_OBJECT_0)
        atomic_store(&s_term_ok, 1);
    else
        atomic_store(&s_term_ok, -1);
    return 0;
}

static void test_timer_terminated_waiter(void)
{
    HANDLE v, u;
    s_term_timer = CreateWaitableTimerW(NULL, FALSE, NULL);
    atomic_store(&s_rearm_ready, 0);
    atomic_store(&s_term_ok, 0);
    v = CreateThread(NULL, 0, term_victim, NULL, 0, NULL);
    CHECK(wait_until(&s_rearm_ready, 1));
    usleep(30000);                                       /* blocked in the wait */
    CHECK(TerminateThread(v, 1));
    usleep(50000);                                       /* the cancellation has run */
    u = CreateThread(NULL, 0, term_user, NULL, 0, NULL);
    if (WaitForSingleObject(u, 3000) != WAIT_OBJECT_0) {
        fprintf(stderr, "FAIL: a timer whose waiter was terminated is stuck\n");
        failures++;
        return;                                          /* the stuck thread cannot be cleaned up */
    }
    CHECK(atomic_load(&s_term_ok) == 1);
    CloseHandle(u);
    CloseHandle(v);
    CHECK(w32_test_object_exists(s_term_timer));
    CloseHandle(s_term_timer);                           /* the terminated wait's reference went with it: freed */
    CHECK(!w32_test_object_exists(s_term_timer));
}

/* A wait for all takes the signals only once every object has one: a wait that does not end leaves each as it was. */
static void test_wait_all(void)
{
    enum { TIMER, EVENT, SEM, MUTEX, LATE, N };
    HANDLE h[N], two[2];
    LARGE_INTEGER d = rel_ms(1);
    LONG prev = -1;
    h[TIMER] = CreateWaitableTimerW(NULL, FALSE, NULL);
    h[EVENT] = CreateEventA(NULL, FALSE, TRUE, NULL);
    h[SEM]   = CreateSemaphoreA(NULL, 1, 10, NULL);
    h[MUTEX] = CreateMutexA(NULL, FALSE, NULL);
    h[LATE]  = CreateEventA(NULL, FALSE, FALSE, NULL);
    CHECK(SetWaitableTimer(h[TIMER], &d, 0, NULL, NULL, FALSE));     /* one-shot */
    usleep(5000);
    CHECK(WaitForMultipleObjects(N, h, TRUE, 0) == WAIT_TIMEOUT);
    CHECK(WaitForMultipleObjects(N, h, TRUE, 20) == WAIT_TIMEOUT);   /* several polls */
    CHECK(!ReleaseMutex(h[MUTEX]));                                  /* not taken */
    SetEvent(h[LATE]);
    CHECK(WaitForMultipleObjects(N, h, TRUE, 1000) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(h[TIMER], 0) == WAIT_TIMEOUT);         /* each taken, once */
    CHECK(WaitForSingleObject(h[EVENT], 0) == WAIT_TIMEOUT);
    CHECK(WaitForSingleObject(h[LATE], 0) == WAIT_TIMEOUT);
    CHECK(ReleaseSemaphore(h[SEM], 1, &prev) && prev == 0);
    CHECK(ReleaseMutex(h[MUTEX]));
    CHECK(!ReleaseMutex(h[MUTEX]));

    two[0] = two[1] = h[SEM];                                        /* the same object twice: locked and taken once */
    CHECK(WaitForMultipleObjects(2, two, TRUE, 0) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(h[SEM], 0) == WAIT_TIMEOUT);
    for (int i = 0; i < N; i++) CloseHandle(h[i]);
}

/* A source clock that stands still, so a due time against it is exact. */
static LONGLONG fixed_clock(void) { return 300000000000000000LL; }

/* 200 years and 37 ms before the source clock's now, 100 ms period: fires at once, and the grid of that due time
 * puts the next deadline 63 ms from now (exact modular arithmetic; a clamped due time would lose the phase). */
static void test_timer_far_past_grid(void)
{
    HANDLE h = CreateWaitableTimerW(NULL, FALSE, NULL);
    LONGLONG due = fixed_clock() - 63115200000000000LL - 37 * 10000, rem;
    CHECK(w32_waitable_timer_set_ex(h, due, fixed_clock, 100, NULL));
    rem = timer_remaining_ms(h);
    CHECK(rem >= 58 && rem <= 63);
    CHECK(WaitForSingleObject(h, 0) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(h, 0) == WAIT_TIMEOUT);
    /* relative and absolute through the same entry: -30 ms relative; an absolute 30 ms ahead of the source clock */
    CHECK(w32_waitable_timer_set_ex(h, -30 * 10000, fixed_clock, 0, NULL));
    rem = timer_remaining_ms(h);
    CHECK(rem >= 25 && rem <= 30);
    CHECK(w32_waitable_timer_set_ex(h, fixed_clock() + 30 * 10000, fixed_clock, 0, NULL));
    rem = timer_remaining_ms(h);
    CHECK(rem >= 25 && rem <= 30);
    CloseHandle(h);
}

/* An absolute due time in the past fires at once; its period grid starts from that due time: 250 ms ago with a
 * 100 ms period gives the next deadline 50 ms from now, not 100. */
static void test_timer_past_absolute_period(void)
{
    HANDLE h = CreateWaitableTimerW(NULL, FALSE, NULL);
    LARGE_INTEGER d;
    FILETIME ft;
    LONGLONG t0, next;
    GetSystemTimeAsFileTime(&ft);
    t0 = now_ms();
    d.QuadPart = (LONGLONG)(((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 250 * 10000;
    CHECK(SetWaitableTimer(h, &d, 100, NULL, NULL, FALSE));
    CHECK(WaitForSingleObject(h, 0) == WAIT_OBJECT_0);
    next = next_due_ms(h, t0);
    CHECK(next >= 45 && next <= 52);
    CloseHandle(h);
}

/* Saturation: a relative delay at the end of the range, with a period, is "never" (no wrap, no fire). */
static void test_timer_never(void)
{
    HANDLE h = CreateWaitableTimerW(NULL, FALSE, NULL);
    LARGE_INTEGER d;
    d.QuadPart = INT64_MIN;
    CHECK(SetWaitableTimer(h, &d, 10, NULL, NULL, FALSE));
    CHECK(WaitForSingleObject(h, 30) == WAIT_TIMEOUT);
    CHECK(timer_remaining_ms(h) > 1000LL * 3600 * 24 * 365);
    CloseHandle(h);
}

int main(void)
{
    test_timer_types();
    test_timer_due_times();
    test_timer_period();
    test_timer_missed_periods();
    test_timer_set_cancel_state();
    test_timer_tick_thread();
    test_timer_rearm_releases_waiter();
    test_timer_past_absolute_period();
    test_timer_never();
    test_timer_far_past_grid();
    test_timer_release_keeps_new_signal();
    test_timer_release_beats_timeout();
    test_timer_terminated_waiter();
    test_wait_all();
    test_registry();
    test_held_fd();
    test_delete_on_close();
    test_pulse();
    test_wakes();
    test_interlocked();
    test_thread_id();
    test_commit_small_page();
    test_filemap_names_shared_by_processes();
    test_memory_status_keeps_no_port_reference();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("win32_compat: all checks passed\n");
    return 0;
}
