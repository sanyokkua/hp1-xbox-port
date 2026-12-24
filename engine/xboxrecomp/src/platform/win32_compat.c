/*
 * win32_compat.c - POSIX implementation of generic Win32 host primitives.
 *
 * See win32_compat.h. This is deliberately a *generic* OS-primitive layer
 * (threads/events/mutexes/atomics/heap/timers) -- it carries no Xbox
 * semantics. The Xbox kernel HLE in src/kernel builds on top of it.
 *
 * POSIX (Linux/MacOS) only.
 */

#if !defined(_WIN32)

/* Enable memfd_create, MAP_FIXED_NOREPLACE, timegm. Must precede all #includes. */
#define _GNU_SOURCE
/* Darwin: exposes memset_s, its explicit_bzero equivalent. */
#define __STDC_WANT_LIB_EXT1__ 1

#include "win32_compat.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <time.h>
#include <signal.h>
#include <errno.h>
#include <unistd.h>
#include <sched.h>
#include <fenv.h>
#include <sys/mman.h>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#else
#include <sys/sysinfo.h>
#endif

/* ===================================================================== */
/* Last-error (thread-local)                                             */
/* ===================================================================== */

static __thread DWORD t_last_error = 0;

DWORD GetLastError(void)            { return t_last_error; }
VOID  SetLastError(DWORD code)      { t_last_error = code; }

/* ===================================================================== */
/* Interlocked atomics                                                   */
/* ===================================================================== */

LONG InterlockedIncrement(volatile LONG *p)        { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
LONG InterlockedDecrement(volatile LONG *p)        { return __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST); }
LONG InterlockedExchange(volatile LONG *p, LONG v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
LONG InterlockedExchangeAdd(volatile LONG *p, LONG v) { return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST); }
LONG InterlockedOr(volatile LONG *p, LONG v)  { return __atomic_fetch_or(p, v, __ATOMIC_SEQ_CST); }
LONG InterlockedAnd(volatile LONG *p, LONG v) { return __atomic_fetch_and(p, v, __ATOMIC_SEQ_CST); }

