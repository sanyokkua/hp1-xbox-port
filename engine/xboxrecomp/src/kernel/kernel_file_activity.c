/* SPDX-License-Identifier: MIT */
/* kernel_file_activity.c - see kernel_file_activity.h. */
#include "kernel_file_activity.h"

#include <pthread.h>
#include <time.h>

#define MAX_WRITERS 1024   /* far above what a title keeps open for writing */

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static void *s_writers[MAX_WRITERS];
static int s_nwriters;
static int s_writes_running;
static long long s_last_us;

static long long clock_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

void xbox_file_note_activity(void)
{
    pthread_mutex_lock(&s_lock);
    s_last_us = clock_us();   /* read under the lock: an older stamp never replaces a newer one */
    pthread_mutex_unlock(&s_lock);
}

static void note_write(int step)
{
    pthread_mutex_lock(&s_lock);
    s_writes_running += step;
    s_last_us = clock_us();
    pthread_mutex_unlock(&s_lock);
}

void xbox_file_note_write_begin(void) { note_write(1); }
void xbox_file_note_write_end(void) { note_write(-1); }

void xbox_file_note_open(void *handle, int writer)
{
    if (!writer || !handle)
        return;
    pthread_mutex_lock(&s_lock);
    if (s_nwriters < MAX_WRITERS)
        s_writers[s_nwriters++] = handle;
    s_last_us = clock_us();
    pthread_mutex_unlock(&s_lock);
}

void xbox_file_note_close(void *handle)
{
    pthread_mutex_lock(&s_lock);
    for (int i = 0; i < s_nwriters; i++)
        if (s_writers[i] == handle) {
            s_writers[i] = s_writers[--s_nwriters];
            s_last_us = clock_us();   /* the close is the end of a write */
            break;
        }
    pthread_mutex_unlock(&s_lock);
}

int xbox_file_writers_open(void)
{
    pthread_mutex_lock(&s_lock);
    int n = s_nwriters;
    pthread_mutex_unlock(&s_lock);
    return n;
}

long long xbox_file_last_activity_us(void)
{
    pthread_mutex_lock(&s_lock);
    long long t = s_last_us;
    pthread_mutex_unlock(&s_lock);
    return t;
}

/* One look at everything under one lock. Quiet = no write runs, and no create, truncate, write, set-information or
 * writer close for quiet_ms. A writer handle that stays open without writing (a profile kept open read-write) does not
 * hold the quit up. *saving: a write runs or a file is open for writing. */
static int look(int quiet_ms, int *saving)
{
    pthread_mutex_lock(&s_lock);
    int quiet = !s_writes_running && (!s_last_us || clock_us() - s_last_us >= (long long)quiet_ms * 1000);
    if (s_writes_running || s_nwriters)
        *saving = 1;
    pthread_mutex_unlock(&s_lock);
    return quiet;
}

/* Until quiet, at most cap_ms, or hard_cap_ms once a save was seen: it may close one file and open the next. */
static int wait_quiet(int quiet_ms, int cap_ms, int hard_cap_ms)
{
    long long start = clock_us();
    int saving = 0;
    while (!look(quiet_ms, &saving)) {
        struct timespec nap = { 0, 5 * 1000000 };
        if (clock_us() - start >= (long long)(saving ? hard_cap_ms : cap_ms) * 1000)
            return 0;
        nanosleep(&nap, NULL);
    }
    return 1;
}

int xbox_file_wait_quiet(int quiet_ms, int cap_ms)
{
    return wait_quiet(quiet_ms, cap_ms, cap_ms);
}

int xbox_file_wait_quiet_writers(int quiet_ms, int cap_ms, int hard_cap_ms)
{
    return wait_quiet(quiet_ms, cap_ms, hard_cap_ms);
}
