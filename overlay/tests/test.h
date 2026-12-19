// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// A tiny test helper: CHECK(cond) counts failures and keeps going; TEST_RESULT() is main's return value.
#ifndef OVERLAY_TEST_H
#define OVERLAY_TEST_H

#include <cstdio>

static int g_checks = 0, g_failures = 0;
#define CHECK(cond)                                                                   \
  do {                                                                                \
    g_checks++;                                                                       \
    if (!(cond)) { g_failures++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
  } while (0)
#define TEST_RESULT()                                                                 \
  (std::printf("%d checks, %d failed\n", g_checks, g_failures), g_failures ? 1 : 0)

#endif
