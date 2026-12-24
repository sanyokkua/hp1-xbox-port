/* SPDX-License-Identifier: MIT */
/* Unit tests for the runtime header the lifted code includes (xboxrecomp/templates/runtime/recomp_types.h):
 * the x87 stack accessors, the lock-prefixed read-modify-writes (misaligned addresses included), the spin hint and
 * preemption point, the device-aware memory accesses, the leaf register accessors, the indirect-call failure sync,
 * the ABI check and SSE_CVT_F2I. Expected values follow the Intel SDM descriptions of the instructions, not runs of
 * x86 code. Compiled as generated code (RECOMP_GENERATED_CODE) with the ABI check on. */
#define RECOMP_GENERATED_CODE 1
#define RECOMP_ABI_CHECK 1
#include "recomp_types.h"

#include <fenv.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ---- what the runtime defines, as small stand-ins ---- */
RECOMP_TLS RecompCpu g_recomp_cpu;
ptrdiff_t g_xbox_mem_offset;
uint32_t g_xbox_code_lo = 0x00010000u, g_xbox_code_hi = 0x00020000u;
int g_force_return;
volatile uint32_t g_icall_trace[ICALL_TRACE_SIZE];
volatile uint32_t g_icall_trace_idx;
volatile uint64_t g_icall_count;

volatile int g_gil_contended;
volatile unsigned char g_recomp_unaligned_rmw_lock;
static int n_preempt, n_wake, n_yield;
void recomp_preempt(void) { n_preempt++; }
void recomp_spin_wake(void) { n_wake++; }
void recomp_spin_yield(void) { n_yield++; }

static int n_fail_log, n_not_code_log;
void recomp_icall_fail_log(uint32_t va) { (void)va; n_fail_log++; }
void recomp_icall_not_code_log(uint32_t va) { (void)va; n_not_code_log++; }

static void callee_ok(void) { g_esp += 4; }                       /* pops its return address */
static void callee_clobbers_esi(void) { g_esi ^= 0xFFu; g_esp += 4; }
static void callee_no_pop(void) { }                                /* epilogue never ran */
recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return 0; }
recomp_func_t recomp_lookup(uint32_t va)
{
    return va == 0x00011000u ? callee_ok : va == 0x00011100u ? callee_clobbers_esi
         : va == 0x00011200u ? callee_no_pop : 0;
}
recomp_func_t recomp_lookup_kernel(uint32_t va) { (void)va; return 0; }

static int n_abi_log;
static uint32_t abi_va, abi_esi0, abi_esp0;
void recomp_abi_violation_log(uint32_t va, uint32_t ebx0, uint32_t esi0, uint32_t edi0, uint32_t esp0)
{
    (void)ebx0; (void)edi0;
    n_abi_log++; abi_va = va; abi_esi0 = esi0; abi_esp0 = esp0;
}

/* Device stand-in: records the last access. */
static int n_mmio_rd, n_mmio_wr;
static uint32_t mmio_va, mmio_val;
static unsigned mmio_size;
uint32_t xbox_mmio_read(uint32_t va, unsigned size)
{
    n_mmio_rd++; mmio_va = va; mmio_size = size;
    return 0xA1B2C3D4u;
}
void xbox_mmio_write(uint32_t va, uint32_t val, unsigned size)
{
    n_mmio_wr++; mmio_va = va; mmio_val = val; mmio_size = size;
}

/* Guest RAM for the tests: guest VA 0x1000 is ram[0]. */
static _Alignas(64) uint8_t ram[0x2000];
#define RAM_VA 0x1000u
static void map_ram(void) { g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)ram - (ptrdiff_t)RAM_VA; }

/* ---- CR2-01 x87 stack accessors ---- */
static void *fp_base_of_thread(void *arg)
{
    (void)arg;
    recomp_fp_top_st(5);
    return recomp_fp_base();
}

static void test_x87_accessors(void)
{
    double *base = recomp_fp_base();
    void *other = NULL;
    pthread_t t;

    CHECK(base == &g_recomp_cpu.r_fp_stack[0]);
    recomp_fp_top_st(3);
    CHECK(g_recomp_cpu.r_fp_top == 3 && recomp_fp_top_ld() == 3);
    g_recomp_cpu.r_fp_top = 7;
    CHECK(recomp_fp_top_ld() == 7);
    base[2] = 1.5;
    CHECK(g_fp_stack[2] == 1.5);
    /* another thread has its own stack and top */
    pthread_create(&t, NULL, fp_base_of_thread, NULL);
    pthread_join(t, &other);
    CHECK(other != NULL && other != (void *)base);
    CHECK(recomp_fp_top_ld() == 7);
}

