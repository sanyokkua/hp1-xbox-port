/* SPDX-License-Identifier: MIT */
/* kernel_file_activity.c - see kernel_file_activity.h. */
#include "kernel_file_activity.h"

#include <pthread.h>
#include <time.h>

#define MAX_WRITERS 1024   /* far above what a title keeps open for writing */

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static void *s_writers[MAX_WRITERS];
static int s_nwriters;
static long long s_last_us;

static long long clock_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

void xbox_file_note_activity(void)
{
    long long t = clock_us();
    pthread_mutex_lock(&s_lock);
    s_last_us = t;
    pthread_mutex_unlock(&s_lock);
}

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

int xbox_file_wait_quiet(int quiet_ms, int cap_ms)
{
    long long start = clock_us();
    for (;;) {
        long long now = clock_us(), last = xbox_file_last_activity_us();
        struct timespec nap = { 0, 5 * 1000000 };
        /* quiet = no create, truncate, write, set-information or writer close for quiet_ms. A writer handle that
         * stays open without writing (a profile kept open read-write) does not hold the quit up. */
        if (!last || now - last >= (long long)quiet_ms * 1000)
            return 1;
        if (now - start >= (long long)cap_ms * 1000)
            return 0;
        nanosleep(&nap, NULL);
    }
}

int xbox_file_wait_quiet_writers(int quiet_ms, int cap_ms, int hard_cap_ms)
{
    long long start = clock_us();
    int quiet = xbox_file_wait_quiet(quiet_ms, cap_ms);
    while (!quiet && xbox_file_writers_open() > 0) {
        long long left = (long long)hard_cap_ms - (clock_us() - start) / 1000;
        if (left <= 0)
            break;
        quiet = xbox_file_wait_quiet(quiet_ms, left < 500 ? (int)left : 500);
    }
    return quiet;
}