LONG InterlockedCompareExchange(volatile LONG *p, LONG xchg, LONG cmp)
{
    __atomic_compare_exchange_n(p, &cmp, xchg, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return cmp;
}

LONGLONG InterlockedCompareExchange64(volatile LONGLONG *p, LONGLONG xchg, LONGLONG cmp)
{
    __atomic_compare_exchange_n(p, &cmp, xchg, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return cmp;
}

PVOID InterlockedCompareExchangePointer(PVOID volatile *p, PVOID xchg, PVOID cmp)
{
    __atomic_compare_exchange_n(p, &cmp, xchg, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return cmp;
}

/* ===================================================================== */
/* Critical sections (recursive pthread mutex)                           */
/* ===================================================================== */

VOID InitializeCriticalSection(LPCRITICAL_SECTION cs)
{
    memset(cs, 0, sizeof(*cs));
    pthread_mutex_t *m = (pthread_mutex_t *)malloc(sizeof(pthread_mutex_t));
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(m, &attr);
    pthread_mutexattr_destroy(&attr);
    cs->LockSemaphore = m;
}

VOID InitializeCriticalSectionAndSpinCount(LPCRITICAL_SECTION cs, DWORD spin)
{
    InitializeCriticalSection(cs);
    cs->SpinCount = spin;
}

VOID EnterCriticalSection(LPCRITICAL_SECTION cs)
{
    if (!cs->LockSemaphore) InitializeCriticalSection(cs);
    pthread_mutex_lock((pthread_mutex_t *)cs->LockSemaphore);
    cs->RecursionCount++;
}

VOID LeaveCriticalSection(LPCRITICAL_SECTION cs)
{
    if (!cs->LockSemaphore) return;
    cs->RecursionCount--;
    pthread_mutex_unlock((pthread_mutex_t *)cs->LockSemaphore);
}

BOOL TryEnterCriticalSection(LPCRITICAL_SECTION cs)
{
    if (!cs->LockSemaphore) InitializeCriticalSection(cs);
    if (pthread_mutex_trylock((pthread_mutex_t *)cs->LockSemaphore) == 0) {
        cs->RecursionCount++;
        return TRUE;
    }
    return FALSE;
}

VOID DeleteCriticalSection(LPCRITICAL_SECTION cs)
{
    if (cs->LockSemaphore) {
        pthread_mutex_destroy((pthread_mutex_t *)cs->LockSemaphore);
        free(cs->LockSemaphore);
        cs->LockSemaphore = NULL;
    }
}

/* ===================================================================== */
/* Slim reader/writer locks                                              */
/* ===================================================================== */

/* An SRWLOCK is usable straight from SRWLOCK_INIT, so the pthread_rwlock_t
 * behind it has to appear on first use. Unlike the condition variables below
 * -- whose lazy init is covered by the caller holding the paired CRITICAL
 * SECTION -- an SRWLOCK is by definition taken from several threads at once
 * with nothing else held, so first use genuinely races. Serialise just that:
 * once Ptr is published, every acquire is a plain atomic load. */
static pthread_rwlock_t *srw_lazy_init(PSRWLOCK lock)
{
    pthread_rwlock_t *rw = __atomic_load_n((pthread_rwlock_t **)&lock->Ptr,
                                           __ATOMIC_ACQUIRE);
    if (!rw) {
        static pthread_mutex_t init_lock = PTHREAD_MUTEX_INITIALIZER;
        pthread_mutex_lock(&init_lock);
        rw = (pthread_rwlock_t *)lock->Ptr;
        if (!rw) {
            rw = (pthread_rwlock_t *)malloc(sizeof(*rw));
            pthread_rwlock_init(rw, NULL);
            __atomic_store_n((pthread_rwlock_t **)&lock->Ptr, rw, __ATOMIC_RELEASE);
        }
        pthread_mutex_unlock(&init_lock);
    }
    return rw;
}

VOID InitializeSRWLock(PSRWLOCK lock)
{
    lock->Ptr = NULL;
    srw_lazy_init(lock);
}

VOID AcquireSRWLockShared(PSRWLOCK lock)     { pthread_rwlock_rdlock(srw_lazy_init(lock)); }
VOID ReleaseSRWLockShared(PSRWLOCK lock)     { pthread_rwlock_unlock(srw_lazy_init(lock)); }
VOID AcquireSRWLockExclusive(PSRWLOCK lock)  { pthread_rwlock_wrlock(srw_lazy_init(lock)); }
VOID ReleaseSRWLockExclusive(PSRWLOCK lock)  { pthread_rwlock_unlock(srw_lazy_init(lock)); }

/* ===================================================================== */
/* One-time initialisation                                               */
/* ===================================================================== */

/* Win32 semantics: the callback runs at most once for a given INIT_ONCE, and
 * a callback returning FALSE leaves it un-run so a later call retries. Ptr
 * doubles as the "done" flag. One global mutex covers every INIT_ONCE --
 * initialisation is rare, and the fast path never touches it. */
BOOL InitOnceExecuteOnce(PINIT_ONCE once, PINIT_ONCE_FN fn, PVOID param, PVOID *context)
{
    static pthread_mutex_t once_lock = PTHREAD_MUTEX_INITIALIZER;

    if (__atomic_load_n(&once->Ptr, __ATOMIC_ACQUIRE))
        return TRUE;

    pthread_mutex_lock(&once_lock);
    BOOL ok = TRUE;
    if (!once->Ptr) {
        ok = fn(once, param, context);
        if (ok)
            __atomic_store_n(&once->Ptr, (PVOID)1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&once_lock);
    return ok;
}

/* ===================================================================== */
/* Condition variables (paired with a CRITICAL_SECTION)                  */
/* ===================================================================== */

/* Forward decl; the definition lives further down with the wait helpers. */
static void deadline_from_ms(DWORD ms, struct timespec *ts);

static void cv_lazy_init(PCONDITION_VARIABLE cv)
{
    if (!cv->Ptr) {
        pthread_cond_t *c = (pthread_cond_t *)malloc(sizeof(pthread_cond_t));
        pthread_cond_init(c, NULL);
        /* Race window OK for typical Win32 usage (the CS is held). */
        cv->Ptr = c;
    }
}

VOID InitializeConditionVariable(PCONDITION_VARIABLE cv)
{
    cv->Ptr = NULL;
    cv_lazy_init(cv);
}

BOOL SleepConditionVariableCS(PCONDITION_VARIABLE cv, PCRITICAL_SECTION cs, DWORD ms)
{
    cv_lazy_init(cv);
    if (!cs->LockSemaphore) InitializeCriticalSection(cs);
    pthread_cond_t  *c = (pthread_cond_t  *)cv->Ptr;
    pthread_mutex_t *m = (pthread_mutex_t *)cs->LockSemaphore;
    if (ms == INFINITE) {
        pthread_cond_wait(c, m);
        return TRUE;
    }
    struct timespec ts;
    deadline_from_ms(ms, &ts);
    int rc = pthread_cond_timedwait(c, m, &ts);
    if (rc == ETIMEDOUT) { SetLastError(WAIT_TIMEOUT); return FALSE; }
    return TRUE;
}

VOID WakeConditionVariable(PCONDITION_VARIABLE cv)
{
    cv_lazy_init(cv);
    pthread_cond_signal((pthread_cond_t *)cv->Ptr);
}

VOID WakeAllConditionVariable(PCONDITION_VARIABLE cv)
{
    cv_lazy_init(cv);
    pthread_cond_broadcast((pthread_cond_t *)cv->Ptr);
}

/* ===================================================================== */
/* Waitable kernel objects                                               */
/* ===================================================================== */

typedef enum { K_EVENT, K_SEM, K_MUTEX, K_THREAD, K_TIMER, K_HEAP,
               K_FILEMAP, K_FILE, K_WAITABLE_TIMER } w32_kind;

#define W32_MAX_APC 16

/* A thread blocked on a waitable timer; a set that re-arms over an expiration it has not seen yet releases it. */
struct timer_waiter {
    struct timer_waiter *next;
    int                  released;
};

typedef struct w32_object {
    w32_kind        kind;
    LONG            refcount;       /* open handles + references in use (obj_get) */
    LONG            handles;        /* open handles: CloseHandle drops one, once each */
    pthread_mutex_t lock;
    pthread_cond_t  cond;

    /* event */
    int             signaled;
    int             manual_reset;
    int             event_waiters;  /* threads blocked in a single-object wait now */
    unsigned        event_wakes;    /* single-object waits that blocked and then took a set made while they were
                                     * blocked (NtSetEvent's hand-off); a poll, or a wait that found the event
                                     * set, is not one */
    unsigned        set_seq;        /* bumped by each SetEvent */
    unsigned        pulse_seq;      /* bumped by each PulseEvent that found waiters */
    int             pulse_left;   /* waits the latest pulse may still satisfy */

    /* semaphore */
    long            sem_count;
    long            sem_max;

    /* mutex */
    DWORD           mtx_owner;
    int             mtx_recursion;

    /* thread */
    pthread_t       thread;
    int             thread_joinable;
    DWORD           tid;
    int             exited;
    DWORD           exit_code;
    int             suspend_count;
    pthread_cond_t  gate;
    LPTHREAD_START_ROUTINE start;
    LPVOID          start_param;
    int             priority;
    PAPCFUNC        apc_func[W32_MAX_APC];
    ULONG_PTR       apc_data[W32_MAX_APC];
    int             apc_count;

    /* timer-queue timer */
    int             timer_cancel;
    DWORD           timer_due;
    DWORD           timer_period;
    WAITORTIMERCALLBACK timer_cb;
    PVOID           timer_param;

    /* waitable timer */
    int             waitable_manual_reset;
    LONGLONG        waitable_due_ns;     /* CLOCK_MONOTONIC ns; WAITABLE_NEVER = never */
    LONGLONG        waitable_period_ns;  /* 0 = one-shot */
    int             waitable_triggered;  /* the signal state */
    int             waitable_armed;      /* a due time is pending */
    struct timer_waiter *waitable_list;  /* threads blocked in a single-object wait on it now, oldest first */

    /* file mapping / fd-backed file handle */
    int             fd;
    SIZE_T          map_size;
    char           *file_path;
    int             unlink_at_close; /* unlink file_path at the last release */
} w32_object;

/* pseudo handles for "current thread"/"current process" */
#define PSEUDO_CURRENT_PROCESS ((HANDLE)(LONG_PTR)-1)
#define PSEUDO_CURRENT_THREAD  ((HANDLE)(LONG_PTR)-2)
#define STILL_ACTIVE 259u

static __thread w32_object *t_self_obj = NULL;
static __thread DWORD       t_tid      = 0;
static volatile LONG        s_next_tid = 1000;

DWORD GetCurrentThreadId(void)
{
    if (t_tid == 0)
        t_tid = (DWORD)InterlockedIncrement(&s_next_tid);
    return t_tid;
}

DWORD GetCurrentProcessId(void) { return (DWORD)getpid(); }
HANDLE GetCurrentThread(void)   { return t_self_obj ? (HANDLE)t_self_obj : PSEUDO_CURRENT_THREAD; }
HANDLE GetCurrentProcess(void)  { return PSEUDO_CURRENT_PROCESS; }

/* ---- handle registry ---------------------------------------------------
 * A HANDLE here is the object's address, and callers (the kernel HLE above
 * all) pass values that are not handles: a guest VA, a token from another
 * table, a handle already closed. Windows fails those with
 * ERROR_INVALID_HANDLE; dereferencing them crashes. So every live object is
 * in this set, and every entry point resolves its handle through it.
 *
 * Open addressing, linear probing, one mutex. A removed slot becomes a
 * tombstone so later probes still reach entries placed past it. */
#define W32_REG_BITS 18
#define W32_REG_SIZE 262144u           /* power of two; well above the bridge's 65536 handles */
#define W32_REG_MASK (W32_REG_SIZE - 1u)
#define W32_SLOT_GONE ((w32_object *)(uintptr_t)1)

static w32_object     *s_objset[W32_REG_SIZE];
static unsigned        s_objset_live;
static pthread_mutex_t s_objset_mu = PTHREAD_MUTEX_INITIALIZER;

static unsigned objset_hash(const void *p)
{
    uint64_t x = ((uint64_t)(uintptr_t)p >> 4) * 0x9E3779B97F4A7C15ull;
    return (unsigned)(x >> (64 - W32_REG_BITS)) & W32_REG_MASK;
}

static void objset_add(w32_object *o)
{
    static int warned;
    pthread_mutex_lock(&s_objset_mu);
    if (s_objset_live == W32_REG_SIZE) {
        if (!warned) {
            warned = 1;
            fprintf(stderr, "[w32] object registry full: a new handle will not resolve\n");
        }
    } else {
        unsigned i = objset_hash(o);
        while (s_objset[i] && s_objset[i] != W32_SLOT_GONE)
            i = (i + 1) & W32_REG_MASK;
        s_objset[i] = o;
        s_objset_live++;
    }
    pthread_mutex_unlock(&s_objset_mu);
}

/* Slot index of h, or -1. Caller holds s_objset_mu. */
static long objset_find(HANDLE h)
{
    unsigned i = objset_hash(h);
    for (unsigned n = 0; n < W32_REG_SIZE && s_objset[i]; n++, i = (i + 1) & W32_REG_MASK)
        if (s_objset[i] == (w32_object *)h)
            return (long)i;
    return -1;
}

static void objset_drop(w32_object *o)
{
    pthread_mutex_lock(&s_objset_mu);
    long slot = objset_find((HANDLE)o);
    if (slot >= 0) {
        unsigned i = (unsigned)slot;
        s_objset_live--;
        if (s_objset[(i + 1) & W32_REG_MASK]) {
            s_objset[i] = W32_SLOT_GONE;
        } else {
            /* End of a probe run: this slot and the tombstones right before it
             * can be empty again, which keeps lookups of absent keys short. */
            s_objset[i] = NULL;
            i = (i - 1) & W32_REG_MASK;
            while (s_objset[i] == W32_SLOT_GONE) {
                s_objset[i] = NULL;
                i = (i - 1) & W32_REG_MASK;
            }
        }
    }
    pthread_mutex_unlock(&s_objset_mu);
}

static int handle_is_reserved(HANDLE h)
{
    return !h || h == INVALID_HANDLE_VALUE || h == (HANDLE)W32_SLOT_GONE;
}

/* The object behind h, or NULL with ERROR_INVALID_HANDLE when h is not a live
 * object. An object whose handles are all closed (still referenced by a
 * reader) does not resolve. No reference is taken: use obj_get where a
 * close from another thread may race with the use. */
static w32_object *w32_lookup(HANDLE h)
{
    w32_object *hit = NULL;
    if (!handle_is_reserved(h)) {
        pthread_mutex_lock(&s_objset_mu);
        if (objset_find(h) >= 0) {
            w32_object *o = (w32_object *)h;
            if (__atomic_load_n(&o->handles, __ATOMIC_ACQUIRE) > 0)
                hit = o;            /* else closed, still held by a reader */
        }
        pthread_mutex_unlock(&s_objset_mu);
    }
    if (!hit) SetLastError(ERROR_INVALID_HANDLE);
    return hit;
}

/* w32_lookup plus a kind check; a wrong kind is an invalid handle too. */
static w32_object *lookup_kind(HANDLE h, w32_kind kind)
{
    w32_object *o = w32_lookup(h);
    if (o && o->kind != kind) {
        SetLastError(ERROR_INVALID_HANDLE);
        return NULL;
    }
    return o;
}

/* The handle lookup with a reference held: the object outlives a CloseHandle made by
 * another thread while the caller still uses it (a wait parked on its condition
 * variable, a read on its fd). Taken under the registry lock, and only while the
 * count is above zero: obj_release drops the last reference before it removes the
 * object from the registry. Pair with obj_release. */
static w32_object *obj_get(HANDLE h)
{
    w32_object *hit = NULL;
    if (!handle_is_reserved(h)) {
        pthread_mutex_lock(&s_objset_mu);
        if (objset_find(h) >= 0) {
            w32_object *o = (w32_object *)h;
            LONG r = __atomic_load_n(&o->handles, __ATOMIC_ACQUIRE) > 0
                   ? __atomic_load_n(&o->refcount, __ATOMIC_ACQUIRE) : 0;   /* closed: no */
            while (r > 0 && !__atomic_compare_exchange_n(&o->refcount, &r, r + 1, 0,
                                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                ;
            if (r > 0) hit = o;
        }
        pthread_mutex_unlock(&s_objset_mu);
    }
    if (!hit) SetLastError(ERROR_INVALID_HANDLE);
    return hit;
}

/* The thread object behind h. The pseudo handle and the calling thread's own
 * object resolve to it directly: a running thread holds a reference to itself
 * even after its creator closed the handle. */
static w32_object *thread_lookup(HANDLE h)
{
    if (t_self_obj && (h == PSEUDO_CURRENT_THREAD || h == (HANDLE)t_self_obj))
        return t_self_obj;
    return lookup_kind(h, K_THREAD);
}

/* Win32 GetThreadId: 0 for anything that is not a thread. */
DWORD GetThreadId(HANDLE h)
{
    if (h == PSEUDO_CURRENT_THREAD)
        return GetCurrentThreadId();
    w32_object *o = thread_lookup(h);
    return o ? o->tid : 0;
}

static w32_object *obj_alloc(w32_kind kind)
{
    w32_object *o = (w32_object *)calloc(1, sizeof(w32_object));
    o->kind     = kind;
    o->refcount = 1;
    o->handles  = 1;
    pthread_mutex_init(&o->lock, NULL);
    pthread_cond_init(&o->cond, NULL);
    pthread_cond_init(&o->gate, NULL);
    objset_add(o);
    return o;
}

static void obj_release(w32_object *o)
{
    if (InterlockedDecrement(&o->refcount) > 0)
        return;
    objset_drop(o);   /* after the last reference: obj_get can no longer take one */
    if (o->kind == K_FILE) {
        if (o->fd >= 0) close(o->fd);
        /* After the close: the descriptor is gone before the name is. */
        if (o->unlink_at_close && o->file_path && unlink(o->file_path) != 0)
            fprintf(stderr, "[w32] delete on close: cannot remove %s: %s\n",
                    o->file_path, strerror(errno));
        free(o->file_path);
    } else if (o->kind == K_FILEMAP) {
        if (o->fd >= 0) close(o->fd);
    } else if (o->kind == K_WAITABLE_TIMER) {
        /* Waitable timers: no special cleanup needed */
    }
    pthread_mutex_destroy(&o->lock);
    pthread_cond_destroy(&o->cond);
    pthread_cond_destroy(&o->gate);
    free(o);
}

/* ---- fd-backed file handle (for the file-I/O HLE) -------------------- */
HANDLE w32_open_handle(int fd, const char *host_path)
{
    w32_object *o = obj_alloc(K_FILE);
    o->fd        = fd;
    o->file_path = host_path ? strdup(host_path) : NULL;
    return (HANDLE)o;
}

/* The fd of a file handle, with the handle held until w32_handle_put(ref):
 * a close by another thread then cannot close the fd, and its number cannot go
 * to the next open, while a read or write is using it. */
int w32_handle_get_fd(HANDLE h, void **ref)
{
    w32_object *o = obj_get(h);
    *ref = NULL;
    if (!o) return -1;
    if (o->kind != K_FILE) { obj_release(o); return -1; }
    *ref = o;
    return o->fd;
}

void w32_handle_put(void *ref)
{
    if (ref) obj_release((w32_object *)ref);
}

int w32_handle_fd(HANDLE h)
{
    w32_object *o = lookup_kind(h, K_FILE);
    return o ? o->fd : -1;
}

const char *w32_handle_path(HANDLE h)
{
    w32_object *o = lookup_kind(h, K_FILE);
    return o ? o->file_path : NULL;
}

/* The file is unlinked when its last reference goes (FILE_DELETE_ON_CLOSE,
 * FileDispositionInformation); on=0 cancels it. Ignored for other handles. */
void w32_handle_set_delete_on_close(HANDLE h, int on)
{
    w32_object *o = obj_get(h);
    if (!o) return;
    if (o->kind == K_FILE)
        __atomic_store_n(&o->unlink_at_close, on ? 1 : 0, __ATOMIC_RELEASE);
    obj_release(o);
}

BOOL CloseHandle(HANDLE h)
{
    if (!h || h == PSEUDO_CURRENT_THREAD || h == PSEUDO_CURRENT_PROCESS ||
        h == INVALID_HANDLE_VALUE)
        return TRUE;
    {
        w32_object *o = obj_get(h);   /* held: a racing second close must not free it here */
        LONG n;
        if (!o)
            return FALSE;
        /* Drop one open handle, once: a second close of the same handle while a
         * reader still holds the object must fail, not free it under the reader. */
        n = __atomic_load_n(&o->handles, __ATOMIC_ACQUIRE);
        while (n > 0 && !__atomic_compare_exchange_n(&o->handles, &n, n - 1, 0,
                                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            ;
        if (n <= 0) {
            obj_release(o);
            SetLastError(ERROR_INVALID_HANDLE);
            return FALSE;
        }
        obj_release(o);   /* the closed handle's reference */
        obj_release(o);   /* obj_get's */
    }
    return TRUE;
}

BOOL DuplicateHandle(HANDLE srcProc, HANDLE src, HANDLE dstProc, PHANDLE dst,
                     DWORD access, BOOL inherit, DWORD options)
{
    (void)srcProc; (void)dstProc; (void)access; (void)inherit;
    if (!dst) return FALSE;
    if (src == PSEUDO_CURRENT_THREAD)  src = GetCurrentThread();
    if (src == PSEUDO_CURRENT_PROCESS) { *dst = src; return TRUE; }
    if (src == PSEUDO_CURRENT_THREAD || !src) { *dst = src; return TRUE; }
    /* The calling thread's own object is alive (it holds a reference to
     * itself) even when its creator has closed every handle to it. */
    w32_object *o;
    if (t_self_obj && src == (HANDLE)t_self_obj) {
        o = t_self_obj;
        InterlockedIncrement(&o->refcount);
    } else {
        o = obj_get(src);
    }
    if (!o)
        return FALSE;
    *dst = src;
    if (!(options & DUPLICATE_CLOSE_SOURCE)) {   /* a second handle to the same object */
        InterlockedIncrement(&o->handles);
        InterlockedIncrement(&o->refcount);
    }
    obj_release(o);
    return TRUE;
}

/* ---- deadline helper -------------------------------------------------- */
static void deadline_from_ms(DWORD ms, struct timespec *ts)
{
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec  += ms / 1000;
    ts->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) { ts->tv_sec++; ts->tv_nsec -= 1000000000L; }
}

/* Run any pending user-APCs for the calling thread. Returns count run. */
static int drain_apcs(void)
{
    w32_object *o = t_self_obj;
    int run = 0;
    if (!o) return 0;
    pthread_mutex_lock(&o->lock);
    while (o->apc_count > 0) {
        PAPCFUNC  f = o->apc_func[0];
        ULONG_PTR d = o->apc_data[0];
        memmove(o->apc_func, o->apc_func + 1, sizeof(PAPCFUNC) * (o->apc_count - 1));
        memmove(o->apc_data, o->apc_data + 1, sizeof(ULONG_PTR) * (o->apc_count - 1));
        o->apc_count--;
        pthread_mutex_unlock(&o->lock);
        f(d);
        run++;
        pthread_mutex_lock(&o->lock);
    }
    pthread_mutex_unlock(&o->lock);
    return run;
}

/* 100-ns intervals between 1601-01-01 and 1970-01-01 */
#define FILETIME_EPOCH_DIFF 116444736000000000ULL

#define WAITABLE_NEVER INT64_MAX

/* Saturating int64 arithmetic for the timer math: a deadline past the range is WAITABLE_NEVER. */
static LONGLONG sat_add(LONGLONG a, LONGLONG b)
{
    LONGLONG r;
    return __builtin_add_overflow(a, b, &r) ? (b > 0 ? INT64_MAX : INT64_MIN) : r;
}

static LONGLONG sat_mul(LONGLONG a, LONGLONG b)
{
    LONGLONG r;
    return __builtin_mul_overflow(a, b, &r) ? ((a < 0) != (b < 0) ? INT64_MIN : INT64_MAX) : r;
}

/* Timers run on the monotonic clock: a step of the host's wall clock moves no armed timer. */
static LONGLONG mono_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (LONGLONG)t.tv_sec * 1000000000LL + t.tv_nsec;
}

/* The first point of the grid due + k * period that lies after t, for due <= t, without forming t - due (which can
 * overflow): (t - due) mod period from the two remainders. */
static LONGLONG grid_after(LONGLONG due, LONGLONG t, LONGLONG period)
{
    LONGLONG r = (t % period - due % period) % period;
    if (r < 0) r += period;
    return sat_add(t, period - r);
}

/* Brings a waitable timer up to now and returns its signal state. Once the due time passes the timer is signalled;
 * the signal latches (a notification timer keeps it until it is set again, a synchronization timer until a wait takes
 * it). A one-shot timer then disarms; a periodic one moves its due time on by whole periods from the first due time
 * (due + k * period, no drift) to the first one after now, so periods nobody waited for add no extra signals: a
 * signalled timer that expires again stays signalled once, as in the NT kernel. Caller holds o->lock. */
static int waitable_due(w32_object *o)
{
    LONGLONG t;
    if (!o->waitable_armed || o->waitable_due_ns == WAITABLE_NEVER) return o->waitable_triggered;
    t = mono_ns();
    if (t < o->waitable_due_ns) return o->waitable_triggered;
    o->waitable_triggered = 1;
    if (o->waitable_period_ns <= 0)
        o->waitable_armed = 0;
    else
        o->waitable_due_ns = grid_after(o->waitable_due_ns, t, o->waitable_period_ns);
    return 1;
}

/* ns from now (wall clock, as deadline_from_ms makes them) to a caller's deadline; <= 0 once it has passed. */
static LONGLONG timespec_left_ns(const struct timespec *ts)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (LONGLONG)(ts->tv_sec - now.tv_sec) * 1000000000LL + (ts->tv_nsec - now.tv_nsec);
}

/* Tests only (NULL otherwise): called with no lock held each time a wait on a timer wakes from its sleep, before it
 * re-tests, so a test can put a set between the due time and the waiter's re-test. */
void (*w32_test_timer_wake_hook)(void);

/* Tests only: 1 while the object behind h is not freed, its handles closed or not. */
int w32_test_object_exists(HANDLE h)
{
    int found;
    pthread_mutex_lock(&s_objset_mu);
    found = objset_find(h) >= 0;
    pthread_mutex_unlock(&s_objset_mu);
    return found;
}

/* An object's signal state for the calling thread, and what a wait that ends on it takes. Caller holds o->lock. */
static int obj_signalled(w32_object *o)
{
    switch (o->kind) {
    case K_EVENT:          return o->signaled;
    case K_THREAD:         return o->exited;
    case K_SEM:            return o->sem_count > 0;
    case K_MUTEX:          return o->mtx_owner == 0 || o->mtx_owner == GetCurrentThreadId();
    case K_WAITABLE_TIMER: return waitable_due(o);
    default:               return 1;
    }
}

static void obj_take(w32_object *o)
{
    switch (o->kind) {
    case K_EVENT: if (!o->manual_reset) o->signaled = 0; break;
    case K_SEM:   o->sem_count--; break;
    case K_MUTEX: o->mtx_owner = GetCurrentThreadId(); o->mtx_recursion++; break;
    case K_WAITABLE_TIMER:   /* a synchronization timer's wait takes the signal; a period stays armed */
        if (!o->waitable_manual_reset) o->waitable_triggered = 0;
        break;
    default: break;
    }
}

/*
 * Wait on a single object. The object lock must NOT be held.
 * Returns WAIT_OBJECT_0 / WAIT_TIMEOUT.
 */
/* A timer wait's state for its cancellation handler. */
struct timer_wait_cancel {
    w32_object          *o;
    struct timer_waiter *me;
    int                  linked;     /* me is on o->waitable_list */
    int                  unlocked;   /* o->lock is not held (the test hook runs) */
};

static void timer_waiter_unlink(w32_object *o, struct timer_waiter *me)
{
    struct timer_waiter **pp = &o->waitable_list;
    while (*pp && *pp != me) pp = &(*pp)->next;
    if (*pp) *pp = me->next;
}

/* TerminateThread cancels the thread (pthread_cancel) at its condvar wait, which returns holding o->lock: take the
 * waiter's record (it lives on the dying stack) off the timer and let the lock go, or the next set or wait on that
 * timer would block for ever; then drop the wait's reference (WaitForSingleObject's obj_get), or the timer would never
 * be freed. Other kinds keep their old behaviour (a known gap, outside the timer package). */
static void timer_wait_cancelled(void *arg)
{
    struct timer_wait_cancel *c = arg;
    if (c->o->kind != K_WAITABLE_TIMER)
        return;
    if (c->unlocked)
        pthread_mutex_lock(&c->o->lock);
    if (c->linked)
        timer_waiter_unlink(c->o, c->me);
    pthread_mutex_unlock(&c->o->lock);
    obj_release(c->o);
}

static DWORD wait_single(w32_object *o, DWORD ms)
{
    struct timespec ts;
    int timed = (ms != INFINITE);
    DWORD result = WAIT_OBJECT_0;
    unsigned seq0, set0 = 0;        /* pulses after seq0 may satisfy the wait; the event's set count when it blocked */
    struct timer_waiter me = { NULL, 0 };   /* on the timer's list while this wait is blocked */
    struct timer_wait_cancel cancel = { o, &me, 0, 0 };
    int counted = 0, pulsed = 0;
    if (timed) deadline_from_ms(ms, &ts);

    pthread_mutex_lock(&o->lock);
    pthread_cleanup_push(timer_wait_cancelled, &cancel);
    seq0 = o->pulse_seq;

    for (;;) {
        if (me.released) {              /* the expiration a set re-armed over: only that, never the new signal */
            pulsed = 1;
            break;
        }
        if (obj_signalled(o)) break;
        if (o->kind == K_EVENT && o->pulse_seq != seq0 && o->pulse_left > 0) {
            o->pulse_left--;
            pulsed = 1;
            break;
        }
        if (ms == 0) { result = WAIT_TIMEOUT; break; }   /* a poll never blocks */
        if (o->kind == K_EVENT && !counted) {
            o->event_waiters++;
            set0 = o->set_seq;
            counted = 1;
        }
        if (o->kind == K_WAITABLE_TIMER && !counted) {
            struct timer_waiter **pp = &o->waitable_list;
            while (*pp) pp = &(*pp)->next;
            *pp = &me;                      /* oldest first */
            counted = cancel.linked = 1;
        }

        /* An armed timer has its own deadline (monotonic). Waiting on the
         * caller's alone would sleep straight past the due time, so take
         * whichever comes first and re-test. */
        int rc;
        if (o->kind == K_WAITABLE_TIMER && o->waitable_armed && o->waitable_due_ns != WAITABLE_NEVER &&
            (!timed || o->waitable_due_ns - mono_ns() < timespec_left_ns(&ts))) {
            LONGLONG left = o->waitable_due_ns - mono_ns();
            struct timespec rel;
            if (left < 0) left = 0;
            rel.tv_sec  = (time_t)(left / 1000000000LL);
            rel.tv_nsec = (long)(left % 1000000000LL);
#ifdef __APPLE__
            pthread_cond_timedwait_relative_np(&o->cond, &o->lock, &rel);
#else
            {   /* no relative wait: the same span on the condvar's wall clock */
                struct timespec abs;
                clock_gettime(CLOCK_REALTIME, &abs);
                abs.tv_sec += rel.tv_sec;
                abs.tv_nsec += rel.tv_nsec;
                if (abs.tv_nsec >= 1000000000L) { abs.tv_sec++; abs.tv_nsec -= 1000000000L; }
                pthread_cond_timedwait(&o->cond, &o->lock, &abs);
            }
#endif
            rc = 0;                         /* the timer's bound: re-test, never the caller's timeout */
        } else {
            rc = timed ? pthread_cond_timedwait(&o->cond, &o->lock, &ts)
                       : pthread_cond_wait(&o->cond, &o->lock);
        }
        if (o->kind == K_WAITABLE_TIMER && w32_test_timer_wake_hook) {
            cancel.unlocked = 1;
            pthread_mutex_unlock(&o->lock);
            w32_test_timer_wake_hook();
            pthread_mutex_lock(&o->lock);
            cancel.unlocked = 0;
        }
        if (rc == ETIMEDOUT && timed) {
            if (o->kind == K_WAITABLE_TIMER && me.released) {   /* a release made before it left wins */
                pulsed = 1;
                break;
            }
            result = WAIT_TIMEOUT; break;
        }
    }

    if (counted && o->kind == K_EVENT)
        o->event_waiters--;
    if (counted && o->kind == K_WAITABLE_TIMER)
        timer_waiter_unlink(o, &me);
    if (result == WAIT_OBJECT_0 && !pulsed) {   /* a pulse leaves the event unsignaled; only a set state is taken */
        obj_take(o);
        if (o->kind == K_EVENT && counted && o->set_seq != set0)
            o->event_wakes++;               /* a waiter the set found blocked has left: the hand-off's mark */
    }
    pthread_cleanup_pop(0);
    pthread_mutex_unlock(&o->lock);
    return result;
}

/* From hpcos-xbox-port: threads blocked on an event right now (NtSetEvent's hand-off). */
int w32_event_waiters(HANDLE h)
{
    w32_object *o = obj_get(h);   /* held: the setter polls this with the guest lock let go, a close may race it */
    int n = 0;
    if (!o) return 0;
    if (o->kind == K_EVENT) {
        pthread_mutex_lock(&o->lock);
        n = o->event_waiters;
        pthread_mutex_unlock(&o->lock);
    }
    obj_release(o);
    return n;
}

/* Single-object waits that blocked on the event and left with a set made while they were blocked: a setter's
 * hand-off watches it move, because a released waiter that waits again at once leaves event_waiters where it was. A
 * zero-time poll, or a wait that found the event already set (a thread that came after the set), took the signal
 * without being one of the waiters the set found, and does not move it (review 2026-12-21: it ended the hand-off
 * early while the intended waiter was still blocked). */
unsigned w32_event_wakes(HANDLE h)
{
    w32_object *o = obj_get(h);   /* held: the setter polls this with the guest lock let go, a close may race it */
    unsigned n = 0;
    if (!o) return 0;
    if (o->kind == K_EVENT) {
        pthread_mutex_lock(&o->lock);
        n = o->event_wakes;
        pthread_mutex_unlock(&o->lock);
    }
    obj_release(o);
    return n;
}

DWORD WaitForSingleObject(HANDLE h, DWORD ms)
{
    if (!h || h == PSEUDO_CURRENT_THREAD || h == PSEUDO_CURRENT_PROCESS)
        return WAIT_OBJECT_0;
    {
        w32_object *o = obj_get(h);   /* held: a close while parked must not free it */
        DWORD r;
        if (!o)
            return WAIT_FAILED;
        r = wait_single(o, ms);
        obj_release(o);
        return r;
    }
}

DWORD WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alertable)
{
    if (alertable && drain_apcs() > 0)
        return WAIT_IO_COMPLETION;
    return WaitForSingleObject(h, ms);
}

/*
 * WaitForMultipleObjects: polling implementation. Adequate for the light
 * multi-object waits the Xbox kernel HLE issues; not a high-throughput path.
 */
/* Every entry is a live object, a pseudo handle or NULL. One unknown handle
 * fails the whole wait, as on Windows; the poll would otherwise wait on it for
 * ever. */
static int handles_all_known(DWORD count, const HANDLE *handles)
{
    DWORD i = 0;
    while (i < count) {
        HANDLE h = handles[i++];
        int pseudo = h == PSEUDO_CURRENT_THREAD || h == PSEUDO_CURRENT_PROCESS;
        if (h && !pseudo && !w32_lookup(h))
            return 0;
    }
    return 1;
}

/* One poll of a wait for all: with every object's lock held (in address order, one listed twice once), takes all of
 * them if all are signalled, else none. A handle closed before the poll counts as not signalled. */
static int take_all(DWORD count, const HANDLE *handles)
{
    w32_object *held[MAXIMUM_WAIT_OBJECTS];
    DWORD n = 0, i;
    int ready = 1, cancel;

    for (i = 0; i < count && ready; i++) {
        HANDLE h = handles[i];
        w32_object *o;
        DWORD at;
        if (!h || h == PSEUDO_CURRENT_THREAD || h == PSEUDO_CURRENT_PROCESS)
            continue;                       /* always signalled, as in WaitForSingleObject */
        if (!(o = obj_get(h))) {
            ready = 0;
            break;
        }
        for (at = n; at > 0 && (uintptr_t)held[at - 1] > (uintptr_t)o; at--)
            ;
        if (at > 0 && held[at - 1] == o) {
            obj_release(o);
            continue;
        }
        memmove(held + at + 1, held + at, (n - at) * sizeof held[0]);
        held[at] = o;
        n++;
    }
    for (i = 0; i < n; i++) pthread_mutex_lock(&held[i]->lock);
    for (i = 0; i < n && ready; i++) ready = obj_signalled(held[i]);
    for (i = 0; i < n && ready; i++) obj_take(held[i]);
    for (i = 0; i < n; i++) pthread_mutex_unlock(&held[i]->lock);
    /* a last reference closes a file, where a pthread_cancel would leave the other references behind */
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cancel);
    for (i = 0; i < n; i++) obj_release(held[i]);
    pthread_setcancelstate(cancel, NULL);
    return ready;
}

DWORD WaitForMultipleObjects(DWORD count, const HANDLE *handles, BOOL waitAll, DWORD ms)
{
    return WaitForMultipleObjectsEx(count, handles, waitAll, ms, FALSE);
}

DWORD WaitForMultipleObjectsEx(DWORD count, const HANDLE *handles, BOOL waitAll,
                               DWORD ms, BOOL alertable)
{
    struct timespec ts;
    int timed = (ms != INFINITE);
    if (timed) deadline_from_ms(ms, &ts);

    if (waitAll && count > MAXIMUM_WAIT_OBJECTS) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return WAIT_FAILED;
    }
    if (!handles_all_known(count, handles))
        return WAIT_FAILED;
    for (;;) {
        if (alertable && drain_apcs() > 0)
            return WAIT_IO_COMPLETION;

        if (waitAll) {
            if (take_all(count, handles)) return WAIT_OBJECT_0;
        } else {
            for (DWORD i = 0; i < count; i++)
                if (WaitForSingleObject(handles[i], 0) == WAIT_OBJECT_0)
                    return WAIT_OBJECT_0 + i;
        }

        if (timed) {
            struct timespec now;
            clock_gettime(CLOCK_REALTIME, &now);
            if (now.tv_sec > ts.tv_sec ||
                (now.tv_sec == ts.tv_sec && now.tv_nsec >= ts.tv_nsec))
                return WAIT_TIMEOUT;
        }
        usleep(1000);
    }
}

/* ===================================================================== */
/* Events                                                                */
/* ===================================================================== */

HANDLE CreateEventA(LPSECURITY_ATTRIBUTES sa, BOOL manualReset, BOOL initialState, LPCSTR name)
{
    (void)sa; (void)name;
    w32_object *o = obj_alloc(K_EVENT);
    o->manual_reset = manualReset ? 1 : 0;
    o->signaled     = initialState ? 1 : 0;
    return (HANDLE)o;
}
HANDLE CreateEventW(LPSECURITY_ATTRIBUTES sa, BOOL manualReset, BOOL initialState, LPCWSTR name)
{
    (void)name;
    return CreateEventA(sa, manualReset, initialState, NULL);
}

/* What this thread's last SetEvent found, read under the event's lock: the waiters it could release (0 when the
 * event was already set: the set merged) and the count of satisfied waits then. NtSetEvent's hand-off waits for that
 * count to move, which only a wait that takes this set's signal can do. */
static __thread int      t_set_waiters;
static __thread unsigned t_set_wakes;

void w32_event_last_set(int *waiters, unsigned *wakes)
{
    *waiters = t_set_waiters;
    *wakes = t_set_wakes;
}

BOOL SetEvent(HANDLE h)
{
    w32_object *o = lookup_kind(h, K_EVENT);
    t_set_waiters = 0;
    if (!o) return FALSE;
    pthread_mutex_lock(&o->lock);
    t_set_waiters = o->signaled ? 0 : o->event_waiters;
    t_set_wakes = o->event_wakes;
    o->set_seq++;
    o->signaled = 1;
    pthread_cond_broadcast(&o->cond);
    pthread_mutex_unlock(&o->lock);
    return TRUE;
}

BOOL ResetEvent(HANDLE h)
{
    w32_object *o = lookup_kind(h, K_EVENT);
    if (!o) return FALSE;
    pthread_mutex_lock(&o->lock);
    o->signaled = 0;
    pthread_mutex_unlock(&o->lock);
    return TRUE;
}

/* Wakes the threads waiting right now -- one for an auto-reset event, all for
 * a manual-reset one -- and leaves the event unsignaled. Setting and clearing
 * "signaled" around a broadcast wakes nobody, since a waiter re-tests only
 * after it re-takes the lock. So the pulse hands out tokens instead, which
 * only waits begun before this pulse (seq0 != pulse_seq) may take. */
BOOL PulseEvent(HANDLE h)
{
    w32_object *o = lookup_kind(h, K_EVENT);
    int wake;

    if (!o) return FALSE;
    pthread_mutex_lock(&o->lock);
    /* How many of the current waiters this pulse releases. */
    wake = o->event_waiters <= 0 ? 0 : o->manual_reset ? o->event_waiters : 1;
    o->signaled = 0;                       /* a pulse never leaves it set */
    if (wake) {
        o->pulse_left = wake;
        o->pulse_seq++;                    /* only waits begun before now may take one */
        pthread_cond_broadcast(&o->cond);
    }
    pthread_mutex_unlock(&o->lock);
    return TRUE;
}

/* ===================================================================== */
/* Semaphores                                                            */
/* ===================================================================== */

HANDLE CreateSemaphoreA(LPSECURITY_ATTRIBUTES sa, LONG initial, LONG maximum, LPCSTR name)
{
    (void)sa; (void)name;
    w32_object *o = obj_alloc(K_SEM);
    o->sem_count = initial;
    o->sem_max   = maximum;
    return (HANDLE)o;
}
HANDLE CreateSemaphoreW(LPSECURITY_ATTRIBUTES sa, LONG initial, LONG maximum, LPCWSTR name)
{
    (void)name;
    return CreateSemaphoreA(sa, initial, maximum, NULL);
}

BOOL ReleaseSemaphore(HANDLE h, LONG releaseCount, PLONG previousCount)
{
    w32_object *o = lookup_kind(h, K_SEM);
    if (!o) return FALSE;
    pthread_mutex_lock(&o->lock);
    if (previousCount) *previousCount = (LONG)o->sem_count;
    o->sem_count += releaseCount;
    if (o->sem_max && o->sem_count > o->sem_max) o->sem_count = o->sem_max;
    pthread_cond_broadcast(&o->cond);
    pthread_mutex_unlock(&o->lock);
    return TRUE;
}

/* ===================================================================== */
/* Mutexes                                                               */
/* ===================================================================== */

HANDLE CreateMutexA(LPSECURITY_ATTRIBUTES sa, BOOL initialOwner, LPCSTR name)
{
    (void)sa; (void)name;
    w32_object *o = obj_alloc(K_MUTEX);
    if (initialOwner) { o->mtx_owner = GetCurrentThreadId(); o->mtx_recursion = 1; }
    return (HANDLE)o;
}
HANDLE CreateMutexW(LPSECURITY_ATTRIBUTES sa, BOOL initialOwner, LPCWSTR name)
{
    (void)name;
    return CreateMutexA(sa, initialOwner, NULL);
}

BOOL ReleaseMutex(HANDLE h)
{
    w32_object *o = lookup_kind(h, K_MUTEX);
    if (!o)
        return FALSE;
    pthread_mutex_lock(&o->lock);
    if (o->mtx_owner != GetCurrentThreadId()) {
        pthread_mutex_unlock(&o->lock);
        SetLastError(ERROR_NOT_OWNER);
        return FALSE;
    }
    if (--o->mtx_recursion <= 0) {
        o->mtx_owner = 0;
        o->mtx_recursion = 0;
        pthread_cond_broadcast(&o->cond);
    }
    pthread_mutex_unlock(&o->lock);
    return TRUE;
}

/* ===================================================================== */
/* Threads                                                               */
/* ===================================================================== */

#if defined(__APPLE__)
#include "darwin_qos.h"
#endif

static void *thread_trampoline(void *arg)
{
    w32_object *o = (w32_object *)arg;
    t_self_obj = o;
    t_tid      = o->tid;

    /* CREATE_SUSPENDED gate */
    pthread_mutex_lock(&o->lock);
    while (o->suspend_count > 0)
        pthread_cond_wait(&o->gate, &o->lock);
    int priority = o->priority;
    pthread_mutex_unlock(&o->lock);
#if defined(__APPLE__)
    /* Only a thread's own QoS can be set: apply the priority it was created
     * with or given while suspended. */
    xbox_apple_thread_qos(priority);
#else
    (void)priority;
#endif

    DWORD rc = o->start ? o->start(o->start_param) : 0;

    pthread_mutex_lock(&o->lock);
    o->exit_code = rc;
    o->exited    = 1;
    o->signaled  = 1;
    pthread_cond_broadcast(&o->cond);
    pthread_mutex_unlock(&o->lock);

    obj_release(o);   /* drop the trampoline's reference */
    return NULL;
}

HANDLE CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T stackSize,
                    LPTHREAD_START_ROUTINE start, LPVOID param,
                    DWORD flags, LPDWORD threadId)
{
    (void)sa;
    w32_object *o = obj_alloc(K_THREAD);
    o->start         = start;
    o->start_param   = param;
    o->tid           = (DWORD)InterlockedIncrement(&s_next_tid);
    o->suspend_count = (flags & CREATE_SUSPENDED) ? 1 : 0;
    o->refcount      = 2;   /* one for caller, one for the trampoline */

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (stackSize)
        pthread_attr_setstacksize(&attr, stackSize < 65536 ? 65536 : stackSize);

    if (pthread_create(&o->thread, &attr, thread_trampoline, o) != 0) {
        pthread_attr_destroy(&attr);
        o->refcount = 1;
        obj_release(o);
        SetLastError(8 /* ERROR_NOT_ENOUGH_MEMORY */);
        return NULL;
    }
    pthread_attr_destroy(&attr);
    o->thread_joinable = 1;

    if (threadId) *threadId = o->tid;
    return (HANDLE)o;
}

VOID ExitThread(DWORD exitCode)
{
    w32_object *o = t_self_obj;
    if (o) {
        pthread_mutex_lock(&o->lock);
        o->exit_code = exitCode;
        o->exited    = 1;
        o->signaled  = 1;
        pthread_cond_broadcast(&o->cond);
        pthread_mutex_unlock(&o->lock);
        obj_release(o);
    }
    pthread_exit(NULL);
}

BOOL GetExitCodeThread(HANDLE h, LPDWORD exitCode)
{
    w32_object *o = thread_lookup(h);
    if (!o || !exitCode) return FALSE;
    pthread_mutex_lock(&o->lock);
    *exitCode = o->exited ? o->exit_code : STILL_ACTIVE;
    pthread_mutex_unlock(&o->lock);
    return TRUE;
}

DWORD ResumeThread(HANDLE h)
{
    w32_object *o = thread_lookup(h);
    if (!o) return (DWORD)-1;
    pthread_mutex_lock(&o->lock);
    DWORD prev = (DWORD)o->suspend_count;
    if (o->suspend_count > 0 && --o->suspend_count == 0)
        pthread_cond_broadcast(&o->gate);
    pthread_mutex_unlock(&o->lock);
    return prev;
}

DWORD SuspendThread(HANDLE h)
{
    /* True mid-run suspension is not supported on POSIX; only the
     * CREATE_SUSPENDED start gate is. Track the count for ResumeThread. */
    w32_object *o = thread_lookup(h);
    if (!o) return (DWORD)-1;
    pthread_mutex_lock(&o->lock);
    DWORD prev = (DWORD)o->suspend_count;
    o->suspend_count++;
    pthread_mutex_unlock(&o->lock);
    return prev;
}

BOOL TerminateThread(HANDLE h, DWORD exitCode)
{
    w32_object *o = thread_lookup(h);
    if (!o) return FALSE;
    pthread_cancel(o->thread);
    pthread_mutex_lock(&o->lock);
    o->exit_code = exitCode;
    o->exited    = 1;
    o->signaled  = 1;
    pthread_cond_broadcast(&o->cond);
    pthread_mutex_unlock(&o->lock);
    return TRUE;
}

BOOL SetThreadPriority(HANDLE h, int priority)
{
    /* The pseudo handle names the calling thread even where it has no object
     * (a thread this layer did not create). */
    int self = (h == PSEUDO_CURRENT_THREAD) || (t_self_obj && h == (HANDLE)t_self_obj);
    w32_object *o = self ? t_self_obj : thread_lookup(h);
    if (!o && !self) return FALSE;
    if (o) {
        pthread_mutex_lock(&o->lock);
        o->priority = priority;
        pthread_mutex_unlock(&o->lock);
    }
#if defined(__APPLE__)
    if (self) xbox_apple_thread_qos(priority);
#endif
    return TRUE;   /* real RT priorities need privileges; tracked only */
}

int GetThreadPriority(HANDLE h)
{
    w32_object *o = thread_lookup(h);
    return o ? o->priority : THREAD_PRIORITY_NORMAL;
}

VOID SwitchToThread(void) { sched_yield(); }

DWORD QueueUserAPC(PAPCFUNC func, HANDLE thread, ULONG_PTR data)
{
    w32_object *o = thread_lookup(thread);
    if (!o) return 0;
    pthread_mutex_lock(&o->lock);
    DWORD ok = 0;
    if (o->apc_count < W32_MAX_APC) {
        o->apc_func[o->apc_count] = func;
        o->apc_data[o->apc_count] = data;
        o->apc_count++;
        ok = 1;
    }
    pthread_mutex_unlock(&o->lock);
    return ok;
}

/* ===================================================================== */
/* Sleep                                                                 */
/* ===================================================================== */

VOID Sleep(DWORD ms)
{
    if (ms == 0) { sched_yield(); return; }
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) { }
}