/* ---- CR2-03 lock xadd / lock cmpxchg (SDM: XADD returns the old value, memory = old + src mod 2^32;
 * CMPXCHG returns the old value, memory = src only when old == accumulator) ---- */
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static void test_atomics_at(unsigned off)
{
    uint8_t *p = ram + off;
    uintptr_t hp = (uintptr_t)p;
    int i, guard_ok = 1;

    memset(ram, 0x5A, 128);
    wr32(p, 0xFFFFFFFEu);
    CHECK(RECOMP_ATOMIC_ADD32(hp, 3u) == 0xFFFFFFFEu);          /* old value */
    CHECK(rd32(p) == 1u);                                       /* wraps mod 2^32 */
    CHECK(RECOMP_ATOMIC_ADD32(hp, 0x80000000u) == 1u && rd32(p) == 0x80000001u);
    CHECK(RECOMP_ATOMIC_CAS32(hp, 0x80000001u, 0x12345678u) == 0x80000001u);   /* match: stores */
    CHECK(rd32(p) == 0x12345678u);
    CHECK(RECOMP_ATOMIC_CAS32(hp, 0x11111111u, 0xDEADBEEFu) == 0x12345678u);   /* no match: keeps */
    CHECK(rd32(p) == 0x12345678u);
    /* the bytes around the operand are untouched */
    for (i = 0; i < 128; i++)
        if ((i < (int)off || i >= (int)off + 4) && ram[i] != 0x5A)
            guard_ok = 0;
    CHECK(guard_ok);
    if (fails)
        fprintf(stderr, "  (at offset %u)\n", off);
}

struct race { uintptr_t p; int n; };
static void *race_add(void *arg)
{
    struct race *r = arg;
    for (int i = 0; i < r->n; i++)
        RECOMP_ATOMIC_ADD32(r->p, 1u);
    return NULL;
}
static void *race_cas(void *arg)
{
    struct race *r = arg;
    for (int i = 0; i < r->n; i++) {
        uint32_t old = rd32((const uint8_t *)r->p), got;
        while ((got = RECOMP_ATOMIC_CAS32(r->p, old, old + 1u)) != old)
            old = got;
    }
    return NULL;
}

/* Two unaligned operands that share bytes of one aligned 8-byte word: +3 covers bytes 3..6, +5 covers bytes 5..8.
 * Each thread adds to the 16-bit field at bytes 5..6 (the +3 operand by 1 << 16, the +5 operand by 1), half of them
 * with xadd and half with a cmpxchg loop. Every serial order of these updates ends with that field equal to the number
 * of updates and every other byte unchanged; an update lost to an overlapping one shows up as a smaller count. */
struct overlap { uintptr_t p; uint32_t step; int n; int use_cas; };
static void *overlap_worker(void *arg)
{
    const struct overlap *o = arg;
    for (int i = 0; i < o->n; i++) {
        if (!o->use_cas) {
            RECOMP_ATOMIC_ADD32(o->p, o->step);
            continue;
        }
        uint32_t seen = rd32((const uint8_t *)o->p), got;
        while ((got = RECOMP_ATOMIC_CAS32(o->p, seen, seen + o->step)) != seen)
            seen = got;
    }
    return NULL;
}

static void test_atomics_overlap(void)
{
    enum { PER_THREAD = 8000 };                     /* 4 threads: the field stays below 2^16, so no carry out */
    uint8_t *w = ram + 64;                          /* 8-byte aligned (ram is 64-byte aligned) */
    struct overlap jobs[4] = {
        { (uintptr_t)(w + 3), 1u << 16, PER_THREAD, 0 },
        { (uintptr_t)(w + 5), 1u,       PER_THREAD, 0 },
        { (uintptr_t)(w + 3), 1u << 16, PER_THREAD, 1 },
        { (uintptr_t)(w + 5), 1u,       PER_THREAD, 1 },
    };
    pthread_t t[4];
    int i, rest_zero = 1;

    memset(ram, 0, 128);
    for (i = 0; i < 4; i++)
        pthread_create(&t[i], NULL, overlap_worker, &jobs[i]);
    for (i = 0; i < 4; i++)
        pthread_join(t[i], NULL);
    CHECK((unsigned)(w[5] | (w[6] << 8)) == 4u * PER_THREAD);
    for (i = 0; i < 128; i++)
        if (i != 64 + 5 && i != 64 + 6 && ram[i] != 0)
            rest_zero = 0;
    CHECK(rest_zero);
}

