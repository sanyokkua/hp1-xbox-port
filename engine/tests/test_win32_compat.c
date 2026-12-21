/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/* Unit tests for win32_compat.c: the handle registry, PulseEvent and the event
 * waiter count, delete on close, InterlockedOr/And and GetThreadId.
 * Plain C; exit code 0 = pass. */
#include "win32_compat.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

int main(void)
{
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
