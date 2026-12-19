/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * diag.c -- runtime diagnostics the lifted code calls: an indirect call that found no function, a call through a
 * pointer that is not code, an instruction the lifter could not translate. Shared by every game of this repo. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;

void recomp_icall_fail_log(uint32_t va)
{
    fprintf(stderr, "[ICALL] Failed to resolve VA 0x%08X (total calls: %llu)\n", va, (unsigned long long)g_icall_count);
    fprintf(stderr, "  Recent ICALL targets:\n");
    for (int i = 0; i < 16; i++) {
        uint32_t t = g_icall_trace[(g_icall_trace_idx - 16 + i) & 15];
        if (t)
            fprintf(stderr, "    [%2d] 0x%08X\n", i, t);
    }
    fflush(stderr);
}

/* A call through a pointer that is not code. Skipped; reported at the 1st, 10th, 100th ... hit of an address,
 * for at most 16 addresses. */
void recomp_icall_not_code_log(uint32_t va)
{
    static uint32_t seen[16];
    static uint64_t hits[16];
    static int used;
    int i;
    uint64_t n;

    for (i = 0; i < used && seen[i] != va; i++)
        ;
    if (i == used) {
        if (used == 16)
            return;
        seen[used] = va;
        hits[used++] = 0;
    }
    n = ++hits[i];
    while (n >= 10 && n % 10 == 0)
        n /= 10;
    if (n != 1)
        return;
    fprintf(stderr, "[ICALL] target 0x%08X is not code -- skipped %llu time(s) (null or wild function pointer, "
                    "at call #%llu)\n", va, (unsigned long long)hits[i], (unsigned long long)g_icall_count);
    fflush(stderr);
}

/* The lifter marks instructions it cannot translate; they run as no-ops. RECOMP_UNIMPL_TRAP=1 aborts at the first. */
void recomp_unimpl(const char *text, uint32_t va)
{
    static int printed;
    const char *t = getenv("RECOMP_UNIMPL_TRAP");
    int trap = t && *t && *t != '0';

    if (printed < 50 || trap) {
        printed++;
        fprintf(stderr, "[UNIMPL] untranslated instruction REACHED: `%s` at 0x%08X (a no-op; set "
                        "RECOMP_UNIMPL_TRAP=1 to stop here)\n", text, va);
        fflush(stderr);
    }
    if (trap)
        abort();
}
