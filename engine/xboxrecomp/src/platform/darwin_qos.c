// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// darwin_qos.c: see darwin_qos.h.
#include "darwin_qos.h"

#if defined(__APPLE__)
#include <pthread.h>
#include <stdlib.h>

void xbox_qos_for_priority(int win32_priority, qos_class_t *cls, int *relative)
{
    *relative = 0;
    if (win32_priority >= 1) {
        *cls = QOS_CLASS_USER_INTERACTIVE;
    } else if (win32_priority == 0) {
        *cls = QOS_CLASS_USER_INTERACTIVE;
        *relative = -1;
    } else if (win32_priority >= -2) {
        *cls = QOS_CLASS_USER_INITIATED;
    } else {
        *cls = QOS_CLASS_UTILITY;
    }
}

int xbox_qos_enabled_value(const char *value)
{
    return !(value && value[0] == '0' && value[1] == 0);
}

static int s_enabled;
static pthread_once_t s_once = PTHREAD_ONCE_INIT;

static void read_switch(void)
{
    s_enabled = xbox_qos_enabled_value(getenv("RECOMP_QOS"));
}

int xbox_apple_thread_qos(int win32_priority)
{
    qos_class_t cls;
    int rel;
    pthread_once(&s_once, read_switch);
    if (!s_enabled)
        return 0;
    xbox_qos_for_priority(win32_priority, &cls, &rel);
    return pthread_set_qos_class_self_np(cls, rel);
}
#endif