DWORD SleepEx(DWORD ms, BOOL alertable)
{
    if (alertable && drain_apcs() > 0)
        return WAIT_IO_COMPLETION;
    Sleep(ms);
    if (alertable && drain_apcs() > 0)
        return WAIT_IO_COMPLETION;
    return 0;
}

/* ===================================================================== */
/* Timer queues (one helper thread per timer)                            */
/* ===================================================================== */

static void *timer_thread(void *arg)
{
    w32_object *o = (w32_object *)arg;
    int once = (o->timer_period == 0);

    /* initial due time */
    if (o->timer_due) Sleep(o->timer_due);
    if (!o->timer_cancel && o->timer_cb)
        o->timer_cb(o->timer_param, TRUE);

    while (!once && !o->timer_cancel) {
        Sleep(o->timer_period);
        if (o->timer_cancel) break;
        if (o->timer_cb) o->timer_cb(o->timer_param, TRUE);
    }
    obj_release(o);
    return NULL;
}

HANDLE CreateTimerQueue(void)
{
    /* A timer queue is just a grouping token here. */
    return (HANDLE)obj_alloc(K_TIMER);
}

BOOL DeleteTimerQueue(HANDLE timerQueue)
{
    return CloseHandle(timerQueue);
}

BOOL CreateTimerQueueTimer(PHANDLE newTimer, HANDLE timerQueue,
                           WAITORTIMERCALLBACK callback, PVOID param,
                           DWORD dueTime, DWORD period, ULONG flags)
{
    (void)timerQueue;
    if (flags & WT_EXECUTEONLYONCE) period = 0;
    w32_object *o = obj_alloc(K_TIMER);
    o->timer_cb     = callback;
    o->timer_param  = param;
    o->timer_due    = dueTime;
    o->timer_period = period;
    o->refcount     = 2;   /* caller + timer thread */

    if (pthread_create(&o->thread, NULL, timer_thread, o) != 0) {
        o->refcount = 1;
        obj_release(o);
        return FALSE;
    }
    pthread_detach(o->thread);
    if (newTimer) *newTimer = (HANDLE)o;
    return TRUE;
}