static void test_atomics(void)
{
    static const unsigned offs[] = { 0, 1, 2, 3, 4, 5, 6, 7, 12, 13, 14, 15, 60, 61, 62, 63 };
    unsigned k;
    for (k = 0; k < sizeof offs / sizeof offs[0]; k++)
        test_atomics_at(offs[k]);

    /* Atomic under contention, at an aligned word, inside an 8-byte word, across 8 and 16 bytes and across a
     * cache line. */
    static const unsigned race_offs[] = { 8, 1, 6, 14, 62 };
    for (k = 0; k < sizeof race_offs / sizeof race_offs[0]; k++) {
        pthread_t t[4];
        struct race r = { (uintptr_t)(ram + race_offs[k]), 20000 };
        int i;
        memset(ram, 0, 128);
        for (i = 0; i < 4; i++)
            pthread_create(&t[i], NULL, (i & 1) ? race_cas : race_add, &r);
        for (i = 0; i < 4; i++)
            pthread_join(t[i], NULL);
        CHECK(rd32(ram + race_offs[k]) == 4u * 20000u);
    }

    test_atomics_overlap();
}

/* ---- CR2-04 spin hint and preemption point ---- */
static void *spin_64(void *arg)
{
    int n = *(int *)arg;
    for (int i = 0; i < n; i++)
        RECOMP_SPIN_HINT();
    return NULL;
}

static void test_spin_and_preempt(void)
{
    pthread_t t;
    int n = 128;
    n_wake = n_yield = 0;
    pthread_create(&t, NULL, spin_64, &n);           /* a fresh thread: its counter starts at 0 */
    pthread_join(t, NULL);
    CHECK(n_wake == 8);                              /* every 16th hint */
    CHECK(n_yield == 2);                             /* every 64th hint */

    n_preempt = 0;
    g_gil_contended = 0;
    RECOMP_PREEMPT();
    CHECK(n_preempt == 0);
    g_gil_contended = 1;
    RECOMP_PREEMPT();
    CHECK(n_preempt == 1);
    g_gil_contended = 0;
}

/* ---- CR2-06 device-aware accesses ---- */
static int n_addr_eval, n_val_eval;
static uint32_t addr_once(uint32_t a) { n_addr_eval++; return a; }
static uint32_t val_once(uint32_t v) { n_val_eval++; return v; }

static char wr_order[8];
static int wr_order_len;
static uint32_t addr_logged(char tag, uint32_t a) { wr_order[wr_order_len++ & 7] = tag; return a; }
static uint32_t val_logged(char tag, uint32_t v) { wr_order[wr_order_len++ & 7] = tag; return v; }

