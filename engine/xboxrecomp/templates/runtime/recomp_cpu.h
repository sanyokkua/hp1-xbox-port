/* SPDX-License-Identifier: MIT */
/**
 * The guest register file: one thread-local block per guest thread.
 *
 * Every register the lifted code keeps across calls (the integer registers, the
 * x87 stack and its status, EFLAGS.DF, the flags handed across a call, SSE and
 * MMX, the fs base) lives in one RecompCpu, and g_eax .. g_fs_base name its
 * fields. They used to be some 50 separate thread-local variables; on macOS
 * each one is reached through its own _tlv_get_addr call, and a lifted function
 * that loads its registers into locals made about eight of them on entry: 35-45%
 * of the game thread in a level load. With one block the compiler takes the
 * block's address once per function.
 *
 * The names stay what they were (macros), so the runtime, the kernel bridge and
 * the hooks read and write the registers as before, `&g_esp` included: the
 * address of this thread's field. A lifted function that keeps registers in C
 * locals (translator.py, _cache_*) #undefs the names it shadows for its own
 * body and #defines them back after it.
 *
 * The one header for the generated code (recomp_types.h) and the runtime
 * (xbox_memory_layout.h), so the two cannot disagree on the layout. Defined
 * once, in xbox_memory_layout.c.
 */
#ifndef RECOMP_CPU_H
#define RECOMP_CPU_H

#include <stdint.h>

#if defined(_MSC_VER)
#  define RECOMP_TLS __declspec(thread)
#elif defined(__GNUC__) || defined(__clang__)
#  define RECOMP_TLS __thread
#else
#  define RECOMP_TLS _Thread_local
#endif

#ifndef RECOMP_MMX_DEFINED
#define RECOMP_MMX_DEFINED
typedef union RecompMmx {
    int8_t   b[8];
    uint8_t  ub[8];
    int16_t  w[4];
    uint16_t uw[4];
    int32_t  d[2];
    uint32_t ud[2];
    uint64_t q;
} RecompMmx;
#endif

#ifndef RECOMP_XMM_DEFINED
#define RECOMP_XMM_DEFINED
typedef union RecompXmm {
    float    f[4];
    double   d[2];
    uint32_t u[4];
    int32_t  i[4];
    uint64_t q[2];
    int16_t  w[8];      /* SSE2 integer word lanes (paddw/psubw/pmulhuw/psraw on xmm) */
    uint16_t uw[8];
} RecompXmm;
#endif

typedef struct RecompCpu {
    uint32_t r_eax, r_ecx, r_edx, r_esp, r_ebx, r_esi, r_edi;
    uint32_t r_ebp, r_seh_ebp;    /* ebp across calls; the SEH prolog's frame */
    uint32_t r_fs_base;           /* this thread's TIB */
    int r_df;                     /* EFLAGS.DF */
    double r_fp_stack[8];         /* x87 */
    int r_fp_top;
    uint16_t r_fp_control_word, r_fp_cc;
    int r_fp_cmp;
    int r_call_zf, r_call_cf, r_call_sf, r_call_of, r_call_pf;   /* flags handed across a call */
    uint32_t r_call_sp, r_call_in_sp;
    RecompXmm r_xmm0, r_xmm1, r_xmm2, r_xmm3, r_xmm4, r_xmm5, r_xmm6, r_xmm7;
    RecompMmx r_mm0, r_mm1, r_mm2, r_mm3, r_mm4, r_mm5, r_mm6, r_mm7;
    uint32_t r_mxcsr;             /* ldmxcsr/stmxcsr; reset 0x1F80. FZ applied (r_sse_fz); DAZ, RC, exceptions not */
    uint32_t r_sse_fz;            /* cached: MXCSR.FZ and UM both set (recomp_ldmxcsr) */
} RecompCpu;

extern RECOMP_TLS RecompCpu g_recomp_cpu;

#define g_eax             (g_recomp_cpu.r_eax)
#define g_ecx             (g_recomp_cpu.r_ecx)
#define g_edx             (g_recomp_cpu.r_edx)
#define g_esp             (g_recomp_cpu.r_esp)
#define g_ebx             (g_recomp_cpu.r_ebx)
#define g_esi             (g_recomp_cpu.r_esi)
#define g_edi             (g_recomp_cpu.r_edi)
#define g_ebp             (g_recomp_cpu.r_ebp)
#define g_seh_ebp         (g_recomp_cpu.r_seh_ebp)
#define g_fs_base         (g_recomp_cpu.r_fs_base)
#define g_df              (g_recomp_cpu.r_df)
#define g_fp_stack        (g_recomp_cpu.r_fp_stack)
#define g_fp_top          (g_recomp_cpu.r_fp_top)
#define g_fp_control_word (g_recomp_cpu.r_fp_control_word)
#define g_fp_cc           (g_recomp_cpu.r_fp_cc)
#define g_fp_cmp          (g_recomp_cpu.r_fp_cmp)
#define g_call_zf         (g_recomp_cpu.r_call_zf)
#define g_call_cf         (g_recomp_cpu.r_call_cf)
#define g_call_sf         (g_recomp_cpu.r_call_sf)
#define g_call_of         (g_recomp_cpu.r_call_of)
#define g_call_pf         (g_recomp_cpu.r_call_pf)
#define g_call_sp         (g_recomp_cpu.r_call_sp)
#define g_call_in_sp      (g_recomp_cpu.r_call_in_sp)
#define g_xmm0            (g_recomp_cpu.r_xmm0)
#define g_xmm1            (g_recomp_cpu.r_xmm1)
#define g_xmm2            (g_recomp_cpu.r_xmm2)
#define g_xmm3            (g_recomp_cpu.r_xmm3)
#define g_xmm4            (g_recomp_cpu.r_xmm4)
#define g_xmm5            (g_recomp_cpu.r_xmm5)
#define g_xmm6            (g_recomp_cpu.r_xmm6)
#define g_xmm7            (g_recomp_cpu.r_xmm7)
#define g_mm0             (g_recomp_cpu.r_mm0)
#define g_mm1             (g_recomp_cpu.r_mm1)
#define g_mm2             (g_recomp_cpu.r_mm2)
#define g_mm3             (g_recomp_cpu.r_mm3)
#define g_mm4             (g_recomp_cpu.r_mm4)
#define g_mm5             (g_recomp_cpu.r_mm5)
#define g_mm6             (g_recomp_cpu.r_mm6)
#define g_mm7             (g_recomp_cpu.r_mm7)
#define g_mxcsr           (g_recomp_cpu.r_mxcsr)
#define g_sse_fz          (g_recomp_cpu.r_sse_fz)

#endif /* RECOMP_CPU_H */