BOOL ChangeTimerQueueTimer(HANDLE timerQueue, HANDLE timer, ULONG dueTime, ULONG period)
{
    (void)timerQueue;
    w32_object *o = lookup_kind(timer, K_TIMER);
    if (!o) return FALSE;
    o->timer_due    = dueTime;
    o->timer_period = period;
    return TRUE;
}

BOOL DeleteTimerQueueTimer(HANDLE timerQueue, HANDLE timer, HANDLE completionEvent)
{
    (void)timerQueue;
    w32_object *o = lookup_kind(timer, K_TIMER);
    if (!o) return FALSE;
    o->timer_cancel = 1;
    if (completionEvent) SetEvent(completionEvent);
    return CloseHandle(timer);   /* drops the handle once: a second delete fails */
}

struct w32_tp_args { PTP_SIMPLE_CALLBACK cb; PVOID ctx; };

static void *w32_tp_trampoline(void *arg)
{
    struct w32_tp_args *a = (struct w32_tp_args *)arg;
    a->cb(NULL, a->ctx);
    free(a);
    return NULL;
}

BOOL TrySubmitThreadpoolCallback(PTP_SIMPLE_CALLBACK callback,
                                 PVOID context, PVOID env)
{
    (void)env;
    /* Run on a throwaway detached thread. */
    struct w32_tp_args *a = (struct w32_tp_args *)malloc(sizeof(*a));
    a->cb = callback; a->ctx = context;
    pthread_t th;
    if (pthread_create(&th, NULL, w32_tp_trampoline, a) != 0) { free(a); return FALSE; }
    pthread_detach(th);
    return TRUE;
}

