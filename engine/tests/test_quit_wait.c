/* SPDX-License-Identifier: MIT */
/* Quit safety: the writer count and last-activity clock of kernel_file_activity.c, and the quit wait on them. */
#include "kernel_file_activity.h"

#include <pthread.h>
#include <stdio.h>
#include <time.h>

static int fails;

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void nap_ms(int ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000 };
    nanosleep(&ts, NULL);
}

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("FAIL %s\n", what);
        fails++;
    }
}

/* a save in progress: one write every 20 ms for 300 ms */
static void *writer_thread(void *arg)
{
    (void)arg;
    for (int i = 0; i < 15; i++) {
        xbox_file_note_activity();
        nap_ms(20);
    }
    return NULL;
}

/* one write that the disk holds up for 300 ms, with nothing else going on */
static void *slow_write_thread(void *arg)
{
    (void)arg;
    xbox_file_note_write_begin();
    nap_ms(300);
    xbox_file_note_write_end();
    return NULL;
}

/* 95 ms of writing in one file, 30 ms nothing, 120 ms in the next */
static void *two_file_thread(void *arg)
{
    int a, b;
    (void)arg;
    xbox_file_note_open(&a, 1);
    xbox_file_note_write_begin(); nap_ms(95); xbox_file_note_write_end();
    xbox_file_note_close(&a);
    nap_ms(30);
    xbox_file_note_open(&b, 1);
    xbox_file_note_write_begin(); nap_ms(120); xbox_file_note_write_end();
    xbox_file_note_close(&b);
    return NULL;
}