static void test_mmio(void)
{
    map_ram();
    CHECK(RECOMP_DEVICE_BASE == 0xFD000000u);
    CHECK(!RECOMP_IS_DEVICE_ADDR(0xFCFFFFFFu));
    CHECK(RECOMP_IS_DEVICE_ADDR(0xFD000000u) && RECOMP_IS_DEVICE_ADDR(0xFFFFFFFFu));
    CHECK(RECOMP_IS_DEVICE_ADDR(-1));                         /* compared unsigned */

    /* device reads: one call, the right size, narrowed */
    n_mmio_rd = 0;
    CHECK(MMIO_RD8(0xFE800010u) == 0xD4u && mmio_size == 1 && mmio_va == 0xFE800010u);
    CHECK(MMIO_RD16(0xFE800012u) == 0xC3D4u && mmio_size == 2);
    CHECK(MMIO_RD32(0xFE800014u) == 0xA1B2C3D4u && mmio_size == 4);
    CHECK(n_mmio_rd == 3);
    CHECK(sizeof(MMIO_RD8(0xFE800010u)) == 1 && sizeof(MMIO_RD16(0xFE800010u)) == 2);

    /* RAM reads: no device call */
    wr32(ram + 0x10, 0x11223344u);
    n_mmio_rd = 0;
    CHECK(MMIO_RD8(RAM_VA + 0x10) == 0x44u);
    CHECK(MMIO_RD16(RAM_VA + 0x10) == 0x3344u);
    CHECK(MMIO_RD32(RAM_VA + 0x10) == 0x11223344u);
    CHECK(n_mmio_rd == 0);

    /* the address is evaluated once */
    n_addr_eval = 0;
    (void)MMIO_RD32(addr_once(0xFE800000u));
    (void)MMIO_RD32(addr_once(RAM_VA));
    CHECK(n_addr_eval == 2);

    /* device writes: value narrowed to the width, one call */
    n_mmio_wr = 0; n_addr_eval = n_val_eval = 0;
    MMIO_WR16(addr_once(0xFE820000u), val_once(0x12345678u));
    CHECK(n_mmio_wr == 1 && mmio_va == 0xFE820000u && mmio_val == 0x5678u && mmio_size == 2);
    CHECK(n_addr_eval == 1 && n_val_eval == 1);
    MMIO_WR8(0xFE820001u, 0x1FFu);
    CHECK(mmio_val == 0xFFu && mmio_size == 1);
    MMIO_WR32(0xFE820004u, 0xCAFEF00Du);
    CHECK(mmio_val == 0xCAFEF00Du && mmio_size == 4 && n_mmio_wr == 3);

    /* RAM writes: only the width's bytes change, no device call */
    n_mmio_wr = 0; n_addr_eval = n_val_eval = 0;
    wr32(ram + 0x20, 0xAAAAAAAAu); wr32(ram + 0x24, 0xAAAAAAAAu);
    MMIO_WR8(addr_once(RAM_VA + 0x20), val_once(0x1234u));
    CHECK(rd32(ram + 0x20) == 0xAAAAAA34u);
    MMIO_WR16(RAM_VA + 0x21, 0xBEEFu);
    CHECK(rd32(ram + 0x20) == 0xAABEEF34u);
    MMIO_WR32(RAM_VA + 0x24, 0x01020304u);
    CHECK(rd32(ram + 0x24) == 0x01020304u);
    CHECK(n_mmio_wr == 0 && n_addr_eval == 1 && n_val_eval == 1);

    /* writes: the address operand is complete before the value operand starts, each runs once, on both paths */
    wr_order_len = 0;
    MMIO_WR32(addr_logged('a', 0xFE820008u), val_logged('v', 1u));
    MMIO_WR32(addr_logged('A', RAM_VA + 0x30), val_logged('V', 2u));
    CHECK(wr_order_len == 4 && memcmp(wr_order, "avAV", 4) == 0 && rd32(ram + 0x30) == 2u);
    n_mmio_wr = 0;
    {
        /* a side effect in the address is visible to the value (built with -Werror=unsequenced under Clang) */
        uint32_t va = RAM_VA + 0x2C;
        MMIO_WR32(va++, va);
        CHECK(rd32(ram + 0x2C) == RAM_VA + 0x2D && va == RAM_VA + 0x2D);
    }

    /* a statement macro: safe as the body of an unbraced if/else */
    if (n_mmio_wr == 0)
        MMIO_WR32(RAM_VA + 0x28, 7u);
    else
        MMIO_WR32(RAM_VA + 0x28, 9u);
    CHECK(rd32(ram + 0x28) == 7u);
}

/* ---- CR2-07 leaf register accessors ---- */
/* Verify that the accessor reads thread state while the caller changes a cached register. */
#undef g_eax
#undef g_esi
#undef g_mm2
static uint32_t leaf_body(void)
{
    uint32_t g_eax = recomp_leaf_ld_eax();
    uint32_t g_esi = recomp_leaf_ld_esi();
    RecompMmx g_mm2 = recomp_leaf_ld_mm2();
    uint32_t real_before = recomp_leaf_ld_eax();
    g_eax = g_eax + g_esi;                           /* the local only */
    g_mm2.q += 1;
    uint32_t real_mid = recomp_leaf_ld_eax();        /* still the old real value */
    recomp_leaf_st_eax(g_eax);
    recomp_leaf_st_mm2(g_mm2);
    return real_before == real_mid ? recomp_leaf_ld_eax() : 0xFFFFFFFFu;
}
#define g_eax (g_recomp_cpu.r_eax)
#define g_esi (g_recomp_cpu.r_esi)
#define g_mm2 (g_recomp_cpu.r_mm2)