/* ===================================================================== */
/* Waitable timers                                                       */
/* ===================================================================== */

HANDLE CreateWaitableTimerW(LPSECURITY_ATTRIBUTES sa, BOOL manualReset, LPCWSTR name)
{
    (void)sa;
    (void)name;
    w32_object *o = obj_alloc(K_WAITABLE_TIMER);
    o->waitable_manual_reset = manualReset ? 1 : 0;
    return (HANDLE)o;
}

/* A held reference to a waitable timer (a close on another thread must not free it under us), or NULL. */
static w32_object *timer_get(HANDLE h)
{
    w32_object *o = obj_get(h);
    if (o && o->kind != K_WAITABLE_TIMER) { obj_release(o); o = NULL; }
    if (!o) SetLastError(ERROR_INVALID_HANDLE);
    return o;
}

/* Arms a waitable timer (NtSetTimerEx / KeSetTimerEx semantics). due100ns in NT form: negative is relative to now,
 * positive absolute against system_time() (100 ns since 1601: the guest's KeQuerySystemTime, or the host FILETIME).
 * The source clock is read once, then the monotonic one, back to back under the timer's lock, and the deadline kept
 * on the monotonic clock. A due time in the past fires at once, and a period's grid counts on from it exactly. period
 * is in ms, 0 for one-shot. Setting replaces any pending due time and resets the signal; *prevSignaled (if given) gets
 * the signal state before the call. An expiration of the old arming that blocked threads have not taken yet still
 * releases them, as it came before the set: the oldest blocked waiter not yet released for a synchronization timer,
 * every blocked waiter for a notification timer; a release stays with its waiter across later sets. FALSE for a
 * handle that is not a waitable timer. */
BOOL w32_waitable_timer_set_ex(HANDLE h, LONGLONG due100ns, LONGLONG (*system_time)(void), LONG period,
                               int *prevSignaled)
{
    w32_object *o = timer_get(h);
    LONGLONG now, delay, p = period > 0 ? (LONGLONG)period * 1000000LL : 0, due;
    int s;
    if (!o) return FALSE;
    pthread_mutex_lock(&o->lock);
    s = waitable_due(o);
    if (prevSignaled) *prevSignaled = s;
    if (s) {
        struct timer_waiter *w;
        for (w = o->waitable_list; w; w = w->next)
            if (!w->released) {
                w->released = 1;
                if (!o->waitable_manual_reset) break;
            }
    }
    /* The source clock first, then the monotonic one: a pause between the two reads (preemption) can only move the
     * deadline later, which NT allows, never earlier. */
    if (due100ns > 0)
        delay = due100ns - system_time();           /* both 100 ns since 1601: no overflow */
    else
        delay = due100ns == INT64_MIN ? INT64_MAX : -due100ns;
    now = mono_ns();
    if (delay >= 0) {
        due = sat_add(now, sat_mul(delay, 100));
    } else if (p > 0) {
        /* in the past: the last grid point at or before now, from (-delay) mod period in 100 ns */
        LONGLONG p100 = p / 100, r = (-(delay + 1) % p100 + 1) % p100;
        due = now - r * 100;
    } else {
        due = now;
    }
    o->waitable_due_ns    = due;
    o->waitable_period_ns = p;
    o->waitable_armed     = 1;
    o->waitable_triggered = 0;
    pthread_mutex_unlock(&o->lock);
    pthread_cond_broadcast(&o->cond);   /* waiters re-read the due time and their release */
    obj_release(o);
    return TRUE;
}

