/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * host_fiber.c -- see host_fiber.h. */
#define _XOPEN_SOURCE 600
#define _DARWIN_C_SOURCE 1   /* MAP_ANON next to _XOPEN_SOURCE */
#include "host_fiber.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <ucontext.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"   /* ucontext: deprecated on macOS, still supported */

#define FIBER_MAX   64
#define FIBER_STACK (8u << 20)   /* reserved, touched on use; the guest threads' own C stacks are 512 KB */
#define FIBER_GUARD (16u << 10)  /* one inaccessible page under each stack */

typedef struct {
    uint32_t key;                /* the guest fiber's address; 0: free slot */
    ucontext_t ctx;
    void *map;                   /* the C stack with its guard (NULL: a thread's own context) */
    void (*entry)(uint32_t);
    uint32_t arg;
} Fiber;

static Fiber s_fib[FIBER_MAX];
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;

static Fiber *find(uint32_t key)
{
    for (int i = 0; i < FIBER_MAX; i++)
        if (s_fib[i].key == key)
            return &s_fib[i];
    return NULL;
}

static Fiber *take(uint32_t key)
{
    Fiber *f = find(0);
    if (f) {
        f->key = key;
        f->map = NULL;
        f->entry = NULL;
    }
    return f;
}

/* makecontext passes ints; the slot index fits one. */
static void trampoline(int slot)
{
    Fiber *f = &s_fib[slot];
    f->entry(f->arg);
    fprintf(stderr, "[fiber] fiber 0x%08X returned from its start routine\n", f->key);
    abort();
}

int host_fiber_switch(uint32_t from, uint32_t to, void (*entry)(uint32_t arg), uint32_t arg)
{
    Fiber *a, *b;

    if (from == to)
        return 0;
    pthread_mutex_lock(&s_lock);
    a = find(from);
    if (!a && !(a = take(from)))
        goto full;
    b = find(to);
    if (!b) {
        void *map;
        if (!(b = take(to)))
            goto full;
        map = mmap(NULL, FIBER_STACK + FIBER_GUARD, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (map == MAP_FAILED) {
            b->key = 0;
            goto full;
        }
        mprotect(map, FIBER_GUARD, PROT_NONE);
        b->map = map;
        b->entry = entry;
        b->arg = arg;
        getcontext(&b->ctx);
        b->ctx.uc_stack.ss_sp = (char *)map + FIBER_GUARD;
        b->ctx.uc_stack.ss_size = FIBER_STACK;
        b->ctx.uc_link = NULL;
        makecontext(&b->ctx, (void (*)(void))trampoline, 1, (int)(b - s_fib));
    }
    pthread_mutex_unlock(&s_lock);
    /* The slots do not move, and only the running fiber touches its own context. */
    swapcontext(&a->ctx, &b->ctx);
    if (!a->map) {               /* a thread's own context runs again: its slot is free until it switches away again */
        pthread_mutex_lock(&s_lock);
        a->key = 0;
        pthread_mutex_unlock(&s_lock);
    }
    return 0;
full:
    pthread_mutex_unlock(&s_lock);
    fprintf(stderr, "[fiber] cannot switch 0x%08X -> 0x%08X: no slot or stack\n", from, to);
    return -1;
}

void host_fiber_forget(uint32_t key)
{
    Fiber *f;

    if (!key)
        return;
    pthread_mutex_lock(&s_lock);
    f = find(key);
    if (f) {
        if (f->map)
            munmap(f->map, FIBER_STACK + FIBER_GUARD);
        f->map = NULL;
        f->key = 0;
    }
    pthread_mutex_unlock(&s_lock);
}

int host_fiber_count(void)
{
    int n = 0;
    pthread_mutex_lock(&s_lock);
    for (int i = 0; i < FIBER_MAX; i++)
        n += s_fib[i].key != 0;
    pthread_mutex_unlock(&s_lock);
    return n;
}