int main(void)
{
    int dummy_w, dummy_r, dummy_profile, quiet;
    long long t0, took;
    pthread_t th;

    /* nothing happened yet: quiet at once */
    t0 = now_ms();
    check(xbox_file_wait_quiet(50, 300) == 1 && now_ms() - t0 < 40, "idle start is quiet at once");

    /* a truncating create: +1 writer, clock stamped, the wait holds for the quiet time */
    xbox_file_note_open(&dummy_w, 1);
    check(xbox_file_writers_open() == 1, "writer counted on open");
    check(xbox_file_last_activity_us() > 0, "open stamps the clock");
    t0 = now_ms();
    quiet = xbox_file_wait_quiet(100, 1000);
    took = now_ms() - t0;
    check(quiet == 1 && took >= 90 && took < 400, "truncating create: wait lasts the quiet time");

    /* a read-only handle does not count, and closing it does not decrement */
    xbox_file_note_open(&dummy_r, 0);
    check(xbox_file_writers_open() == 1, "read handle not counted");
    xbox_file_note_close(&dummy_r);
    check(xbox_file_writers_open() == 1, "closing an uncounted handle does not decrement");

    /* writes keep coming: the wait runs until they stop, then the quiet time */
    pthread_create(&th, NULL, writer_thread, NULL);
    nap_ms(5);
    t0 = now_ms();
    quiet = xbox_file_wait_quiet(50, 2000);
    took = now_ms() - t0;
    pthread_join(th, NULL);
    check(quiet == 1 && took >= 280 && took < 800, "writes in progress: wait until they stop and are quiet");

    /* writes that never stop: the cap */
    pthread_create(&th, NULL, writer_thread, NULL);
    nap_ms(5);
    t0 = now_ms();
    quiet = xbox_file_wait_quiet(50, 150);
    took = now_ms() - t0;
    pthread_join(th, NULL);
    check(quiet == 0 && took >= 140 && took < 400, "busy past the cap: times out at the cap");

    /* a profile kept open read-write without writes costs only the quiet time, not the cap */
    xbox_file_note_open(&dummy_profile, 1);
    nap_ms(60);
    t0 = now_ms();
    quiet = xbox_file_wait_quiet(50, 2000);
    took = now_ms() - t0;
    check(quiet == 1 && took < 40, "idle open writer is quiet");
    xbox_file_note_close(&dummy_profile);

    /* closing the save's handle: counted down, and the close itself restarts the quiet time */
    xbox_file_note_close(&dummy_w);
    check(xbox_file_writers_open() == 0, "writer uncounted on close");
    xbox_file_note_close(&dummy_w);
    check(xbox_file_writers_open() == 0, "double close does not go negative");
    t0 = now_ms();
    quiet = xbox_file_wait_quiet(50, 300);
    took = now_ms() - t0;
    check(quiet == 1 && took >= 45 && took < 250, "closed: returned after the quiet time, before the cap");

    /* busy past the first cap with a writer open: keeps waiting until the save ends (300 ms of writes) */
    xbox_file_note_open(&dummy_w, 1);
    pthread_create(&th, NULL, writer_thread, NULL);
    nap_ms(5);
    t0 = now_ms();
    quiet = xbox_file_wait_quiet_writers(50, 100, 2000);
    took = now_ms() - t0;
    pthread_join(th, NULL);
    check(quiet == 1 && took >= 280 && took < 800, "writer open: waits past the first cap until the save ends");

    /* the hard cap still ends it */
    pthread_create(&th, NULL, writer_thread, NULL);
    nap_ms(5);
    t0 = now_ms();
    quiet = xbox_file_wait_quiet_writers(50, 60, 150);
    took = now_ms() - t0;
    pthread_join(th, NULL);
    check(quiet == 0 && took >= 140 && took < 400, "writer open: the hard cap ends the wait");
    xbox_file_note_close(&dummy_w);

    /* no writer open: stops at the first cap, as before */
    pthread_create(&th, NULL, writer_thread, NULL);
    nap_ms(5);
    t0 = now_ms();
    quiet = xbox_file_wait_quiet_writers(50, 100, 2000);
    took = now_ms() - t0;
    pthread_join(th, NULL);
    check(quiet == 0 && took >= 90 && took < 250, "no writer open: stops at the first cap");

    /* a write the disk holds up longer than the quiet time is not quiet: wait for its end, then the quiet time */
    nap_ms(60);
    pthread_create(&th, NULL, slow_write_thread, NULL);
    nap_ms(5);
    t0 = now_ms();
    quiet = xbox_file_wait_quiet(50, 2000);
    took = now_ms() - t0;
    pthread_join(th, NULL);
    check(quiet == 1 && took >= 330 && took < 800, "slow write: wait for its end and the quiet time");

    /* the same past the first cap, with no writer handle counted: goes on to the hard cap */
    pthread_create(&th, NULL, slow_write_thread, NULL);
    nap_ms(5);
    t0 = now_ms();
    quiet = xbox_file_wait_quiet_writers(50, 100, 2000);
    took = now_ms() - t0;
    pthread_join(th, NULL);
    check(quiet == 1 && took >= 330 && took < 800, "slow write: waits past the first cap until it ends");

    /* a save in two files: the first closes near the first cap, the second opens 30 ms later. The wait sees both out. */
    nap_ms(60);
    pthread_create(&th, NULL, two_file_thread, NULL);
    nap_ms(5);
    t0 = now_ms();
    quiet = xbox_file_wait_quiet_writers(50, 100, 2000);
    took = now_ms() - t0;
    pthread_join(th, NULL);
    check(quiet == 1 && took >= 270 && took < 800, "two files: waits past the gap between them");

    /* two at once: both must end */
    { pthread_t th2;
      pthread_create(&th, NULL, slow_write_thread, NULL);
      nap_ms(100);
      pthread_create(&th2, NULL, slow_write_thread, NULL);
      t0 = now_ms();
      quiet = xbox_file_wait_quiet(50, 2000);
      took = now_ms() - t0;
      pthread_join(th, NULL); pthread_join(th2, NULL); }
    check(quiet == 1 && took >= 330 && took < 800, "two slow writes: wait for the last one");

    puts(fails ? "quit_wait: FAILED" : "quit_wait: ok");
    return fails ? 1 : 0;
}