static LONGLONG host_filetime(void)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return (LONGLONG)(((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
}

/* Win32 form: an absolute due time is a FILETIME against the host's wall clock. */
BOOL w32_waitable_timer_set(HANDLE h, const LARGE_INTEGER *dueTime, LONG period, int *prevSignaled)
{
    if (!dueTime) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    return w32_waitable_timer_set_ex(h, dueTime->QuadPart, host_filetime, period, prevSignaled);
}

/* Disarms a waitable timer; the signal state stays as it is (NtCancelTimer, CancelWaitableTimer). *prevSignaled (if
 * given) gets it. */
BOOL w32_waitable_timer_cancel(HANDLE h, int *prevSignaled)
{
    w32_object *o = timer_get(h);
    int s;
    if (!o) return FALSE;
    pthread_mutex_lock(&o->lock);
    s = waitable_due(o);
    if (prevSignaled) *prevSignaled = s;
    o->waitable_armed = 0;
    pthread_mutex_unlock(&o->lock);
    if (s) pthread_cond_broadcast(&o->cond);   /* an expiration found here is the blocked waiters' */
    obj_release(o);
    return TRUE;
}

/* The signal state and the time to the next due time in 100 ns units (0 when not armed), without taking the
 * signal (NtQueryTimer's TimerBasicInformation). */
BOOL w32_waitable_timer_query(HANDLE h, int *signaled, LONGLONG *remaining100ns)
{
    w32_object *o = timer_get(h);
    LONGLONG rem = 0;
    int s;
    if (!o) return FALSE;
    pthread_mutex_lock(&o->lock);
    s = waitable_due(o);
    if (o->waitable_armed)
        rem = o->waitable_due_ns == WAITABLE_NEVER ? INT64_MAX / 100 : (o->waitable_due_ns - mono_ns()) / 100;
    if (rem < 0) rem = 0;
    pthread_mutex_unlock(&o->lock);
    obj_release(o);
    if (signaled) *signaled = s;
    if (remaining100ns) *remaining100ns = rem;
    return TRUE;
}

/* The completion routine is not run: the guest kernel queues no timer APCs (NtSetTimerEx logs it). */
BOOL SetWaitableTimer(HANDLE h, const LARGE_INTEGER *dueTime, LONG period,
                      PTIMERAPCROUTINE completion, PVOID arg, BOOL resume)
{
    (void)completion; (void)arg; (void)resume;
    return w32_waitable_timer_set(h, dueTime, period, NULL);
}

BOOL CancelWaitableTimer(HANDLE h)
{
    return w32_waitable_timer_cancel(h, NULL);
}

/* ===================================================================== */
/* Heap (thin wrapper over malloc; the single process heap)              */
/* ===================================================================== */

static w32_object s_process_heap = { .kind = K_HEAP };

HANDLE GetProcessHeap(void)                       { return (HANDLE)&s_process_heap; }
HANDLE HeapCreate(DWORD o, SIZE_T i, SIZE_T m)    { (void)o;(void)i;(void)m; return (HANDLE)&s_process_heap; }
BOOL   HeapDestroy(HANDLE h)                      { (void)h; return TRUE; }

LPVOID HeapAlloc(HANDLE heap, DWORD flags, SIZE_T bytes)
{
    (void)heap;
    return (flags & HEAP_ZERO_MEMORY) ? calloc(1, bytes ? bytes : 1)
                                      : malloc(bytes ? bytes : 1);
}
LPVOID HeapReAlloc(HANDLE heap, DWORD flags, LPVOID mem, SIZE_T bytes)
{
    (void)heap; (void)flags;
    return realloc(mem, bytes ? bytes : 1);
}
BOOL HeapFree(HANDLE heap, DWORD flags, LPVOID mem)
{
    (void)heap; (void)flags;
    free(mem);
    return TRUE;
}
SIZE_T HeapSize(HANDLE heap, DWORD flags, LPCVOID mem)
{
    (void)heap; (void)flags; (void)mem;
    return 0;   /* glibc malloc_usable_size could be used; not needed yet */
}

/* ===================================================================== */
/* Virtual memory                                                        */
/* ===================================================================== */

void view_register(void *addr, size_t len);
size_t view_take(const void *addr);
static int prot_from_page(DWORD protect)
{
    switch (protect & 0xFF) {
    case PAGE_NOACCESS:          return PROT_NONE;
    case PAGE_READONLY:          return PROT_READ;
    case PAGE_READWRITE:         return PROT_READ | PROT_WRITE;
    case PAGE_EXECUTE:           return PROT_EXEC;
    case PAGE_EXECUTE_READ:      return PROT_READ | PROT_EXEC;
    case PAGE_EXECUTE_READWRITE: return PROT_READ | PROT_WRITE | PROT_EXEC;
    default:                     return PROT_READ | PROT_WRITE;
    }
}

/* Length registry, defined with the view helpers below. Win32 frees by address
 * alone -- UnmapViewOfFile takes no length and VirtualFree(MEM_RELEASE) is
 * documented to take size 0 -- so the length has to be recoverable here or
 * munmap cannot be called at all. */
#if defined(__APPLE__)
/* Darwin has no MAP_FIXED_NOREPLACE, and the two mmap options are both wrong
 * for VirtualAlloc: MAP_FIXED silently unmaps whatever already occupies the
 * range, and a bare address hint can be relocated by the kernel for reasons
 * other than the range being taken -- so "we got a different address" is only
 * an approximation of "it was occupied", and a racy one.
 *
 * mach_vm_map with VM_FLAGS_FIXED is the exact primitive: it maps at the
 * address given, and returns KERN_NO_SPACE rather than displacing an existing
 * mapping. That is what Win32 promises, and this layer exists to keep the Xbox
 * HLE above it honest -- a VirtualAlloc that quietly replaced a live mapping
 * would corrupt whatever held it, far from the call that did it.
 *
 * Memory from mach_vm_map is released by munmap like any other, because the
 * BSD and Mach halves of Darwin share one VM map, so VirtualFree is unchanged.
 */

static void *mach_map_fixed(void *address, size_t size, int prot)
{
    mach_vm_address_t addr = (mach_vm_address_t)(uintptr_t)address;
    mach_vm_size_t len = (size + vm_page_size - 1) & ~((mach_vm_size_t)vm_page_size - 1);
    vm_prot_t vmprot = VM_PROT_NONE;

    if (prot & PROT_READ)  vmprot |= VM_PROT_READ;
    if (prot & PROT_WRITE) vmprot |= VM_PROT_WRITE;
    if (prot & PROT_EXEC)  vmprot |= VM_PROT_EXECUTE;

    kern_return_t kr = mach_vm_map(
        mach_task_self(),
        &addr,
        len,
        0,
        VM_FLAGS_FIXED,
        MEMORY_OBJECT_NULL,
        0,
        FALSE,
        vmprot,
        VM_PROT_ALL,
        VM_INHERIT_DEFAULT
    );
    if (kr != KERN_SUCCESS) {
        return MAP_FAILED;
    }
    return (void *)(uintptr_t)addr;
}
#endif

LPVOID VirtualAlloc(LPVOID address, SIZE_T size, DWORD allocationType, DWORD protect)
{
    int prot  = prot_from_page(protect);
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;

    /* MEM_COMMIT on a region already reserved by a prior VirtualAlloc:
     * just adjust protection. Win32 commits every page that holds part of
     * the range; the host page here can be larger than the guest's 4 KB
     * (16 KB on Apple Silicon), and mprotect refuses an address that is not
     * on a host page boundary, so the range is widened to host pages. The
     * extra bytes belong to the same reservation and keep their contents. */
    if ((allocationType & MEM_COMMIT) && !(allocationType & MEM_RESERVE) && address) {
        uintptr_t host_page = (uintptr_t)getpagesize();
        uintptr_t lo = (uintptr_t)address & ~(host_page - 1);
        uintptr_t hi = ((uintptr_t)address + size + host_page - 1) & ~(host_page - 1);
        if (mprotect((void *)lo, hi - lo, prot) == 0)
            return address;
        /* fall through to a fresh mapping */
    }

#if defined(MAP_FIXED_NOREPLACE)
    if (address) flags |= MAP_FIXED_NOREPLACE;
#endif

    void *p;
#if defined(__APPLE__)
    if (address) {
        p = mach_map_fixed(address, size, prot ? prot : PROT_READ | PROT_WRITE);
    } else
#endif
    p = mmap(address, size, prot ? prot : PROT_READ | PROT_WRITE, flags, -1, 0);
    if (p == MAP_FAILED) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    /* Remember the length: VirtualFree(MEM_RELEASE) is passed size 0 by every
     * Win32 caller, and munmap cannot be called without one. */
    view_register(p, size);
#if !defined(MAP_FIXED_NOREPLACE) && !defined(__APPLE__)
    /* Older kernels without MAP_FIXED_NOREPLACE: plain MAP_FIXED would silently
     * unmap whatever already lives there, so we pass the address as a hint and
     * treat a different result as "taken". Apple goes through mach_map_fixed
     * above, which reports that properly instead of inferring it. */
    if (address && p != address) {
        munmap(p, size);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
#endif
    return p;
}

BOOL VirtualFree(LPVOID address, SIZE_T size, DWORD freeType)
{
    if (freeType & MEM_RELEASE) {
        /* Win32 MEM_RELEASE passes size 0 and frees the whole allocation, so
         * the length comes from the registry VirtualAlloc filled in. Returning
         * TRUE without unmapping -- as this used to -- made every release a
         * silent no-op: the caller believed the address was free, the next
         * allocation there failed, and nothing connected the two. */
        size_t len = view_take(address);
        if (size == 0) size = len;
        if (size == 0) return FALSE;
        return munmap(address, size) == 0;
    }
    if (freeType & MEM_DECOMMIT)
        return mprotect(address, size, PROT_NONE) == 0;
    return TRUE;
}

BOOL VirtualProtect(LPVOID address, SIZE_T size, DWORD newProtect, PDWORD oldProtect)
{
    if (oldProtect) *oldProtect = PAGE_READWRITE;
    return mprotect(address, size, prot_from_page(newProtect)) == 0;
}


/* ===================================================================== */
/* Time                                                                  */
/* ===================================================================== */

VOID GetSystemTimeAsFileTime(LPFILETIME ft)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ULONGLONG t = FILETIME_EPOCH_DIFF
                + (ULONGLONG)ts.tv_sec * 10000000ULL
                + (ULONGLONG)ts.tv_nsec / 100ULL;
    ft->dwLowDateTime  = (DWORD)(t & 0xFFFFFFFFULL);
    ft->dwHighDateTime = (DWORD)(t >> 32);
}

static void fill_systemtime(LPSYSTEMTIME st, const struct tm *tm, long nsec)
{
    st->wYear         = (WORD)(tm->tm_year + 1900);
    st->wMonth        = (WORD)(tm->tm_mon + 1);
    st->wDayOfWeek    = (WORD)tm->tm_wday;
    st->wDay          = (WORD)tm->tm_mday;
    st->wHour         = (WORD)tm->tm_hour;
    st->wMinute       = (WORD)tm->tm_min;
    st->wSecond       = (WORD)tm->tm_sec;
    st->wMilliseconds = (WORD)(nsec / 1000000L);
}

VOID GetSystemTime(LPSYSTEMTIME st)
{
    struct timespec ts; struct tm tm;
    clock_gettime(CLOCK_REALTIME, &ts);
    gmtime_r(&ts.tv_sec, &tm);
    fill_systemtime(st, &tm, ts.tv_nsec);
}

VOID GetLocalTime(LPSYSTEMTIME st)
{
    struct timespec ts; struct tm tm;
    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tm);
    fill_systemtime(st, &tm, ts.tv_nsec);
}

ULONGLONG GetTickCount64(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (ULONGLONG)ts.tv_sec * 1000ULL + (ULONGLONG)ts.tv_nsec / 1000000ULL;
}

DWORD GetTickCount(void) { return (DWORD)GetTickCount64(); }

BOOL QueryPerformanceCounter(PLARGE_INTEGER count)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    count->QuadPart = (LONGLONG)ts.tv_sec * 1000000000LL + ts.tv_nsec;
    return TRUE;
}

BOOL QueryPerformanceFrequency(PLARGE_INTEGER freq)
{
    freq->QuadPart = 1000000000LL;   /* QPC is in nanoseconds */
    return TRUE;
}

/* ===================================================================== */
/* Misc                                                                  */
/* ===================================================================== */

VOID OutputDebugStringA(LPCSTR str)
{
    if (str) fputs(str, stderr);
}

VOID ExitProcess(UINT exitCode) { exit((int)exitCode); }

BOOL IsDebuggerPresent(void)
{
#if defined(__APPLE__)
    /* Darwin: KERN_PROC_PID reports P_TRACED when a debugger is attached. */
    struct kinfo_proc info;
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid() };
    size_t size = sizeof(info);
    memset(&info, 0, size);
    if (sysctl(mib, sizeof(mib), &info, &size, NULL, 0) != 0) return FALSE;
    return (info.kp_proc.p_flag & P_TRACED) != 0;
#else
    /* Linux: a non-zero TracerPid in /proc/self/status means ptrace is attached. */
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return FALSE;
    char line[256];
    BOOL traced = FALSE;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "TracerPid:", 10) == 0) {
            traced = strtol(line + 10, NULL, 10) != 0;
            break;
        }
    }
    fclose(f);
    return traced;
#endif
}

VOID DebugBreak(void) {
    /* Not __debugbreak(): that is an MSVC intrinsic, and this file is the
     * half that MSVC never compiles. SIGTRAP is the POSIX equivalent --
     * continuable under a debugger, fatal without one, as on Windows. */
    raise(SIGTRAP);
}

VOID SecureZeroMemory(PVOID ptr, SIZE_T cnt)
{
#if defined(__APPLE__)
    memset_s(ptr, cnt, 0, cnt);
#else
    explicit_bzero(ptr, cnt);
#endif
}

unsigned int _clearfp(void)
{
    feclearexcept(FE_ALL_EXCEPT);
    return 0;
}

/* ===================================================================== */
/* Win32 file API on POSIX (open/read/write/fstat-backed)                */
/* ===================================================================== */

#include <fcntl.h>
#include <sys/stat.h>

