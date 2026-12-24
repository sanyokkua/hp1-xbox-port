/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors */
/* RtlUnwind (312) through the kernel bridge: a lifted handler runs, one with no lifted code is skipped and named in the
 * log, once per address however often it is met. Guest memory is a stand-in buffer. */
#include "kernel.h"
#include "xbox_memory_layout.h"   /* the guest registers (g_esp, g_fs_base) */

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef void (*recomp_func_t)(void);
extern recomp_func_t recomp_lookup_kernel(uint32_t xbox_va);
extern ptrdiff_t g_xbox_mem_offset;

enum { THUNK_VA = 0x10000, TIB_VA = 0x20000, RECORD_VA = 0x30000,
       FRAMES = XBOX_STACK_BASE + 0x1000, STACK_VA = XBOX_STACK_BASE + 0x800,
       LIFTED = 0x00111110, NOT_LIFTED = 0x00222220, NOT_LIFTED_2 = 0x00333330 };

static uint8_t *mem;
#define G32(va) (*(uint32_t *)(mem + (va)))

static int ran, fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void handler(void) { ran++; g_esp += 4; }     /* its ret */
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { return xbox_va == LIFTED ? handler : NULL; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }

/* unwinds a chain of three handlers down to the frame after them */
static void unwind_at(uint32_t tib, uint32_t frames, uint32_t stack, uint32_t record,
                      uint32_t h0, uint32_t h1, uint32_t h2)
{
    const uint32_t h[3] = { h0, h1, h2 };
    uint32_t target = frames + 3 * 0x20;
    for (int i = 0; i < 3; i++) {
        G32(frames + 0x20 * i) = frames + 0x20 * (i + 1);
        G32(frames + 0x20 * i + 4) = h[i];
    }
    G32(tib) = frames;
    G32(stack) = 0xBEEF0001u;
    G32(stack + 4) = target;
    G32(stack + 8) = 0;
    G32(stack + 12) = record;
    G32(stack + 16) = 0;
    g_esp = stack;
    recomp_lookup_kernel(G32(THUNK_VA))();
    CHECK(G32(tib) == target && g_esp == stack + 20);
}

static void unwind(uint32_t h0, uint32_t h1, uint32_t h2)
{
    unwind_at(TIB_VA, FRAMES, STACK_VA, RECORD_VA, h0, h1, h2);
}

/* THREADS threads unwind over the same ADDRS handlers at once, more than the table of named ones holds */
enum { THREADS = 8, ADDRS = 48, BASE = 0x00500000 };
static _Atomic int s_ready;
static void *unwinder(void *arg)
{
    uint32_t t = (uint32_t)(uintptr_t)arg, at = 0x4000u * (t + 1);
    g_fs_base = TIB_VA + 0x100u * (t + 1);
    s_ready++;
    while (s_ready < THREADS)
        ;
    for (uint32_t i = 0; i < ADDRS; i++)
        unwind_at(TIB_VA + 0x100u * (t + 1), FRAMES + at, STACK_VA + at, RECORD_VA + 0x100u * (t + 1),
                  BASE + 16 * i, BASE + 16 * i, BASE + 16 * i);
    return NULL;
}

static int count(const char *text, const char *what)
{
    int n = 0;
    for (; (text = strstr(text, what)); text += strlen(what))
        n++;
    return n;
}

int main(void)
{
    static char log[65536];
    pthread_t th[THREADS];
    FILE *f = tmpfile();
    int err = dup(2);
    size_t n;

    mem = VirtualAlloc(NULL, 16 * 1024 * 1024, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem || !f)
        return 1;
    g_xbox_mem_offset = (ptrdiff_t)mem;
    g_fs_base = TIB_VA;
    G32(THUNK_VA) = 0x80000000u | 312;
    xbox_kernel_set_thunk_address(THUNK_VA, 1);
    xbox_kernel_bridge_init();

    fflush(stderr);
    dup2(fileno(f), 2);
    unwind(LIFTED, NOT_LIFTED, LIFTED);
    unwind(NOT_LIFTED, NOT_LIFTED_2, NOT_LIFTED);
    unwind(NOT_LIFTED_2, NOT_LIFTED, LIFTED);
    fflush(stderr);
    dup2(err, 2);
    rewind(f);
    n = fread(log, 1, sizeof log - 1, f);
    log[n] = 0;

    CHECK(ran == 3);
    CHECK(count(log, "RtlUnwind") == 2);
    CHECK(count(log, "0x00222220") == 1 && count(log, "0x00333330") == 1);

    /* the threads: each address at most once, and never more than the table holds (2 are in it) */
    f = tmpfile();
    if (!f)
        return 1;
    dup2(fileno(f), 2);
    for (int i = 0; i < THREADS; i++)
        pthread_create(&th[i], NULL, unwinder, (void *)(uintptr_t)i);
    for (int i = 0; i < THREADS; i++)
        pthread_join(th[i], NULL);
    fflush(stderr);
    dup2(err, 2);
    rewind(f);
    n = fread(log, 1, sizeof log - 1, f);
    log[n] = 0;
    CHECK(count(log, "RtlUnwind") == 30);
    for (uint32_t i = 0; i < ADDRS; i++) {
        char va[16];
        snprintf(va, sizeof va, "0x%08X (", BASE + 16 * i);
        CHECK(count(log, va) <= 1);
    }
    printf("rtl_unwind: %d failed\n", fails);
    return fails != 0;
}
