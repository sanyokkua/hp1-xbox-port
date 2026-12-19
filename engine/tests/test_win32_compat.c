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

extern int w32_event_waiters(HANDLE h);   /* kernel_bridge.c declares it the same way */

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

int main(void)
{
    test_registry();
    test_held_fd();
    test_delete_on_close();
    test_pulse();
    test_interlocked();
    test_thread_id();
    test_commit_small_page();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("win32_compat: all checks passed\n");
    return 0;
}