static void test_leaf_accessors(void)
{
    g_recomp_cpu.r_eax = 10; g_recomp_cpu.r_ecx = 11; g_recomp_cpu.r_edx = 12; g_recomp_cpu.r_ebx = 13;
    g_recomp_cpu.r_esi = 14; g_recomp_cpu.r_edi = 15; g_recomp_cpu.r_esp = 16;
    CHECK(recomp_leaf_ld_eax() == 10 && recomp_leaf_ld_ecx() == 11 && recomp_leaf_ld_edx() == 12);
    CHECK(recomp_leaf_ld_ebx() == 13 && recomp_leaf_ld_esi() == 14 && recomp_leaf_ld_edi() == 15);
    CHECK(recomp_leaf_ld_esp() == 16);
    recomp_leaf_st_eax(20); recomp_leaf_st_ecx(21); recomp_leaf_st_edx(22); recomp_leaf_st_ebx(23);
    recomp_leaf_st_esi(24); recomp_leaf_st_edi(25); recomp_leaf_st_esp(26);
    CHECK(g_recomp_cpu.r_eax == 20 && g_recomp_cpu.r_ecx == 21 && g_recomp_cpu.r_edx == 22);
    CHECK(g_recomp_cpu.r_ebx == 23 && g_recomp_cpu.r_esi == 24 && g_recomp_cpu.r_edi == 25);
    CHECK(g_recomp_cpu.r_esp == 26);

    RecompMmx m; m.q = 0x0102030405060708ull;
    recomp_leaf_st_mm0(m); recomp_leaf_st_mm7(m);
    CHECK(g_recomp_cpu.r_mm0.q == m.q && g_recomp_cpu.r_mm7.q == m.q);
    g_recomp_cpu.r_mm5.q = 0x55ull;
    CHECK(recomp_leaf_ld_mm5().q == 0x55ull);
    CHECK(recomp_leaf_ld_mm1().q == g_recomp_cpu.r_mm1.q && recomp_leaf_ld_mm3().q == g_recomp_cpu.r_mm3.q);
    recomp_leaf_st_mm4(m); recomp_leaf_st_mm6(m);
    CHECK(g_recomp_cpu.r_mm4.q == m.q && g_recomp_cpu.r_mm6.q == m.q);

    g_recomp_cpu.r_eax = 100; g_recomp_cpu.r_esi = 5; g_recomp_cpu.r_mm2.q = 9;
    CHECK(leaf_body() == 105);
    CHECK(g_recomp_cpu.r_eax == 105 && g_recomp_cpu.r_mm2.q == 10);
}

/* ---- CR2-08 check that the failed-call result survives register reload ---- */
#undef g_eax
#undef g_esp
#undef g_esi
static void localized_icall(int kind, uint32_t va)
{
    uint32_t g_eax = recomp_leaf_ld_eax(), g_esp = recomp_leaf_ld_esp(), g_esi = recomp_leaf_ld_esi();
    uint32_t saved_esp = g_esp;
    g_esi = g_esi + 0;
    g_esp -= 8;                                      /* two argument pushes */
    g_esp -= 4; MEM32(g_esp) = 0;                    /* the return address (0: no `add esp` after it) */
    recomp_leaf_st_eax(g_eax); recomp_leaf_st_esp(g_esp); recomp_leaf_st_esi(g_esi);   /* spill */
    switch (kind) {
    case 0: RECOMP_ICALL(va); break;
    case 1: RECOMP_ICALL_SAFE(va, saved_esp); break;
    case 2: RECOMP_ICALL_SAFE_AT(va, saved_esp, 0x00012345u); break;
    default: RECOMP_ITAIL(va); break;            /* a jmp: the return address on top is the caller's */
    }
    g_eax = recomp_leaf_ld_eax(); g_esp = recomp_leaf_ld_esp(); g_esi = recomp_leaf_ld_esi();       /* reload */
    recomp_leaf_st_eax(g_eax); recomp_leaf_st_esp(g_esp); recomp_leaf_st_esi(g_esi);   /* before return */
}
#define g_eax (g_recomp_cpu.r_eax)
#define g_esp (g_recomp_cpu.r_esp)
#define g_esi (g_recomp_cpu.r_esi)

