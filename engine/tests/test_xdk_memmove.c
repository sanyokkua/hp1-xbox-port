/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
/* xdk_memmove_cdecl (xdk/xdk_hooks.c): the title's CRT memmove, (dst, src, count), cdecl, returns dst in eax. Only that
 * function is used of the file: the linker drops the rest (-dead_strip), with what it would need. */
#include "../src/xdk/xdk_hooks.c"

ptrdiff_t g_xbox_mem_offset;
RECOMP_TLS RecompCpu g_recomp_cpu;

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

enum { RAM = 0x1000, STACK = 0x800, BUF = 0x100, LEN = 256, RET = 0x11223344 };
static uint8_t s_ram[RAM];

/* One call, checked against the host's memmove on a copy of the whole guest memory: nothing else may change. */
static void one(uint32_t dst, uint32_t src, uint32_t count)
{
    static uint8_t want[RAM];
    uint32_t i;
    for (i = 0; i < RAM; i++)
        s_ram[i] = (uint8_t)(i * 7 + 3);
    esp = STACK;
    MEM32(STACK) = RET;
    MEM32(STACK + 4) = dst;
    MEM32(STACK + 8) = src;
    MEM32(STACK + 12) = count;
    memcpy(want, s_ram, RAM);
    memmove(want + dst, want + src, count);
    eax = 0xAAAAAAAAu;
    ebx = 0x0B0B0B0Bu;
    esi = 0x05050505u;
    edi = 0x0D0D0D0Du;
    xdk_memmove_cdecl();
    CHECK(eax == dst);
    CHECK(esp == STACK + 4);      /* the return address is popped, the arguments are the caller's (cdecl) */
    CHECK(ebx == 0x0B0B0B0Bu && esi == 0x05050505u && edi == 0x0D0D0D0Du);
    CHECK(memcmp(s_ram, want, RAM) == 0);
}

int main(void)
{
    uint32_t d, s, n;
    g_xbox_mem_offset = (ptrdiff_t)s_ram;
    /* every offset of both ends within 8 bytes of each other (overlap both ways, the same place, odd ones), counts 0..33 */
    for (d = 0; d < 9 && !fails; d++)
        for (s = 0; s < 9 && !fails; s++)
            for (n = 0; n < 34 && !fails; n++)
                one(BUF + d, BUF + s, n);
    one(BUF + 1, BUF, LEN - 1);             /* long, odd, forwards and back */
    one(BUF, BUF + 1, LEN - 1);
    one(BUF + 0x200, BUF, LEN + 3);         /* apart */
    if (!fails)
        puts("test_xdk_memmove: PASS");
    return fails != 0;
}