HANDLE CreateFileA(LPCSTR name, DWORD access, DWORD share,
                   LPSECURITY_ATTRIBUTES sa, DWORD disp,
                   DWORD flags, HANDLE templ)
{
    (void)share; (void)sa; (void)flags; (void)templ;
    if (!name) { SetLastError(ERROR_INVALID_PARAMETER); return INVALID_HANDLE_VALUE; }

    int rw = O_RDONLY;
    int wantW = (access & (GENERIC_WRITE | GENERIC_ALL)) != 0;
    int wantR = (access & (GENERIC_READ  | GENERIC_ALL)) != 0;
    if (wantW && wantR) rw = O_RDWR;
    else if (wantW)     rw = O_WRONLY;

    int extra = 0;
    switch (disp) {
    case CREATE_NEW:        extra = O_CREAT | O_EXCL;  break;
    case CREATE_ALWAYS:     extra = O_CREAT | O_TRUNC; break;
    case OPEN_EXISTING:     extra = 0;                 break;
    case OPEN_ALWAYS:       extra = O_CREAT;           break;
    case TRUNCATE_EXISTING: extra = O_TRUNC;           break;
    default:                extra = 0;                 break;
    }
    if ((extra & (O_CREAT | O_TRUNC)) && rw == O_RDONLY) rw = O_RDWR;

    /* Normalise embedded Windows-style backslashes before open(). */
    char norm[1024];
    snprintf(norm, sizeof(norm), "%s", name);
    xbox_path_normalize(norm);
    int fd = open(norm, rw | extra, 0644);
    if (fd < 0) { SetLastError(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE_VALUE; }
    return w32_open_handle(fd, name);
}

HANDLE CreateFileW(LPCWSTR name, DWORD access, DWORD share,
                   LPSECURITY_ATTRIBUTES sa, DWORD disp,
                   DWORD flags, HANDLE templ)
{
    /* Basic UTF-16 -> UTF-8 (ASCII path of WideCharToMultiByte). */
    char buf[1024];
    int len = WideCharToMultiByte(CP_UTF8, 0, name, -1, buf, sizeof(buf), NULL, NULL);
    if (len <= 0) buf[0] = '\0';
    return CreateFileA(buf, access, share, sa, disp, flags, templ);
}

BOOL ReadFile(HANDLE h, LPVOID buf, DWORD len, LPDWORD nread, void *overlapped)
{
    (void)overlapped;
    int fd = w32_handle_fd(h);
    if (fd < 0) { if (nread) *nread = 0; SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    ssize_t n = read(fd, buf, len);
    if (n < 0)  { if (nread) *nread = 0; SetLastError(ERROR_GEN_FAILURE);    return FALSE; }
    if (nread)  *nread = (DWORD)n;
    return TRUE;
}

BOOL WriteFile(HANDLE h, LPCVOID buf, DWORD len, LPDWORD nwritten, void *overlapped)
{
    (void)overlapped;
    int fd = w32_handle_fd(h);
    if (fd < 0) { if (nwritten) *nwritten = 0; SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    ssize_t n = write(fd, buf, len);
    if (n < 0)  { if (nwritten) *nwritten = 0; SetLastError(ERROR_GEN_FAILURE);    return FALSE; }
    if (nwritten) *nwritten = (DWORD)n;
    return TRUE;
}

DWORD GetFileSize(HANDLE h, LPDWORD high)
{
    int fd = w32_handle_fd(h);
    if (fd < 0) return INVALID_FILE_SIZE;
    struct stat st;
    if (fstat(fd, &st) != 0) return INVALID_FILE_SIZE;
    if (high) *high = (DWORD)(((uint64_t)st.st_size >> 32) & 0xFFFFFFFFu);
    return (DWORD)(st.st_size & 0xFFFFFFFFu);
}

BOOL GetFileSizeEx(HANDLE h, PLARGE_INTEGER size)
{
    int fd = w32_handle_fd(h);
    if (fd < 0 || !size) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    struct stat st;
    if (fstat(fd, &st) != 0) { SetLastError(ERROR_GEN_FAILURE); return FALSE; }
    size->QuadPart = (LONGLONG)st.st_size;
    return TRUE;
}

BOOL FlushFileBuffers(HANDLE h)
{
    int fd = w32_handle_fd(h);
    if (fd < 0) return FALSE;
    return fsync(fd) == 0;
}

/* ===================================================================== */
/* Keyboard + window helpers -- stubs. Real keyboard polling will come   */
/* via SDL_GetKeyboardState when main.c gets its SDL2 port.              */
/* ===================================================================== */

SHORT GetAsyncKeyState(int vKey)          { (void)vKey; return 0; }
HWND  FindWindowA(LPCSTR c, LPCSTR w)     { (void)c; (void)w; return NULL; }
HWND  GetActiveWindow(void)               { return NULL; }
BOOL  SetWindowTextA(HWND h, LPCSTR t)    { (void)h; (void)t; return TRUE; }
int   GetWindowTextA(HWND h, LPSTR t, int n) { (void)h; (void)t; (void)n; return 0; }
BOOL  EnumWindows(WNDENUMPROC p, LPARAM l) { (void)p; (void)l; return FALSE; }

int MessageBoxA(HWND h, LPCSTR text, LPCSTR caption, UINT type)
{
    (void)h; (void)type;
    fprintf(stderr, "[%s] %s\n", caption ? caption : "MessageBox",
                                   text    ? text    : "");
    return 1;   /* IDOK */
}

/* Message-loop stubs: no Win32 messages on POSIX (SDL events drive the
 * d3d8_gl backend; this layer is just for the game's Win32 message pump). */
BOOL    PeekMessageA(LPMSG m, HWND w, UINT a, UINT b, UINT f)
{ (void)m; (void)w; (void)a; (void)b; (void)f; return FALSE; }
BOOL    TranslateMessage(const MSG *m) { (void)m; return TRUE; }
LRESULT DispatchMessageA(const MSG *m) { (void)m; return 0; }

/* XInput stub: real gamepad is wired through input_compat (SDL2). */
DWORD XInputGetState(DWORD idx, XINPUT_STATE *state)
{ (void)idx; if (state) memset(state, 0, sizeof(*state)); return ERROR_DEVICE_NOT_CONNECTED; }

BOOL TerminateProcess(HANDLE process, UINT exitCode)
{
    (void)process;
    exit((int)exitCode);
}

VOID OutputDebugStringW(LPCWSTR str)
{
    if (!str) return;
    for (const WCHAR *p = str; *p; p++)
        fputc((*p < 128) ? (int)*p : '?', stderr);
}

/*
 * Minimal MultiByteToWideChar / WideCharToMultiByte. Handles UTF-8 and a
 * latin-1 interpretation of CP_ACP -- enough for path/name strings.
 */
int MultiByteToWideChar(UINT cp, DWORD flags, LPCSTR mb, int mbCount,
                        LPWSTR wide, int wideCount)
{
    (void)flags;
    if (!mb) return 0;
    int srcLen = (mbCount < 0) ? (int)strlen(mb) + 1 : mbCount;
    int out = 0;

    for (int i = 0; i < srcLen; ) {
        unsigned int cpval;
        unsigned char c = (unsigned char)mb[i];

        if (cp == CP_UTF8 && c >= 0x80) {
            if ((c & 0xE0) == 0xC0 && i + 1 < srcLen) {
                cpval = ((c & 0x1F) << 6) | (mb[i+1] & 0x3F); i += 2;
            } else if ((c & 0xF0) == 0xE0 && i + 2 < srcLen) {
                cpval = ((c & 0x0F) << 12) | ((mb[i+1] & 0x3F) << 6) |
                        (mb[i+2] & 0x3F); i += 3;
            } else if ((c & 0xF8) == 0xF0 && i + 3 < srcLen) {
                cpval = ((c & 0x07) << 18) | ((mb[i+1] & 0x3F) << 12) |
                        ((mb[i+2] & 0x3F) << 6) | (mb[i+3] & 0x3F); i += 4;
            } else { cpval = c; i += 1; }
        } else {
            cpval = c; i += 1;   /* ASCII / latin-1 */
        }

        if (cpval > 0xFFFF) cpval = '?';   /* no surrogate pairs */
        if (wideCount > 0) {
            if (out >= wideCount) return 0;
            wide[out] = (WCHAR)cpval;
        }
        out++;
    }
    return out;
}

int WideCharToMultiByte(UINT cp, DWORD flags, LPCWSTR wide, int wideCount,
                        LPSTR mb, int mbCount, LPCSTR defChar, PBOOL usedDef)
{
    (void)flags; (void)defChar; (void)usedDef;
    if (!wide) return 0;
    int srcLen = wideCount;
    if (srcLen < 0) { srcLen = 0; while (wide[srcLen]) srcLen++; srcLen++; }
    int out = 0;

    for (int i = 0; i < srcLen; i++) {
        unsigned int cpval = wide[i];
        char buf[4]; int n;
        if (cp == CP_UTF8 && cpval >= 0x80) {
            if (cpval < 0x800) {
                buf[0] = (char)(0xC0 | (cpval >> 6));
                buf[1] = (char)(0x80 | (cpval & 0x3F)); n = 2;
            } else {
                buf[0] = (char)(0xE0 | (cpval >> 12));
                buf[1] = (char)(0x80 | ((cpval >> 6) & 0x3F));
                buf[2] = (char)(0x80 | (cpval & 0x3F)); n = 3;
            }
        } else {
            buf[0] = (char)(cpval > 0xFF ? '?' : cpval); n = 1;
        }
        if (mbCount > 0) {
            if (out + n > mbCount) return 0;
            for (int k = 0; k < n; k++) mb[out + k] = buf[k];
        }
        out += n;
    }
    return out;
}

/* ===================================================================== */
/* File mapping (memfd-backed) -- true aliased mirror views              */
/* ===================================================================== */

/* Registry of active views: UnmapViewOfFile takes no length, so we must
 * recover the mapping length here for munmap. */
typedef struct { void *addr; size_t len; } w32_view;
static w32_view        s_views[512];
static pthread_mutex_t s_views_lock = PTHREAD_MUTEX_INITIALIZER;

void view_register(void *addr, size_t len)
{
    pthread_mutex_lock(&s_views_lock);
    for (int i = 0; i < 512; i++)
        if (!s_views[i].addr) { s_views[i].addr = addr; s_views[i].len = len; break; }
    pthread_mutex_unlock(&s_views_lock);
}

/* Non-destructive counterpart to view_take, and interior-aware: VirtualQuery
 * is asked about addresses *within* a region at least as often as about its
 * base -- a translated guest VA lands in the middle of the 64 MB window.
 * Picks the containing region and reports where it starts. */
int view_lookup(const void *addr, void **base_out, size_t *len_out)
{
    int found = 0;
    pthread_mutex_lock(&s_views_lock);
    for (int i = 0; i < 512; i++) {
        if (!s_views[i].addr)
            continue;
        uintptr_t lo = (uintptr_t)s_views[i].addr;
        uintptr_t hi = lo + s_views[i].len;
        if ((uintptr_t)addr >= lo && (uintptr_t)addr < hi) {
            if (base_out) *base_out = s_views[i].addr;
            if (len_out)  *len_out  = s_views[i].len;
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&s_views_lock);
    return found;
}

size_t view_take(const void *addr)
{
    size_t len = 0;
    pthread_mutex_lock(&s_views_lock);
    for (int i = 0; i < 512; i++)
        if (s_views[i].addr == addr) { len = s_views[i].len; s_views[i].addr = NULL; break; }
    pthread_mutex_unlock(&s_views_lock);
    return len;
}

/* An unnamed file descriptor that ftruncate and mmap both accept. Linux has
 * memfd_create for this; elsewhere an immediately-unlinked temp file does. */
static int anon_map_fd(const char *name)
{
#if defined(__APPLE__)
    /* The name lives only between shm_open and shm_unlink, but every process counts from 1: two games started in the
     * same instant asked for the same name and one failed. The process id makes the name ours; a name still taken
     * (a crashed run's leftover) is skipped. macOS allows 31 characters. */
    static volatile LONG map_counter = 0;
    char shm_name[32];
    const char *base = name ? name : "xbox_map";
    for (int tries = 0; tries < 64; tries++) {
        LONG seq = InterlockedIncrement(&map_counter);
        snprintf(shm_name, sizeof(shm_name), "/%.12s_%d_%ld", base, (int)getpid(), (long)seq);
        int fd = shm_open(shm_name, O_CREAT | O_RDWR | O_EXCL, 0600);
        if (fd >= 0) {
            shm_unlink(shm_name);
            return fd;
        }
        if (errno != EEXIST)
            return -1;
    }
    return -1;
#else
    return memfd_create(name ? name : "xbox_map", 0);
#endif
}

HANDLE CreateFileMappingA(HANDLE file, LPSECURITY_ATTRIBUTES sa, DWORD protect,
                          DWORD maxSizeHigh, DWORD maxSizeLow, LPCSTR name)
{
    (void)file; (void)sa; (void)protect;
    SIZE_T size = ((SIZE_T)maxSizeHigh << 32) | maxSizeLow;
    if (size == 0) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }

    int fd = anon_map_fd(name);
    if (fd < 0) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }

    w32_object *o = obj_alloc(K_FILEMAP);
    o->fd       = fd;
    o->map_size = size;
    return (HANDLE)o;
}

HANDLE CreateFileMappingW(HANDLE file, LPSECURITY_ATTRIBUTES sa, DWORD protect,
                          DWORD maxSizeHigh, DWORD maxSizeLow, LPCWSTR name)
{
    (void)name;
    return CreateFileMappingA(file, sa, protect, maxSizeHigh, maxSizeLow, NULL);
}

LPVOID MapViewOfFileEx(HANDLE mapping, DWORD access, DWORD offHigh, DWORD offLow,
                       SIZE_T count, LPVOID baseAddr)
{
    w32_object *o = lookup_kind(mapping, K_FILEMAP);
    if (!o) return NULL;

    off_t  off = ((off_t)offHigh << 32) | offLow;
    SIZE_T len = count ? count : (o->map_size - (SIZE_T)off);
    int prot   = PROT_READ | ((access != FILE_MAP_READ) ? PROT_WRITE : 0);
    int flags  = MAP_SHARED;

    /* Win32 MapViewOfFileEx *fails* when the requested address is unavailable.
     * Plain MAP_FIXED does the opposite: it silently unmaps whatever is there
     * and succeeds. The Xbox memory model asks for 28 mirror views at computed
     * addresses, so with a base the OS chose rather than one we picked, that
     * difference is the process quietly destroying its own libraries and heap
     * and dying somewhere unrelated a moment later. */
    if (baseAddr) {
#if defined(MAP_FIXED_NOREPLACE)
        flags |= MAP_FIXED_NOREPLACE;
#elif defined(__APPLE__)
        /* Darwin has no MAP_FIXED_NOREPLACE. Claim the range first with
         * mach_vm_map(VM_FLAGS_FIXED), which refuses rather than displaces;
         * MAP_FIXED below can then only replace the placeholder we now own. */
        if (mach_map_fixed(baseAddr, len, PROT_READ | PROT_WRITE) == MAP_FAILED) {
            SetLastError(ERROR_INVALID_ADDRESS);
            return NULL;
        }
        flags |= MAP_FIXED;
#else
        flags |= MAP_FIXED;
#endif
    }

    void *p = mmap(baseAddr, len, prot, flags, o->fd, off);
    if (p == MAP_FAILED) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    if (baseAddr && p != baseAddr) {
        /* MAP_FIXED_NOREPLACE hands back a different address instead of
         * failing on some kernels; treat that as the refusal it means. */
        munmap(p, len);
        SetLastError(ERROR_INVALID_ADDRESS);
        return NULL;
    }
    view_register(p, len);
    return p;
}

LPVOID MapViewOfFile(HANDLE mapping, DWORD access, DWORD offHigh, DWORD offLow, SIZE_T count)
{
    return MapViewOfFileEx(mapping, access, offHigh, offLow, count, NULL);
}

BOOL UnmapViewOfFile(LPCVOID baseAddr)
{
    size_t len = view_take(baseAddr);
    if (len == 0) return FALSE;
    return munmap((void *)baseAddr, len) == 0;
}


/* ===================================================================== */
/* VirtualQuery                                                           */
/* ===================================================================== */

/*
 * Answers from the view registry rather than from a constant.
 *
 * This used to report RegionSize 0x1000, MEM_COMMIT, PAGE_READWRITE and
 * AllocationBase NULL for every address it was handed, mapped or not. Four
 * kernel entry points are built on it, and one of them chooses a deallocator
 * with it: MmFreeContiguousMemory frees via VirtualFree only when
 * AllocationBase equals the pointer, so a hardcoded NULL sent every
 * contiguous buffer -- all of which come from VirtualAlloc, i.e. mmap -- to
 * _aligned_free, which is free(). The allocator aborts on the foreign
 * pointer. MmQueryAllocationSize answered 0x1000 for everything and
 * NtQueryVirtualMemory called unmapped addresses committed and readable.
 *
 * Everything the shim maps -- VirtualAlloc and MapViewOfFileEx alike -- is in
 * the registry, so it can answer for exactly the memory it owns and say
 * MEM_FREE for the rest. Saying MEM_FREE for an address it did not map is the
 * honest answer: a host heap pointer is not a Win32 reservation, and the
 * callers that branch on this want to know which allocator owns the pointer.
 */
SIZE_T VirtualQuery(LPCVOID address, PMEMORY_BASIC_INFORMATION buffer, SIZE_T length)
{
    if (!buffer || length < sizeof(*buffer)) return 0;
    memset(buffer, 0, sizeof(*buffer));

    void  *base = NULL;
    size_t len  = 0;

    if (!view_lookup(address, &base, &len)) {
        /* Not ours. Report it free rather than inventing a committed page. */
        buffer->BaseAddress    = (PVOID)address;
        buffer->AllocationBase = NULL;
        buffer->RegionSize     = 0;
        buffer->State          = MEM_FREE;
        buffer->Protect        = PAGE_NOACCESS;
        buffer->Type           = 0;
        return sizeof(*buffer);
    }

    buffer->BaseAddress      = (PVOID)address;
    buffer->AllocationBase   = base;
    buffer->AllocationProtect = PAGE_READWRITE;
    /* From the queried address to the end of the region, which is what Win32
     * reports and what callers sizing a copy out of it depend on. */
    buffer->RegionSize       = len - (size_t)((uintptr_t)address - (uintptr_t)base);
    buffer->State            = MEM_COMMIT;
    buffer->Protect          = PAGE_READWRITE;
    buffer->Type             = MEM_PRIVATE;
    return sizeof(*buffer);
}

BOOL GlobalMemoryStatusEx(LPMEMORYSTATUSEX b)
{
    if (!b) return FALSE;
#if   defined(__APPLE__)
    /* Darwin has no sysinfo(2): physical memory comes from sysctl hw.memsize,
     * swap from vm.swapusage, the free page count from the Mach VM statistics. */
    uint64_t memsize = 0;
    size_t   len     = sizeof(memsize);
    int oid_memsize[] = { CTL_HW, HW_MEMSIZE };
    if (sysctl(oid_memsize, 2, &memsize, &len, NULL, 0) != 0) return FALSE;

    /* mach_host_self() adds a user reference to the host port's send right on every call: dropped again here,
     * so a title polling its memory statistics does not count the name's references up. */
    mach_port_t host = mach_host_self();
    vm_size_t page = 0;
    if (host_page_size(host, &page) != KERN_SUCCESS) page = 4096;

    vm_statistics64_data_t vm;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    ULONGLONG avail = 0;
    if (host_statistics64(host, HOST_VM_INFO64,
                          (host_info64_t)&vm, &count) == KERN_SUCCESS)
        avail = ((ULONGLONG)vm.free_count + vm.inactive_count) * (ULONGLONG)page;
    mach_port_deallocate(mach_task_self(), host);

    struct xsw_usage swap;
    len = sizeof(swap);
    int oid_swapusage[] = { CTL_VM, VM_SWAPUSAGE };
    if (sysctl(oid_swapusage, 2, &swap, &len, NULL, 0) != 0)
        memset(&swap, 0, sizeof(swap));

    b->ullTotalPhys     = (ULONGLONG)memsize;
    b->ullAvailPhys     = avail;
    b->ullTotalPageFile = b->ullTotalPhys + (ULONGLONG)swap.xsu_total;
    b->ullAvailPageFile = b->ullAvailPhys + (ULONGLONG)swap.xsu_avail;
#else
    struct sysinfo si;
    if (sysinfo(&si) != 0) return FALSE;

    ULONGLONG unit = si.mem_unit ? si.mem_unit : 1;
    b->ullTotalPhys     = (ULONGLONG)si.totalram  * unit;
    b->ullAvailPhys     = (ULONGLONG)si.freeram   * unit;
    b->ullTotalPageFile = b->ullTotalPhys + (ULONGLONG)si.totalswap * unit;
    b->ullAvailPageFile = b->ullAvailPhys + (ULONGLONG)si.freeswap  * unit;
#endif
    b->ullTotalVirtual  = b->ullTotalPhys;
    b->ullAvailVirtual  = b->ullAvailPhys;
    b->ullAvailExtendedVirtual = 0;
    b->dwMemoryLoad = b->ullTotalPhys
        ? (DWORD)(100 - (b->ullAvailPhys * 100 / b->ullTotalPhys)) : 0;
    return TRUE;
}

/* ===================================================================== */
/* Aligned allocation                                                     */
/* ===================================================================== */

void *_aligned_malloc(SIZE_T size, SIZE_T alignment)
{
    if (alignment < sizeof(void *)) alignment = sizeof(void *);
    /* round alignment up to a power of two */
    SIZE_T a = sizeof(void *);
    while (a < alignment) a <<= 1;
    void *p = NULL;
    if (posix_memalign(&p, a, size ? size : 1) != 0) return NULL;
    return p;
}

void _aligned_free(void *ptr) { free(ptr); }

/* ===================================================================== */
/* Case-insensitive string compare                                        */
/* ===================================================================== */

int _stricmp(const char *a, const char *b)            { return strcasecmp(a, b); }
int _strnicmp(const char *a, const char *b, SIZE_T n) { return strncasecmp(a, b, n); }

/* ===================================================================== */
/* Wide-string helpers (16-bit Xbox WCHAR)                                */
/* ===================================================================== */

SIZE_T xbox_wcslen(const WCHAR *s)
{
    SIZE_T n = 0;
    if (s) while (s[n]) n++;
    return n;
}

int xbox_wcsncmp(const WCHAR *a, const WCHAR *b, SIZE_T n)
{
    for (SIZE_T i = 0; i < n; i++) {
        if (a[i] != b[i]) return (int)a[i] - (int)b[i];
        if (a[i] == 0)    return 0;
    }
    return 0;
}

WCHAR *xbox_wcscat(WCHAR *dst, const WCHAR *src)
{
    SIZE_T d = xbox_wcslen(dst), i = 0;
    while (src[i]) { dst[d + i] = src[i]; i++; }
    dst[d + i] = 0;
    return dst;
}

WCHAR *xbox_wcscpy(WCHAR *dst, const WCHAR *src)
{
    SIZE_T i = 0;
    while (src[i]) { dst[i] = src[i]; i++; }
    dst[i] = 0;
    return dst;
}

/* ===================================================================== */
/* Time conversion                                                        */
/* ===================================================================== */


BOOL SystemTimeToFileTime(const SYSTEMTIME *st, LPFILETIME ft)
{
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = st->wYear - 1900;
    tm.tm_mon  = st->wMonth - 1;
    tm.tm_mday = st->wDay;
    tm.tm_hour = st->wHour;
    tm.tm_min  = st->wMinute;
    tm.tm_sec  = st->wSecond;
    time_t t = timegm(&tm);
    ULONGLONG ticks = FILETIME_EPOCH_DIFF
                    + (ULONGLONG)t * 10000000ULL
                    + (ULONGLONG)st->wMilliseconds * 10000ULL;
    ft->dwLowDateTime  = (DWORD)(ticks & 0xFFFFFFFFULL);
    ft->dwHighDateTime = (DWORD)(ticks >> 32);
    return TRUE;
}

BOOL FileTimeToSystemTime(const FILETIME *ft, LPSYSTEMTIME st)
{
    ULONGLONG ticks = ((ULONGLONG)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    if (ticks < FILETIME_EPOCH_DIFF) { memset(st, 0, sizeof(*st)); return FALSE; }
    ULONGLONG since = ticks - FILETIME_EPOCH_DIFF;
    time_t t = (time_t)(since / 10000000ULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    fill_systemtime(st, &tm, (long)((since % 10000000ULL) * 100ULL));
    return TRUE;
}

/* ===================================================================== */
/* Exception handling (compile-shim -- SEH not yet emulated on Linux)     */
/* ===================================================================== */

VOID RtlUnwind(PVOID TargetFrame, PVOID TargetIp,
               PEXCEPTION_RECORD ExceptionRecord, PVOID ReturnValue)
{
    (void)TargetFrame; (void)TargetIp; (void)ExceptionRecord; (void)ReturnValue;
    /* TODO: Windows SEH unwinding is not yet emulated on Linux. */
}

VOID RaiseException(DWORD code, DWORD flags, DWORD nargs, const ULONG_PTR *args)
{
    (void)flags; (void)nargs; (void)args;
    fprintf(stderr, "[win32_compat] RaiseException(0x%08X): SEH not emulated\n", code);
    /* TODO: on Windows this does not return; SEH dispatch unimplemented. */
}

PVOID AddVectoredExceptionHandler(ULONG First, PVECTORED_EXCEPTION_HANDLER Handler)
{ (void)First; (void)Handler; return NULL; }   /* TODO: wire to sigaction */
ULONG RemoveVectoredExceptionHandler(PVOID h) { (void)h; return 1; }

#endif /* !_WIN32 */
