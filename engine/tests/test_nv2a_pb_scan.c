/* SPDX-License-Identifier: MIT */
/* The pushbuffer walk (xboxrecomp/src/kernel/nv2a_pb_scan.c): it follows jumps, one level of call/return and method
 * runs up to the title's PUT, reports why it stopped, and the scan then moves its read position for that outcome.
 * Survey mode only (RECOMP_PB_SCAN): the executor is not linked. Guest memory is a reserved, zero-filled mapping
 * large enough for the contiguous window the walk reads through (guest VA 0x80000000 + physical). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

#include "kernel/nv2a_pb_scan.c"

static uint8_t *g_mem;
ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)(uintptr_t)g_mem; }
void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param) { (void)subch; (void)method; (void)param; }
void nv2a_pb_exec_report(void) {}
uint32_t nv2a_pb_exec_run(uint32_t subch, uint32_t method, int noninc, const uint32_t *words, uint32_t count)
{
    (void)subch; (void)method; (void)noninc; (void)words; (void)count;
    return 0;
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void put_word(uint32_t phys, uint32_t w) { memcpy(g_mem + 0x80000000u + phys, &w, 4); }
static uint32_t method_hdr(uint32_t count, uint32_t method) { return count << 18 | method; }

static int seen(uint32_t method)
{
    for (int i = 0; i < s_seen_count; i++)
        if (s_seen[i].method == method && s_seen[i].subch == 0)
            return (int)s_seen[i].count;
    return 0;
}

static PbStop walk_from(uint32_t get, uint32_t put, PbWalk *w)
{
    memset(w, 0, sizeof *w);
    w->get = get;
    s_in_call = 0;
    return pb_walk(w, g_mem, put);
}

int main(void)
{
    PbWalk w;

    g_mem = mmap(NULL, 0x84000000ul, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (g_mem == MAP_FAILED) {
        fprintf(stderr, "cannot reserve guest memory\n");
        return 77;
    }
    setenv("RECOMP_PB_SCAN", "1", 1);
    unsetenv("RECOMP_PB_EXEC");

    /* the first scan only takes PUT as its start */
    nv2a_pb_scan(0x1000);
    CHECK(s_get == 0x1000);

    /* methods, a jump, a call with a method and a return, one more method: walked to PUT */
    put_word(0x1000, method_hdr(2, 0x100));
    put_word(0x1004, 0xAAAA);
    put_word(0x1008, 0xBBBB);
    put_word(0x100C, 0x2000u | 1u);                 /* jump 0x2000 */
    put_word(0x2000, 0x3000u | 2u);                 /* call 0x3000 */
    put_word(0x3000, method_hdr(1, 0x200));
    put_word(0x3004, 0xCCCC);
    put_word(0x3008, 0x00020000u);                  /* return to 0x2004 */
    put_word(0x2004, method_hdr(1, 0x300));
    put_word(0x2008, 0xDDDD);
    CHECK(walk_from(0x1000, 0x200C, &w) == PB_STOP_AT_PUT);
    CHECK(w.get == 0x200C && w.jumps == 1 && w.unknown == 0);
    CHECK(w.words == 10);                           /* every word read: headers, params, flow words */
    CHECK(seen(0x100) == 1 && seen(0x104) == 1 && seen(0x200) == 1 && seen(0x300) == 1);
    nv2a_pb_resync(0x1000);
    nv2a_pb_scan(0x200C);
    CHECK(s_get == 0x200C);

    /* an old-style jump: target in bits 2..28 */
    put_word(0x4000, 0x20000000u | 0x1000u);
    CHECK(walk_from(0x4000, 0x1000, &w) == PB_STOP_AT_PUT && w.jumps == 1);

    /* a jump out of RAM: bad target; the scan drops the rest and continues from PUT */
    put_word(0x5000, 0x08000000u | 1u);
    CHECK(walk_from(0x5000, 0x6000, &w) == PB_STOP_BAD_TARGET && w.get == 0x5004);
    nv2a_pb_resync(0x5000);
    nv2a_pb_scan(0x6000);
    CHECK(s_get == 0x6000);

    /* 65 undecodable words in a row exhaust the unknown budget */
    for (uint32_t i = 0; i < 80; i++)
        put_word(0x7000 + 4 * i, 3u);
    CHECK(walk_from(0x7000, 0x8000, &w) == PB_STOP_RUNAWAY);
    CHECK(w.unknown == PB_WALK_UNKNOWN_BUDGET + 1 && w.get == 0x7000 + 4 * (PB_WALK_UNKNOWN_BUDGET + 1));
    nv2a_pb_resync(0x7000);
    nv2a_pb_scan(0x8000);
    CHECK(s_get == 0x8000);

    /* a method run that ends at the top of RAM: the next read is outside it */
    put_word(PB_RAM_BYTES - 8, method_hdr(4, 0x400));
    CHECK(walk_from(PB_RAM_BYTES - 8, 0x9000, &w) == PB_STOP_OUT_OF_RAM && w.get == PB_RAM_BYTES);
    nv2a_pb_resync(PB_RAM_BYTES - 8);
    nv2a_pb_scan(0x9000);
    CHECK(s_get == 0x9000);

    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("nv2a_pb_scan: ok");
    return 0;
}
