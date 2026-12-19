// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// Win32 priority -> Darwin QoS class (xboxrecomp/src/platform/darwin_qos.c), and that a thread really gets the class.
#include "darwin_qos.h"

#include <pthread.h>
#include <stdio.h>

static int fails;

#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);          \
            fails++;                                                     \
        }                                                                \
    } while (0)

static int is(int prio, qos_class_t want, int want_rel)
{
    qos_class_t c;
    int r = 99;
    xbox_qos_for_priority(prio, &c, &r);
    return c == want && r == want_rel;
}

static void *on_thread(void *arg)
{
    qos_class_t c = QOS_CLASS_UNSPECIFIED;
    int r = 99;
    int prio = *(int *)arg;
    int rc = xbox_apple_thread_qos(prio);
    pthread_get_qos_class_np(pthread_self(), &c, &r);
    *(int *)arg = rc == 0 && c == QOS_CLASS_USER_INITIATED && r == 0;
    return NULL;
}

int main(void)
{
    CHECK(is(15, QOS_CLASS_USER_INTERACTIVE, 0));      // TIME_CRITICAL
    CHECK(is(2, QOS_CLASS_USER_INTERACTIVE, 0));       // HIGHEST (the APU frame thread)
    CHECK(is(1, QOS_CLASS_USER_INTERACTIVE, 0));       // ABOVE_NORMAL
    CHECK(is(31, QOS_CLASS_USER_INTERACTIVE, 0));      // above TIME_CRITICAL
    CHECK(is(0, QOS_CLASS_USER_INTERACTIVE, -1));      // NORMAL: game threads
    CHECK(is(-1, QOS_CLASS_USER_INITIATED, 0));        // BELOW_NORMAL
    CHECK(is(-2, QOS_CLASS_USER_INITIATED, 0));        // LOWEST
    CHECK(is(-3, QOS_CLASS_UTILITY, 0));
    CHECK(is(-15, QOS_CLASS_UTILITY, 0));              // IDLE
    CHECK(is(-31, QOS_CLASS_UTILITY, 0));

    CHECK(xbox_qos_enabled_value(NULL) == 1);
    CHECK(xbox_qos_enabled_value("") == 1);
    CHECK(xbox_qos_enabled_value("1") == 1);
    CHECK(xbox_qos_enabled_value("0") == 0);
    CHECK(xbox_qos_enabled_value("00") == 1);          // only "0" exactly turns it off

    {
        pthread_t t;
        int arg = -1;                                   // BELOW_NORMAL -> user-initiated 0
        pthread_create(&t, NULL, on_thread, &arg);
        pthread_join(t, NULL);
        CHECK(arg == 1);
    }
    if (fails)
        return 1;
    printf("darwin_qos: OK\n");
    return 0;
}
