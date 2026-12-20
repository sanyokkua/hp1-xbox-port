/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * diag.c -- runtime diagnostics the lifted code calls: an indirect call that found no function, a call through a
 * pointer that is not code, an instruction the lifter could not translate. Shared by every game of this repo. */
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "diag_logic.h"

#if defined(__GNUC__) || defined(__clang__)
#define DIAG_TLS __thread
#else
#define DIAG_TLS _Thread_local
#endif
extern DIAG_TLS uint32_t g_esp;     /* the guest esp at the failed call (the macros keep it in the global there) */
extern ptrdiff_t g_xbox_mem_offset;
extern uint32_t g_xbox_code_lo, g_xbox_code_hi;
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;

static pthread_mutex_t s_diag_lock = PTHREAD_MUTEX_INITIALIZER;

size_t xbox_GetMappedSize(void);

/* A guest word, or 0 outside guest RAM. */
static uint32_t guest_word(uint32_t va)
{
    if (va < 0x10000u || (va & 3) || (uint64_t)va + 4 > (uint64_t)xbox_GetMappedSize())
        return 0;
    return *(const uint32_t *)((uintptr_t)g_xbox_mem_offset + va);
}

/* Where the failed call came from. A call pushed its return address before the lookup, so it is on top of the
 * stack: the call instruction ends there. A jmp through a pointer pushes nothing: the top word is then whatever the
 * jumping function left there (often its own return address). The next code addresses on the stack are the callers
 * further out (or stale words). */
static uint32_t print_site(void)
{
    uint32_t esp = g_esp, ret = guest_word(esp);
    int shown = 0;

    fprintf(stderr, "  call site: guest return address 0x%08X (top of stack, esp 0x%08X); callers:", ret, esp);
    for (uint32_t i = 1; i < 256 && shown < 4; i++) {
        uint32_t w = guest_word(esp + i * 4);
        if (w > g_xbox_code_lo && w < g_xbox_code_hi) {
            fprintf(stderr, " 0x%08X", w);
            shown++;
        }
    }
    fprintf(stderr, "\n");
    return ret;
}

#define DIAG_SITES 4096
static DiagSite s_fail[DIAG_SITES], s_not_code[DIAG_SITES];
static unsigned s_fail_used, s_not_code_used;
static uint64_t s_fail_more, s_not_code_more;      /* hits of sites past a full table */

/* Count one hit of (va, the call's return address); 1 when this hit is reported (1st, 10th, 100th ...). */
static int count_site(DiagSite *t, unsigned *used, uint64_t *more, uint32_t va, uint64_t *hits)
{
    DiagSite *s = diag_site(t, DIAG_SITES, used, va, guest_word(g_esp));

    *hits = s ? ++s->hits : ++*more;
    return diag_report_hit(*hits);
}

/* An indirect call whose target is code but no lifted function. Skipped; reported per target and call site at the
 * 1st, 10th, 100th ... hit. */
void recomp_icall_fail_log(uint32_t va)
{
    uint64_t hits;

    pthread_mutex_lock(&s_diag_lock);
    if (count_site(s_fail, &s_fail_used, &s_fail_more, va, &hits)) {
        fprintf(stderr, "[ICALL] Failed to resolve VA 0x%08X (total calls: %llu, hit %llu of this site)\n", va,
                (unsigned long long)g_icall_count, (unsigned long long)hits);
        print_site();
        fprintf(stderr, "  Recent ICALL targets:\n");
        for (int i = 0; i < 16; i++) {
            uint32_t t = g_icall_trace[(g_icall_trace_idx - 16 + i) & 15];
            if (t)
                fprintf(stderr, "    [%2d] 0x%08X\n", i, t);
        }
        fflush(stderr);
    }
    pthread_mutex_unlock(&s_diag_lock);
}

/* A call through a pointer that is not code. Skipped; reported per target and call site at the 1st, 10th, 100th
 * ... hit. */
void recomp_icall_not_code_log(uint32_t va)
{
    uint64_t hits;

    pthread_mutex_lock(&s_diag_lock);
    if (count_site(s_not_code, &s_not_code_used, &s_not_code_more, va, &hits)) {
        fprintf(stderr, "[ICALL] target 0x%08X is not code -- skipped %llu time(s) from this site (null or wild "
                        "function pointer, at call #%llu)\n", va, (unsigned long long)hits,
                (unsigned long long)g_icall_count);
        print_site();
        fflush(stderr);
    }
    pthread_mutex_unlock(&s_diag_lock);
}

/* A guest divide that would raise #DE on x86 (zero divisor, quotient too large). Reported per site at its 1st,
 * 10th, 100th ... hit, with RECOMP_UNIMPL_TRAP=1 stopping there as for an untranslated instruction. */
void recomp_div_fault(uint32_t va)
{
    static DiagSite sites[DIAG_SITES];
    static unsigned used;
    static uint64_t more;
    DiagSite *s;
    uint64_t hits;
    const char *t = getenv("RECOMP_UNIMPL_TRAP");
    int trap = t && *t && *t != '0';

    pthread_mutex_lock(&s_diag_lock);
    s = diag_site(sites, DIAG_SITES, &used, va, 0);
    hits = s ? ++s->hits : ++more;
    if (diag_report_hit(hits) || trap) {
        fprintf(stderr, "[DIV] divide error (#DE on the console) at 0x%08X, hit %llu%s: zero divisor (went on "
                        "with quotient 0) or quotient overflow (went on with its low bits)\n", va, (unsigned long long)hits,
                s ? "" : " of sites past the table");
        fflush(stderr);
    }
    pthread_mutex_unlock(&s_diag_lock);
    if (trap)
        abort();
}

/* The lifter marks instructions it cannot translate; they run as no-ops. Each site is reported at its 1st, 10th,
 * 100th ... hit (the first hits of boot no longer hide a site reached later). RECOMP_UNIMPL_TRAP=1 aborts at the
 * first. */
void recomp_unimpl(const char *text, uint32_t va)
{
    static DiagSite sites[DIAG_SITES];
    static unsigned used;
    static uint64_t more;
    static int trap = -1;
    DiagSite *s;
    uint64_t hits;

    pthread_mutex_lock(&s_diag_lock);
    if (trap < 0) {
        const char *t = getenv("RECOMP_UNIMPL_TRAP");
        trap = t && *t && *t != '0';
    }
    s = diag_site(sites, DIAG_SITES, &used, va, 0);
    hits = s ? ++s->hits : ++more;
    if (diag_report_hit(hits) || trap) {
        fprintf(stderr, "[UNIMPL] untranslated instruction REACHED: `%s` at 0x%08X, hit %llu%s (a no-op; set "
                        "RECOMP_UNIMPL_TRAP=1 to stop here)\n", text, va, (unsigned long long)hits,
                s ? "" : " of sites past the table");
        fflush(stderr);
    }
    pthread_mutex_unlock(&s_diag_lock);
    if (trap)
        abort();
}