static void test_icall_fail_sync(void)
{
    const uint32_t sp = RAM_VA + 0x1000u;
    int kind;
    map_ram();
    for (kind = 0; kind < 4; kind++) {
        /* unresolved target (inside the code range, no translation) */
        g_recomp_cpu.r_esp = sp; g_recomp_cpu.r_eax = 0x1234u; n_fail_log = 0;
        localized_icall(kind, 0x00011F00u);
        CHECK(n_fail_log == 1);
        CHECK(g_recomp_cpu.r_eax == 0);                                   /* eax = 0 reached the register */
        if (kind == 0 || kind == 3)
            CHECK(g_recomp_cpu.r_esp == sp - 8);                          /* only the return address popped */
        else
            CHECK(g_recomp_cpu.r_esp == sp);                              /* back to before the pushes */
        if (kind == 3)
            continue;                                                     /* ITAIL has no code-range check */
        /* not code at all */
        g_recomp_cpu.r_esp = sp; g_recomp_cpu.r_eax = 0x1234u; n_not_code_log = 0;
        localized_icall(kind, 0x00F00000u);
        CHECK(n_not_code_log == 1 && g_recomp_cpu.r_eax == 0);
        CHECK(g_recomp_cpu.r_esp == (kind == 0 ? sp - 8 : sp));
    }
    /* a resolved call is untouched by the sync */
    g_recomp_cpu.r_esp = sp; g_recomp_cpu.r_eax = 0x1234u; n_abi_log = 0;
    localized_icall(0, 0x00011000u);
    CHECK(g_recomp_cpu.r_eax == 0x1234u && g_recomp_cpu.r_esp == sp - 8 && n_abi_log == 0);
}

/* ---- CR2-02 detect callee-saved register corruption while the caller uses cached values ---- */
static void test_abi_check(void)
{
    const uint32_t sp = RAM_VA + 0x1000u;
    map_ram();
    g_recomp_cpu.r_esi = 0x40u; g_recomp_cpu.r_esp = sp; n_abi_log = 0;
    localized_icall(0, 0x00011100u);                  /* clobbers esi */
    CHECK(n_abi_log == 1 && abi_va == 0x00011100u && abi_esi0 == 0x40u && abi_esp0 == sp - 12);
    g_recomp_cpu.r_esp = sp; n_abi_log = 0;
    localized_icall(0, 0x00011200u);                  /* does not pop its return address */
    CHECK(n_abi_log == 1 && abi_va == 0x00011200u);
    g_recomp_cpu.r_esp = sp; n_abi_log = 0;
    localized_icall(0, 0x00011000u);                  /* well behaved */
    CHECK(n_abi_log == 0);
}

/* ---- CR2-09 SSE_CVT_F2I (SDM CVTSD2SI / CVTTSD2SI: rounding per MXCSR, or toward zero; NaN and out of range give
 * the integer indefinite 0x80000000) ---- */
static volatile double vin;     /* keeps the compiler from folding the conversions under a changed rounding mode */
static int32_t cvt(double v, int t) { vin = v; return SSE_CVT_F2I(vin, t); }

