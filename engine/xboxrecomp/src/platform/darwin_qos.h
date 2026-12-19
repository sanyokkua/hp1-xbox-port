// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// darwin_qos.h: Darwin quality-of-service classes for Win32 thread priorities (Apple only).
//
// Apple Silicon schedules by QoS class: user-interactive and user-initiated threads go to the performance cores,
// utility and background ones may go to the efficiency cores. The map keeps audio (the APU frame thread asks for
// HIGHEST) above the game's NORMAL threads, and both off the efficiency cores:
//
//   ABOVE_NORMAL (1) .. TIME_CRITICAL (15) and above   user-interactive, relative 0
//   NORMAL (0)                                         user-interactive, relative -1
//   BELOW_NORMAL (-1), LOWEST (-2)                     user-initiated, relative 0
//   below LOWEST (-3 .. IDLE -15 and lower)            utility, relative 0
//
// A thread can only set its own class: the Win32 shim calls xbox_apple_thread_qos on the thread at its start and when it
// changes its own priority. RECOMP_QOS=0 leaves every thread at the default class.
#ifndef DARWIN_QOS_H
#define DARWIN_QOS_H

#if defined(__APPLE__)
#include <pthread/qos.h>

// The class and relative priority (0 .. -15) for a Win32 priority. Pure.
void xbox_qos_for_priority(int win32_priority, qos_class_t *cls, int *relative);

// RECOMP_QOS read once: 0 = leave classes alone. The value is parsed by xbox_qos_enabled_value (pure).
int xbox_qos_enabled_value(const char *value);

// The calling thread takes the class for that priority (unless RECOMP_QOS=0). Returns 0 on success or when off.
int xbox_apple_thread_qos(int win32_priority);
#endif

#endif