static void test_sse_cvt(void)
{
    const int32_t indef = (int32_t)0x80000000u;
    CHECK(cvt(2.5, 0) == 2 && cvt(2.5, 1) == 2);                 /* nearest-even / toward zero */
    CHECK(cvt(3.5, 0) == 4 && cvt(3.5, 1) == 3);
    CHECK(cvt(-2.5, 0) == -2 && cvt(-2.5, 1) == -2);
    CHECK(cvt(-3.5, 0) == -4 && cvt(-3.5, 1) == -3);
    CHECK(cvt(-0.5, 0) == 0 && cvt(-0.5, 1) == 0);
    CHECK(cvt(0.0, 0) == 0 && cvt(-0.0, 1) == 0);
    CHECK(cvt(1e10, 0) == indef && cvt(1e10, 1) == indef);
    CHECK(cvt(-1e10, 0) == indef && cvt(-1e10, 1) == indef);
    CHECK(cvt(NAN, 0) == indef && cvt(NAN, 1) == indef);
    CHECK(cvt(INFINITY, 0) == indef && cvt(-INFINITY, 1) == indef);
    /* the int32 edges: the range test is on the rounded value */
    CHECK(cvt(2147483647.0, 0) == 2147483647 && cvt(2147483647.4, 0) == 2147483647);
    CHECK(cvt(2147483647.5, 0) == indef);                        /* rounds to 2^31 */
    CHECK(cvt(2147483647.9, 1) == 2147483647);                   /* truncates into range */
    CHECK(cvt(2147483648.0, 1) == indef);
    CHECK(cvt(-2147483648.0, 0) == INT32_MIN && cvt(-2147483648.9, 1) == INT32_MIN);
    CHECK(cvt(-2147483648.5, 0) == INT32_MIN);                   /* nearest-even stays at -2^31 */
    CHECK(cvt(-2147483649.0, 1) == indef && cvt(-2147483648.6, 0) == indef);
    /* the other MXCSR rounding modes, through the host's rounding mode; truncation ignores it */
    int saved = fegetround();
    fesetround(FE_DOWNWARD);
    CHECK(cvt(2.7, 0) == 2 && cvt(-2.1, 0) == -3 && cvt(-2.1, 1) == -2);
    fesetround(FE_UPWARD);
    CHECK(cvt(2.1, 0) == 3 && cvt(-2.7, 0) == -2 && cvt(2.9, 1) == 2);
    CHECK(cvt(2147483646.5, 0) == 2147483647 && cvt(2147483647.1, 0) == indef);
    fesetround(FE_TOWARDZERO);
    CHECK(cvt(2.9, 0) == 2 && cvt(-2.9, 0) == -2);
    fesetround(saved);
    CHECK(cvt(2.5, 0) == 2);
}

/* ---- guest RAM views: volatile by default; -DRECOMP_MEM_VOLATILE= (the measuring build, recomp_types_plain)
 * makes them plain. Each test binary states which one it expects. ---- */
#ifdef EXPECT_PLAIN_MEM
#define MEM_KIND(lv) _Generic(&(lv), uint32_t *: 1, int8_t *: 1, double *: 1, default: 0)
#else
#define MEM_KIND(lv) _Generic(&(lv), volatile uint32_t *: 1, volatile int8_t *: 1, volatile double *: 1, default: 0)
#endif
static void test_mem_views(void)
{
    map_ram();
    CHECK(MEM_KIND(MEM32(RAM_VA)) == 1);
    CHECK(MEM_KIND(SMEM8(RAM_VA)) == 1);
    CHECK(MEM_KIND(MEMD(RAM_VA)) == 1);
    MEM32(RAM_VA + 4) = 0x11223344u;
    CHECK(MEM8(RAM_VA + 4) == 0x44u && MEM16(RAM_VA + 6) == 0x1122u && SMEM8(RAM_VA + 7) == 0x11);
}

/* ---- mixed alignment, one thread: an aligned and an unaligned locked operation on shared bytes give the serial
 * result in either order. (Concurrent mixed alignments are a documented limit of the header, not tested.) ---- */
static void test_atomics_mixed_serial(void)
{
    uint8_t *w = ram + 32;                            /* 4-byte aligned */
    memset(ram, 0, 128);
    wr32(w, 0x000000FFu);
    CHECK(RECOMP_ATOMIC_ADD32((uintptr_t)w, 1u) == 0xFFu);                  /* aligned: bytes 0..3 = 00 01 00 00 */
    CHECK(RECOMP_ATOMIC_ADD32((uintptr_t)(w + 1), 0x10u) == 0x01u);         /* unaligned over bytes 1..4 */
    CHECK(rd32(w) == 0x00001100u && w[4] == 0);
    CHECK(RECOMP_ATOMIC_CAS32((uintptr_t)w, 0x00001100u, 0xAABBCCDDu) == 0x00001100u);
    CHECK(RECOMP_ATOMIC_CAS32((uintptr_t)(w + 2), 0x0000AABBu, 0x01020304u) == 0x0000AABBu);
    CHECK(rd32(w) == 0x0304CCDDu && w[4] == 0x02 && w[5] == 0x01);
}

int main(void)
{
    test_mem_views();
    test_atomics_mixed_serial();
    test_x87_accessors();
    test_atomics();
    test_spin_and_preempt();
    test_mmio();
    test_leaf_accessors();
    test_icall_fail_sync();
    test_abi_check();
    test_sse_cvt();
    if (fails) {
        fprintf(stderr, "test_recomp_types: %d failure(s)\n", fails);
        return 1;
    }
    printf("test_recomp_types: ok\n");
    return 0;
}
