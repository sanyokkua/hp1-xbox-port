/*
 * test_mtl_translate.m -- the NV2A to MSL translator (mtl_translate.c), run on the GPU.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * Programs and combiner states go in; the generated MSL is compiled with Metal and its
 * building blocks (xl_program, xl_place, xl_combine, xl_alpha_pass) are called from small
 * compute kernels appended to the text. The expected values are worked out by hand from the
 * NV2A semantics. The whole shaders are also drawn through real render pipelines (texture
 * stage modes, point and triangle draws, instancing), so entry points and the vertex /
 * fragment interface are checked too. Skips itself (exit 0) without a Metal device.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "nv2a_metal/mtl_translate.h"
#include "fixed_vertex_ref.h"

static id<MTLDevice> gpu;
static id<MTLCommandQueue> queue;
static int failures, checks;

#define EXPECT(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int same4(const float *got, float x, float y, float z, float w)
{
    const float want[4] = { x, y, z, w };
    for (int i = 0; i < 4; i++) {
        float tol = 2e-5f * fmaxf(1.0f, fabsf(want[i]));
        if (!(fabsf(got[i] - want[i]) <= tol)) {
            fprintf(stderr, "  got (%g %g %g %g), want (%g %g %g %g)\n", got[0], got[1], got[2], got[3], x, y, z, w);
            return 0;
        }
    }
    return 1;
}

static MTLCompileOptions *opts(void)
{
    MTLCompileOptions *o = [MTLCompileOptions new];
    if (@available(macOS 15.0, *))
        o.mathMode = MTLMathModeSafe;
    o.languageVersion = MTLLanguageVersion3_0;
    o.preserveInvariance = YES;
    o.preprocessorMacros = @{ @"XL_POS_INVARIANT" : @"[[invariant]]" };
    return o;
}

static id<MTLLibrary> build(const XlText *t, const char *tail)
{
    NSError *err = nil;
    NSString *s = [NSString stringWithFormat:@"%.*s\n%s", (int)t->len, t->buf, tail ? tail : ""];
    id<MTLLibrary> lib = [gpu newLibraryWithSource:s options:opts() error:&err];
    if (!lib)
        fprintf(stderr, "compile: %s\n----\n%s\n----\n", err.localizedDescription.UTF8String, s.UTF8String);
    return lib;
}

/* Run kernel `name` once (one thread) with the given buffers (copied in, read back). */
static void run(id<MTLLibrary> lib, const char *name, int nbuf, void **data, const size_t *size)
{
    NSError *err = nil;
    id<MTLFunction> fn = [lib newFunctionWithName:@(name)];
    id<MTLComputePipelineState> ps = fn ? [gpu newComputePipelineStateWithFunction:fn error:&err] : nil;
    id<MTLBuffer> b[8];
    id<MTLCommandBuffer> cb;
    id<MTLComputeCommandEncoder> e;
    if (!ps) {
        fprintf(stderr, "kernel %s: %s\n", name, err.localizedDescription.UTF8String);
        failures++;
        return;
    }
    cb = [queue commandBuffer];
    e = [cb computeCommandEncoder];
    [e setComputePipelineState:ps];
    for (int i = 0; i < nbuf; i++) {
        b[i] = [gpu newBufferWithBytes:data[i] length:size[i] options:MTLResourceStorageModeShared];
        [e setBuffer:b[i] offset:0 atIndex:(NSUInteger)i];
    }
    [e dispatchThreads:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [e endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    for (int i = 0; i < nbuf; i++)
        memcpy(data[i], b[i].contents, size[i]);
}

/* ======================================================================
 * Vertex programs
 * ====================================================================== */

enum { SRC_ZERO = 0, SRC_TEMP = 1, SRC_IN = 2, SRC_CONST = 3 };
enum { M_NOP, M_MOV, M_MUL, M_ADD, M_MAD, M_DP3, M_DPH, M_DP4, M_DST, M_MIN, M_MAX, M_SLT, M_SGE, M_ARL };
enum { I_NOP, I_MOV, I_RCP, I_RCC, I_RSQ, I_EXP, I_LOG, I_LIT };
#define SW_XYZW 0x1B
#define SW(a, b, c, d) (((a) << 6) | ((b) << 4) | ((c) << 2) | (d))
#define MASK_XYZW 0xF

typedef struct {
    int mac, ilu;
    int a_kind, a_reg, a_neg, a_swz;
    int b_kind, b_reg, b_neg, b_swz;
    int c_kind, c_reg, c_neg, c_swz;
    int in_reg, cnum, rel;
    int dst, mac_mask, ilu_mask;
    int out_mask, out_ilu, out_addr, out_is_reg;
    int last;
} Op;

/* Pack one instruction into the NV2A's four dwords (bit layout from the hardware). */
static void pack(const Op *o, uint32_t d[4])
{
    d[0] = 0;
    d[1] = (uint32_t)o->ilu << 25 | (uint32_t)o->mac << 21 | (uint32_t)o->cnum << 13 | (uint32_t)o->in_reg << 9 |
           (uint32_t)o->a_neg << 8 | (uint32_t)o->a_swz;
    d[2] = (uint32_t)o->a_reg << 28 | (uint32_t)o->a_kind << 26 | (uint32_t)o->b_neg << 25 | (uint32_t)o->b_swz << 17 |
           (uint32_t)o->b_reg << 13 | (uint32_t)o->b_kind << 11 | (uint32_t)o->c_neg << 10 | (uint32_t)o->c_swz << 2 |
           (uint32_t)(o->c_reg >> 2);
    d[3] = (uint32_t)(o->c_reg & 3) << 30 | (uint32_t)o->c_kind << 28 | (uint32_t)o->mac_mask << 24 |
           (uint32_t)o->dst << 20 | (uint32_t)o->ilu_mask << 16 | (uint32_t)o->out_mask << 12 |
           (uint32_t)o->out_is_reg << 11 | (uint32_t)o->out_addr << 3 | (uint32_t)o->out_ilu << 2 |
           (uint32_t)o->rel << 1 | (uint32_t)o->last;
}

/* An op with identity swizzles and no masks; fill in the rest. */
static Op op(int mac, int ilu)
{
    Op o;
    memset(&o, 0, sizeof o);
    o.mac = mac;
    o.ilu = ilu;
    o.a_swz = o.b_swz = o.c_swz = SW_XYZW;
    return o;
}

/* Output register numbers. */
enum { O_POS = 0, O_D0 = 3, O_D1 = 4, O_FOG = 5, O_PTS = 6, O_B0 = 7, O_B1 = 8, O_T0 = 9 };

static const char kProgKernel[] =
    "kernel void t_prog(device const float4 *vin [[buffer(0)]], constant float4 *K [[buffer(1)]],\n"
    "                   device float4 *out [[buffer(2)]]) {\n"
    "    float4 v[16];\n"
    "    for (int i = 0; i < 16; i++) v[i] = vin[i];\n"
    "    float4 o[13];\n"
    "    xl_program(v, K, o);\n"
    "    for (int i = 0; i < 13; i++) out[i] = o[i];\n"
    "}\n";

/* Run a program on one vertex; out[13] = the output registers. */
static int run_prog(const Op *ops, int n, const float in[16][4], const float konst[192][4], float out[13][4])
{
    uint32_t ins[32][4];
    XlText t = { 0 };
    id<MTLLibrary> lib;
    float vin[16][4], k[192][4];
    void *data[3] = { vin, k, out };
    size_t size[3] = { sizeof vin, sizeof k, 13 * 16 };
    for (int i = 0; i < n; i++)
        pack(&ops[i], ins[i]);
    if (!xl_emit_vertex(&t, (const uint32_t (*)[4])ins, (unsigned)n)) {
        failures++;
        fprintf(stderr, "emit vertex failed\n");
        return 0;
    }
    lib = build(&t, kProgKernel);
    xl_text_release(&t);
    if (!lib) {
        failures++;
        return 0;
    }
    memset(vin, 0, sizeof vin);
    memset(k, 0, sizeof k);
    if (in)
        memcpy(vin, in, sizeof vin);
    if (konst)
        memcpy(k, konst, sizeof k);
    memset(out, 0x7F, 13 * 16);
    run(lib, "t_prog", 3, data, size);
    return 1;
}

static void test_prog_basics(void)
{
    float in[16][4] = { { 1, 2, 3, 4 }, { 0.5f, -1, 2, 8 } };
    float k[192][4] = { { 10, 20, 30, 40 }, { 2, 2, 2, 2 } };
    float o[13][4];
    Op p[4];

    /* defaults when nothing is written */
    p[0] = op(M_NOP, I_NOP);
    p[0].last = 1;
    if (run_prog(p, 1, in, k, o)) {
        EXPECT(same4(o[O_POS], 0, 0, 0, 0));
        EXPECT(same4(o[O_D0], 0, 0, 0, 1));
        EXPECT(same4(o[O_D1], 0, 0, 0, 1));
        EXPECT(same4(o[O_FOG], 0, 0, 0, 0));
        EXPECT(same4(o[O_PTS], 0, 0, 0, 0));
        EXPECT(same4(o[O_B0], 0, 0, 0, 1));
        EXPECT(same4(o[O_T0 + 3], 0, 0, 0, 1));
    }

    /* MOV oPos, v0 ; MAD oD0, v0, c1, -v1 (with swizzle .wzyx on A) */
    p[0] = op(M_MOV, I_NOP);
    p[0].a_kind = SRC_IN; p[0].in_reg = 0;
    p[0].out_mask = MASK_XYZW; p[0].out_is_reg = 1; p[0].out_addr = O_POS;
    p[1] = op(M_MAD, I_NOP);
    p[1].a_kind = SRC_IN; p[1].in_reg = 0; p[1].a_swz = SW(3, 2, 1, 0);
    p[1].b_kind = SRC_CONST; p[1].cnum = 1;
    p[1].c_kind = SRC_IN; p[1].in_reg = 0;     /* in_reg is shared by A and C: both read v0 */
    p[1].c_neg = 1;
    p[1].out_mask = MASK_XYZW; p[1].out_is_reg = 1; p[1].out_addr = O_D0;
    p[1].last = 1;
    if (run_prog(p, 2, in, k, o)) {
        EXPECT(same4(o[O_POS], 1, 2, 3, 4));
        /* (4,3,2,1)*2 - (1,2,3,4) */
        EXPECT(same4(o[O_D0], 7, 4, 1, -2));
    }

    /* DP4 r0.x, v0, c0 ; DP3 r0.y ; DPH r0.z ; DST; then MOV oT0, r0 */
    p[0] = op(M_DP4, I_NOP);
    p[0].a_kind = SRC_IN; p[0].b_kind = SRC_CONST; p[0].cnum = 0;
    p[0].dst = 0; p[0].mac_mask = 0x8;
    p[1] = op(M_DP3, I_NOP);
    p[1].a_kind = SRC_IN; p[1].b_kind = SRC_CONST;
    p[1].dst = 0; p[1].mac_mask = 0x4;
    p[2] = op(M_DPH, I_NOP);
    p[2].a_kind = SRC_IN; p[2].b_kind = SRC_CONST;
    p[2].dst = 0; p[2].mac_mask = 0x2;
    p[3] = op(M_MOV, I_NOP);
    p[3].a_kind = SRC_TEMP; p[3].a_reg = 0;
    p[3].out_mask = MASK_XYZW; p[3].out_is_reg = 1; p[3].out_addr = O_T0;
    p[3].last = 1;
    if (run_prog(p, 4, in, k, o))
        /* dp4 = 10+40+90+160 = 300, dp3 = 140, dph = 140 + 40 = 180, w untouched 0 */
        EXPECT(same4(o[O_T0], 300, 140, 180, 0));

    /* DST, MIN, MAX, SLT, SGE, MUL, ADD into separate outputs */
    {
        Op q[6];
        int outs[6] = { O_T0, O_T0 + 1, O_T0 + 2, O_T0 + 3, O_B0, O_B1 };
        int macs[6] = { M_DST, M_MIN, M_MAX, M_SLT, M_SGE, M_MUL };
        for (int i = 0; i < 6; i++) {
            q[i] = op(macs[i], I_NOP);
            q[i].a_kind = SRC_IN; q[i].in_reg = 0;
            q[i].b_kind = SRC_IN;     /* B also reads v0 (in_reg shared): use swizzle to vary */
            q[i].b_swz = SW(3, 1, 0, 2);   /* (4, 2, 1, 3) */
            q[i].out_mask = MASK_XYZW; q[i].out_is_reg = 1; q[i].out_addr = outs[i];
        }
        q[5].last = 1;
        if (run_prog(q, 6, in, k, o)) {
            EXPECT(same4(o[O_T0], 1, 4, 3, 3));          /* (1, Ay*By, Az, Bw) */
            EXPECT(same4(o[O_T0 + 1], 1, 2, 1, 3));
            EXPECT(same4(o[O_T0 + 2], 4, 2, 3, 4));
            EXPECT(same4(o[O_T0 + 3], 1, 0, 0, 0));      /* A < B */
            EXPECT(same4(o[O_B0], 0, 1, 1, 1));          /* A >= B */
            EXPECT(same4(o[O_B1], 4, 4, 3, 12));
        }
    }
    /* ADD uses A and C */
    p[0] = op(M_ADD, I_NOP);
    p[0].a_kind = SRC_CONST; p[0].cnum = 0;
    p[0].c_kind = SRC_IN; p[0].in_reg = 1;
    p[0].out_mask = MASK_XYZW; p[0].out_is_reg = 1; p[0].out_addr = O_D1;
    p[0].last = 1;
    if (run_prog(p, 1, in, k, o))
        EXPECT(same4(o[O_D1], 10.5f, 19, 32, 48));
}

static void test_prog_ilu(void)
{
    float in[16][4] = { { 4, 0, -8, 2 }, { 2.5f, 0.5f, 3, 2 } };
    float o[13][4];
    const float M = 1.884467e19f, m = 5.42101e-20f;
    int ilus[6] = { I_RCP, I_RSQ, I_EXP, I_LOG, I_MOV, I_RCC };
    int outs[6] = { O_T0, O_T0 + 1, O_T0 + 2, O_T0 + 3, O_B0, O_B1 };
    Op p[8];
    for (int i = 0; i < 6; i++) {
        p[i] = op(M_NOP, ilus[i]);
        p[i].c_kind = SRC_IN; p[i].in_reg = 0;
        p[i].out_mask = MASK_XYZW; p[i].out_is_reg = 1; p[i].out_addr = outs[i]; p[i].out_ilu = 1;
    }
    p[5].last = 1;
    if (run_prog(p, 6, in, NULL, o)) {
        EXPECT(same4(o[O_T0], 0.25f, 0.25f, 0.25f, 0.25f));
        EXPECT(same4(o[O_T0 + 1], 0.5f, 0.5f, 0.5f, 0.5f));
        EXPECT(same4(o[O_T0 + 2], 16, 0, 16, 1));
        EXPECT(same4(o[O_T0 + 3], 2, 1, 2, 1));
        EXPECT(same4(o[O_B0], 4, 0, -8, 2));
        EXPECT(same4(o[O_B1], 0.25f, 0.25f, 0.25f, 0.25f));
    }
    /* x = 0: RCP and RSQ give M, LOG gives (-M, 1, -M, 1); swizzle .yyyy picks the zero */
    for (int i = 0; i < 4; i++) {
        p[i] = op(M_NOP, (int[]){ I_RCP, I_RSQ, I_LOG, I_RCC }[i]);
        p[i].c_kind = SRC_IN; p[i].in_reg = 0; p[i].c_swz = SW(1, 1, 1, 1);
        p[i].out_mask = MASK_XYZW; p[i].out_is_reg = 1; p[i].out_addr = O_T0 + i; p[i].out_ilu = 1;
    }
    p[3].last = 1;
    if (run_prog(p, 4, in, NULL, o)) {
        EXPECT(same4(o[O_T0], M, M, M, M));
        EXPECT(same4(o[O_T0 + 1], M, M, M, M));
        EXPECT(same4(o[O_T0 + 2], -M, 1, -M, 1));
        EXPECT(same4(o[O_T0 + 3], M, M, M, M));
    }
    /* RCC clamps tiny results up to m, sign kept; LOG of a negative uses the magnitude; EXP of 2.5 */
    {
        float big[16][4] = { { -1e30f, -0.375f, 2.5f, 0 } };
        int il[3] = { I_RCC, I_LOG, I_EXP };
        for (int i = 0; i < 3; i++) {
            p[i] = op(M_NOP, il[i]);
            p[i].c_kind = SRC_IN; p[i].in_reg = 0; p[i].c_swz = SW(i, i, i, i);
            p[i].out_mask = MASK_XYZW; p[i].out_is_reg = 1; p[i].out_addr = O_T0 + i; p[i].out_ilu = 1;
        }
        p[2].last = 1;
        if (run_prog(p, 3, big, NULL, o)) {
            EXPECT(same4(o[O_T0], -m, -m, -m, -m));
            /* 0.375 = 1.5 * 2^-2 */
            EXPECT(same4(o[O_T0 + 1], -2, 1.5f, log2f(0.375f), 1));
            EXPECT(same4(o[O_T0 + 2], 4, 0.5f, exp2f(2.5f), 1));
        }
    }
    /* LIT: (1, max(x,0), y^w when x > 0 and y > 0, 1) */
    {
        float lit[16][4] = { { 0.5f, 4, 0, 0.5f }, { -1, 4, 0, 2 }, { 0.5f, -2, 0, 2 } };
        for (int i = 0; i < 3; i++) {
            p[i] = op(M_NOP, I_LIT);
            p[i].c_kind = SRC_IN; p[i].in_reg = i;
            p[i].out_mask = MASK_XYZW; p[i].out_is_reg = 1; p[i].out_addr = O_T0 + i; p[i].out_ilu = 1;
        }
        p[2].last = 1;
        if (run_prog(p, 3, lit, NULL, o)) {
            EXPECT(same4(o[O_T0], 1, 0.5f, 2, 1));
            EXPECT(same4(o[O_T0 + 1], 1, 0, 0, 1));
            EXPECT(same4(o[O_T0 + 2], 1, 0.5f, 0, 1));
        }
    }
}

static void test_prog_paired(void)
{
    float in[16][4] = { { 1, 2, 3, 4 }, { 8, 0, 0, 0 } };
    float k[192][4];
    float o[13][4];
    Op p[6];
    memset(k, 0, sizeof k);
    for (int i = 0; i < 192; i++)
        k[i][0] = (float)i;

    /* MAC and ILU in one instruction: the ILU result goes to r1, the MAC to its destination */
    p[0] = op(M_MOV, I_RCP);
    p[0].a_kind = SRC_IN; p[0].in_reg = 0;
    p[0].c_kind = SRC_IN; p[0].c_swz = SW(3, 3, 3, 3);   /* x = 4 */
    p[0].dst = 2; p[0].mac_mask = MASK_XYZW; p[0].ilu_mask = MASK_XYZW;
    p[1] = op(M_MOV, I_NOP);
    p[1].a_kind = SRC_TEMP; p[1].a_reg = 2;
    p[1].out_mask = MASK_XYZW; p[1].out_is_reg = 1; p[1].out_addr = O_T0;
    p[2] = op(M_MOV, I_NOP);
    p[2].a_kind = SRC_TEMP; p[2].a_reg = 1;
    p[2].out_mask = MASK_XYZW; p[2].out_is_reg = 1; p[2].out_addr = O_T0 + 1;
    p[2].last = 1;
    if (run_prog(p, 3, in, NULL, o)) {
        EXPECT(same4(o[O_T0], 1, 2, 3, 4));
        EXPECT(same4(o[O_T0 + 1], 0.25f, 0.25f, 0.25f, 0.25f));
    }

    /* ILU alone writes the destination; where MAC and ILU write the same register the ILU wins:
     * MAC writes r3.xy, ILU (no MAC op) cannot pair, so use dst with masks: MAC r3.xyz = v0, then
     * an ILU-only instruction r3.yz = rcp(4) */
    p[0] = op(M_MOV, I_NOP);
    p[0].a_kind = SRC_IN;
    p[0].dst = 3; p[0].mac_mask = 0xE;
    p[1] = op(M_NOP, I_RCP);
    p[1].c_kind = SRC_IN; p[1].c_swz = SW(3, 3, 3, 3);
    p[1].dst = 3; p[1].ilu_mask = 0x6;
    p[2] = op(M_MOV, I_NOP);
    p[2].a_kind = SRC_TEMP; p[2].a_reg = 3;
    p[2].out_mask = MASK_XYZW; p[2].out_is_reg = 1; p[2].out_addr = O_D0;
    p[2].last = 1;
    if (run_prog(p, 3, in, NULL, o))
        EXPECT(same4(o[O_D0], 1, 0.25f, 0.25f, 0));

    /* destination 12 is oPos; an output write to oPos in the same instruction lands after it */
    p[0] = op(M_MOV, I_NOP);
    p[0].a_kind = SRC_IN;
    p[0].dst = 12; p[0].mac_mask = MASK_XYZW;
    p[0].out_mask = 0x1; p[0].out_is_reg = 1; p[0].out_addr = O_POS;  /* w only, from the same MAC */
    p[1] = op(M_ADD, I_NOP);
    p[1].a_kind = SRC_TEMP; p[1].a_reg = 12;           /* temp 12 reads oPos */
    p[1].c_kind = SRC_IN; p[1].in_reg = 0;
    p[1].out_mask = MASK_XYZW; p[1].out_is_reg = 1; p[1].out_addr = O_D1;
    p[1].last = 1;
    if (run_prog(p, 2, in, NULL, o)) {
        EXPECT(same4(o[O_POS], 1, 2, 3, 4));
        EXPECT(same4(o[O_D1], 2, 4, 6, 8));
    }

    /* ARL then relative constant read: a0 = floor(1.0 + 0.001) = 1, c[5 + a0] = c6 */
    {
        float v1[16][4] = { { 1.0f, 0, 0, 0 } };
        p[0] = op(M_ARL, I_NOP);
        p[0].a_kind = SRC_IN;
        p[1] = op(M_MOV, I_NOP);
        p[1].a_kind = SRC_CONST; p[1].cnum = 5; p[1].rel = 1;
        p[1].out_mask = MASK_XYZW; p[1].out_is_reg = 1; p[1].out_addr = O_T0;
        p[2] = op(M_MOV, I_NOP);
        p[2].a_kind = SRC_CONST; p[2].cnum = 191; p[2].rel = 1;     /* 192 clamps to 191 */
        p[2].out_mask = MASK_XYZW; p[2].out_is_reg = 1; p[2].out_addr = O_T0 + 1;
        p[3] = op(M_MOV, I_NOP);
        p[3].a_kind = SRC_CONST; p[3].cnum = 200;                    /* direct above 191 reads c191 */
        p[3].out_mask = MASK_XYZW; p[3].out_is_reg = 1; p[3].out_addr = O_T0 + 2;
        p[3].last = 1;
        if (run_prog(p, 4, v1, k, o)) {
            EXPECT(same4(o[O_T0], 6, 0, 0, 0));
            EXPECT(same4(o[O_T0 + 1], 191, 0, 0, 0));
            EXPECT(same4(o[O_T0 + 2], 191, 0, 0, 0));
        }
        /* negative a0 clamps the read to c0; ARL with a value just below an integer */
        {
            float v2[16][4] = { { -3.0f, 0, 0, 0 }, { 1.9995f, 0, 0, 0 } };
            p[0] = op(M_ARL, I_NOP);
            p[0].a_kind = SRC_IN; p[0].in_reg = 0;
            p[1] = op(M_MOV, I_NOP);
            p[1].a_kind = SRC_CONST; p[1].cnum = 1; p[1].rel = 1;
            p[1].out_mask = MASK_XYZW; p[1].out_is_reg = 1; p[1].out_addr = O_T0;
            p[2] = op(M_ARL, I_NOP);
            p[2].a_kind = SRC_IN; p[2].in_reg = 1;
            p[3] = op(M_MOV, I_NOP);
            p[3].a_kind = SRC_CONST; p[3].cnum = 10; p[3].rel = 1;
            p[3].out_mask = MASK_XYZW; p[3].out_is_reg = 1; p[3].out_addr = O_T0 + 1;
            p[3].last = 1;
            if (run_prog(p, 4, v2, k, o)) {
                EXPECT(same4(o[O_T0], 0, 0, 0, 0));
                EXPECT(same4(o[O_T0 + 1], 12, 0, 0, 0));
            }
        }
    }

    /* a constant write is seen by later instructions of the same vertex */
    p[0] = op(M_MOV, I_NOP);
    p[0].a_kind = SRC_IN; p[0].in_reg = 1;
    p[0].out_mask = MASK_XYZW; p[0].out_is_reg = 0; p[0].out_addr = 7;     /* c7 = v1 */
    p[1] = op(M_MOV, I_NOP);
    p[1].a_kind = SRC_CONST; p[1].cnum = 7;
    p[1].out_mask = MASK_XYZW; p[1].out_is_reg = 1; p[1].out_addr = O_T0;
    p[1].last = 1;
    if (run_prog(p, 2, in, k, o))
        EXPECT(same4(o[O_T0], 8, 0, 0, 0));

    /* FINAL ends the program: the instruction after it does not run */
    p[0] = op(M_MOV, I_NOP);
    p[0].a_kind = SRC_IN;
    p[0].out_mask = MASK_XYZW; p[0].out_is_reg = 1; p[0].out_addr = O_T0;
    p[0].last = 1;
    p[1] = op(M_MOV, I_NOP);
    p[1].a_kind = SRC_IN; p[1].in_reg = 1;
    p[1].out_mask = MASK_XYZW; p[1].out_is_reg = 1; p[1].out_addr = O_T0;
    {
        uint32_t ins[2][4];
        pack(&p[0], ins[0]);
        pack(&p[1], ins[1]);
        EXPECT(xl_prog_length((const uint32_t (*)[4])ins, 0, 2) == 1);
        EXPECT(xl_prog_length((const uint32_t (*)[4])ins, 1, 2) == 1);
        EXPECT(xl_prog_length((const uint32_t (*)[4])ins, 2, 2) == 0);
        EXPECT(xl_prog_key((const uint32_t (*)[4])ins, 1) != 0);
        EXPECT(xl_prog_key((const uint32_t (*)[4])ins, 1) != xl_prog_key((const uint32_t (*)[4])ins + 1, 1));
        EXPECT(xl_prog_key((const uint32_t (*)[4])ins, 1) == xl_prog_key((const uint32_t (*)[4])ins, 1));
    }
    /* write masks and negate on an output; output registers 1, 2, 13+ are not written */
    p[0] = op(M_MOV, I_NOP);
    p[0].a_kind = SRC_IN; p[0].a_neg = 1;
    p[0].out_mask = 0xA; p[0].out_is_reg = 1; p[0].out_addr = O_T0;     /* x and z */
    p[1] = op(M_MOV, I_NOP);
    p[1].a_kind = SRC_IN;
    p[1].out_mask = MASK_XYZW; p[1].out_is_reg = 1; p[1].out_addr = 1;
    p[2] = op(M_MOV, I_NOP);
    p[2].a_kind = SRC_IN;
    p[2].out_mask = MASK_XYZW; p[2].out_is_reg = 1; p[2].out_addr = 13;
    p[2].last = 1;
    if (run_prog(p, 3, in, NULL, o)) {
        EXPECT(same4(o[O_T0], -1, 0, -3, 1));
        EXPECT(same4(o[O_POS], 0, 0, 0, 0));
    }
}

/* ======================================================================
 * Placement: screen position to clip space (paths, snap, depth)
 * ====================================================================== */

static const char kPlaceKernel[] =
    "kernel void t_place(device const float4 *in [[buffer(0)]], constant XlVertexParams &P [[buffer(1)]],\n"
    "                    device float4 *out [[buffer(2)]]) {\n"
    "    for (int i = 0; i < 8; i++) out[i] = xl_place(in[i].xyz, in[i].w, P);\n"
    "}\n";

static void place(const float in[8][4], const XlVertexParams *vp, float out[8][4])
{
    XlText t = { 0 };
    id<MTLLibrary> lib;
    float a[8][4];
    XlVertexParams p = *vp;
    void *data[3] = { a, &p, out };
    size_t size[3] = { sizeof a, sizeof p, 8 * 16 };
    memcpy(a, in, sizeof a);
    if (!xl_emit_vertex(&t, NULL, 0)) {
        failures++;
        return;
    }
    lib = build(&t, kPlaceKernel);
    xl_text_release(&t);
    if (lib)
        run(lib, "t_place", 3, data, size);
    else
        failures++;
}

static void test_place(void)
{
    XlVertexParams vp;
    float in[8][4] = { { 0, 0, 0, 1 }, { 640, 480, 0xFFFFFF, 1 }, { 320.3f, 10.0f, 0, 2 }, { 100, 100, 0, -1 },
                       { 0.5f, 0.5f, 0, 1 }, { 10.53125f, 0, 0, 1 }, { 3.03f, 0, 0, 1 }, { -3.03f, 0, 0, 1 } };
    float o[8][4];
    memset(&vp, 0, sizeof vp);
    vp.target[0] = 2.0f / 640;
    vp.target[1] = 2.0f / 480;
    vp.target[2] = 1.0f / 0xFFFFFF;
    vp.pix[0] = vp.pix[1] = 1;
    vp.pix[2] = vp.pix[3] = 0.5f;            /* 1x */
    place(in, &vp, o);
    EXPECT(same4(o[0], -1, 1, 0, 1));
    EXPECT(same4(o[1], 1, -1, 1, 1));
    /* x quantised to 1/16 toward zero: 320.25; clip = (2x/W - 1) w */
    EXPECT(same4(o[2], (320.25f * (2.0f / 640) - 1) * 2, (1 - 10.0f * (2.0f / 480)) * 2, 0, 2));
    /* w <= 0: no snap */
    EXPECT(same4(o[3], (100 * (2.0f / 640) - 1) * -1, (1 - 100 * (2.0f / 480)) * -1, 0, -1));
    /* at 1x half pixels stay where they are */
    EXPECT(same4(o[4], 0.5f * (2.0f / 640) - 1, 1 - 0.5f * (2.0f / 480), 0, 1));
    /* 10.53125 quantises to 10.5 and is on the 1/32 grid: offset 0.5 is inside [-0.484, 0.5] at 1x */
    EXPECT(same4(o[5], 10.5f * (2.0f / 640) - 1, 1, 0, 1));
    /* negative positions truncate toward zero */
    EXPECT(same4(o[6], 3.0f * (2.0f / 640) - 1, 1, 0, 1));
    EXPECT(same4(o[7], -3.0f * (2.0f / 640) - 1, 1, 0, 1));

    /* 4x: h = 0.125. A whole-pixel edge (offset 0) stays; a half-pixel edge moves to +h; a vertex
     * off the 1/32 grid only gets quantised. */
    vp.pix[2] = vp.pix[3] = 0.125f;
    {
        float in2[8][4] = { { 10.0f, 0, 0, 1 }, { 10.5f, 0, 0, 1 }, { 10.53125f, 0, 0, 1 }, { 10.6f, 0, 0, 1 },
                            { 10.46875f, 0, 0, 1 }, { 0, 0, 0, 1 }, { 0, 0, 0, 1 }, { 0, 0, 0, 1 } };
        place(in2, &vp, o);
        EXPECT(same4(o[0], 10.0f * (2.0f / 640) - 1, 1, 0, 1));
        EXPECT(same4(o[1], 10.125f * (2.0f / 640) - 1, 1, 0, 1));
        EXPECT(same4(o[2], 10.125f * (2.0f / 640) - 1, 1, 0, 1));
        EXPECT(same4(o[3], 10.5625f * (2.0f / 640) - 1, 1, 0, 1));   /* off grid: quantised only */
        /* 10.46875 quantises to 10.4375: fraction not 0 / 0.5, so quantised only */
        EXPECT(same4(o[4], 10.4375f * (2.0f / 640) - 1, 1, 0, 1));
    }

    /* fixed function: composite, divide, offset, AA; pre-transformed: w = 1 / pos.w */
    {
        XlText t = { 0 };
        id<MTLLibrary> lib;
        static const char kPathKernel[] =
            "kernel void t_paths(device const float4 *in [[buffer(0)]], constant XlVertexParams &P [[buffer(1)]],\n"
            "                    device float4 *out [[buffer(2)]]) {\n"
            "    float3 s; float w;\n"
            "    xl_screen_fixed(in[0], P, s, w); out[0] = float4(s, w);\n"
            "    xl_screen_pre(in[1], s, w); out[1] = float4(s, w);\n"
            "    xl_screen_pre(in[2], s, w); out[2] = float4(s, w);\n"
            "    xl_screen_program(in[3], P, s, w); out[3] = float4(s, w);\n"
            "    xl_screen_pre(in[4], s, w); out[4] = float4(s, w);\n"
            "}\n";
        float a[5][4] = { { 1, 2, 3, 1 }, { 5, 6, 0.25f, 4 }, { 5, 6, 0.25f, -2 }, { 10, 20, 30, 2 }, { 1, 1, 1, 1e9f } };
        float r[5][4];
        void *data[3] = { a, &vp, r };
        size_t size[3] = { sizeof a, sizeof vp, sizeof r };
        memset(&vp, 0, sizeof vp);
        /* scale x by 2, y by 3, z copy, w = 2 */
        vp.xf[0][0] = 2; vp.xf[1][1] = 3; vp.xf[2][2] = 1; vp.xf[3][3] = 2;
        vp.xf_off[0] = 100; vp.xf_off[1] = 50; vp.xf_off[2] = 0.5f;
        vp.pix[0] = 2; vp.pix[1] = 2;
        if (xl_emit_vertex(&t, NULL, 0) && (lib = build(&t, kPathKernel))) {
            run(lib, "t_paths", 3, data, size);
            EXPECT(same4(r[0], (2.0f / 2 + 100) * 2, (6.0f / 2 + 50) * 2, 3.0f / 2 + 0.5f, 2));
            EXPECT(same4(r[1], 5, 6, 0.25f, 0.25f));
            EXPECT(same4(r[2], 5, 6, 0.25f, 1));
            EXPECT(same4(r[3], 20, 40, 30, 2));
            EXPECT(same4(r[4], 1, 1, 1, 1e-6f));       /* w under 1e-6 becomes 1e-6 */
        } else {
            failures++;
        }
        xl_text_release(&t);
    }
}

/* ======================================================================
 * Combiners
 * ====================================================================== */

/* input byte: register, alpha flag, mapping */
#define IN(reg, alpha, map) ((uint32_t)(reg) | (uint32_t)(alpha) << 4 | (uint32_t)(map) << 5)
#define ICW(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
/* output word: cd dest, ab dest, sum dest, flags (bit 12 cd dot, 13 ab dot, 14 mux, 17..15 scale, 18/19 blue->alpha) */
#define OCW(cd, ab, sum) ((uint32_t)(cd) | (uint32_t)(ab) << 4 | (uint32_t)(sum) << 8)
enum { R_ZERO, R_C0, R_C1, R_FOG, R_V0, R_V1, R_T0 = 8, R_T1, R_T2, R_T3, R_R0, R_R1, R_SUM, R_PROD };
enum { MAP_UID, MAP_UINV, MAP_EXPN, MAP_EXPNEG, MAP_HALF, MAP_HALFNEG, MAP_SID, MAP_SNEG };

/* Final combiner that outputs register `reg` as is (A = 0 -> C, so out = C + D with D = 0). */
static void final_passes(XlCombState *cs, int reg)
{
    cs->w[XL_CS_FINAL0] = ICW(IN(R_ZERO, 0, 0), IN(R_ZERO, 0, 0), IN(reg, 0, 0), IN(R_ZERO, 0, 0));
    cs->w[XL_CS_FINAL1] = ICW(IN(R_ZERO, 0, 0), IN(R_ZERO, 0, 0), IN(reg, 1, 0), 0);
}

static const char kCombKernel[] =
    "kernel void t_comb(device const float4 *in [[buffer(0)]], constant XlPixelParams &P [[buffer(1)]],\n"
    "                   device float4 *out [[buffer(2)]]) {\n"
    "    float4 t[4] = { in[0], in[1], in[2], in[3] };\n"
    "    out[0] = xl_combine(t, in[4], in[5], in[6].x, P);\n"
    "    for (int i = 0; i < 4; i++) out[1 + i] = float4(xl_alpha_pass(in[7][i], P) ? 1.0 : 0.0);\n"
    "}\n";

typedef struct {
    float t[4][4], v0[4], v1[4], fog[4], alpha[4];
} CombIn;

/* Run the combiners of cs on the given inputs; returns the final colour (and alpha-test results). */
static int combine(const XlCombState *cs, int round, const CombIn *ci, const XlPixelParams *pp, float out[9][4])
{
    XlText t = { 0 };
    id<MTLLibrary> lib;
    CombIn a = *ci;
    XlPixelParams p = *pp;
    void *data[3] = { &a, &p, out };
    size_t size[3] = { sizeof a, sizeof p, 9 * 16 };
    if (!xl_emit_pixel_var(&t, cs, round, XL_VAR_DISCARD)) {
        failures++;
        return 0;
    }
    lib = build(&t, kCombKernel);
    xl_text_release(&t);
    if (!lib) {
        failures++;
        return 0;
    }
    run(lib, "t_comb", 3, data, size);
    return 1;
}

static void stage_count(XlCombState *cs, int n, uint32_t extra) { cs->w[XL_CS_CONTROL] = (uint32_t)n | extra; }

static void test_combiners(void)
{
    XlCombState cs;
    XlPixelParams pp;
    CombIn ci;
    float o[9][4];
    memset(&ci, 0, sizeof ci);
    memset(&pp, 0, sizeof pp);
    pp.test[0] = 0x207;
    ci.t[0][0] = 0.5f; ci.t[0][1] = 0.25f; ci.t[0][2] = 1.0f; ci.t[0][3] = 0.75f;
    ci.v0[0] = 0.2f; ci.v0[1] = 0.4f; ci.v0[2] = 0.6f; ci.v0[3] = 0.8f;
    ci.v1[0] = 0.1f; ci.v1[1] = 0.1f; ci.v1[2] = 0.1f; ci.v1[3] = 0.3f;
    for (int i = 0; i < 8; i++) {
        pp.k0[i][0] = 0.1f * (float)(i + 1);
        pp.k0[i][3] = 1.0f;
        pp.k1[i][1] = 0.5f;
    }

    /* no general stages: the final combiner outputs v0 */
    memset(&cs, 0, sizeof cs);
    final_passes(&cs, R_V0);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.2f, 0.4f, 0.6f, 0.8f));

    /* stage 0: r0.rgb = t0 * v0 (AB), alpha r0.a = t0.a * v0.a; final outputs r0 */
    memset(&cs, 0, sizeof cs);
    stage_count(&cs, 1, 0);
    cs.w[XL_CS_COLOR_IN(0)] = ICW(IN(R_T0, 0, 0), IN(R_V0, 0, 0), 0, 0);
    cs.w[XL_CS_COLOR_OUT(0)] = OCW(0, R_R0, 0);
    cs.w[XL_CS_ALPHA_IN(0)] = ICW(IN(R_T0, 1, 0), IN(R_V0, 1, 0), 0, 0);
    cs.w[XL_CS_ALPHA_OUT(0)] = OCW(0, R_R0, 0);
    final_passes(&cs, R_R0);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.1f, 0.1f, 0.6f, 0.6f));

    /* r0 starts as (0, 0, 0, t0.a): a stage that writes nothing leaves the final r0 = that */
    memset(&cs, 0, sizeof cs);
    stage_count(&cs, 1, 0);
    final_passes(&cs, R_R0);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0, 0, 0, 0.75f));

    /* mappings, applied to the input then multiplied by 1 (unsigned invert of zero = 1) */
    {
        static const int maps[8] = { MAP_UID, MAP_UINV, MAP_EXPN, MAP_EXPNEG, MAP_HALF, MAP_HALFNEG, MAP_SID, MAP_SNEG };
        /* input x = t1 = (-0.5, 0.25, 0.75, 1); expected per mapping, then clamped to [-1, 1] by the stage,
         * then the final combiner clamps to [0, 1] */
        float x[4] = { -0.5f, 0.25f, 0.75f, 1.0f };
        for (int k = 0; k < 8; k++) {
            float want[3];
            memcpy(ci.t[1], x, sizeof x);
            memset(&cs, 0, sizeof cs);
            stage_count(&cs, 1, 0);
            cs.w[XL_CS_COLOR_IN(0)] = ICW(IN(R_T1, 0, maps[k]), IN(R_ZERO, 0, MAP_UINV), 0, 0);
            cs.w[XL_CS_COLOR_OUT(0)] = OCW(0, R_R1, 0);
            final_passes(&cs, R_R1);
            for (int c = 0; c < 3; c++) {
                float v = x[c], p = fmaxf(v, 0), r;
                switch (maps[k]) {
                case MAP_UID: r = p; break;
                case MAP_UINV: r = 1 - fminf(p, 1); break;
                case MAP_EXPN: r = 2 * p - 1; break;
                case MAP_EXPNEG: r = 1 - 2 * p; break;
                case MAP_HALF: r = p - 0.5f; break;
                case MAP_HALFNEG: r = 0.5f - p; break;
                case MAP_SID: r = v; break;
                default: r = -v; break;
                }
                want[c] = fminf(fmaxf(r, 0), 1);
            }
            if (combine(&cs, 1, &ci, &pp, o)) {
                checks++;
                if (!same4(o[0], want[0], want[1], want[2], 0)) {
                    failures++;
                    fprintf(stderr, "FAIL mapping %d\n", k);
                }
            }
        }
    }

    /* signed values survive between stages: stage 0 r1 = -(t0) (signed negate), stage 1 r1 = -r1 * 1 */
    memset(&cs, 0, sizeof cs);
    stage_count(&cs, 2, 0);
    cs.w[XL_CS_COLOR_IN(0)] = ICW(IN(R_T0, 0, MAP_SNEG), IN(R_ZERO, 0, MAP_UINV), 0, 0);
    cs.w[XL_CS_COLOR_OUT(0)] = OCW(0, R_R1, 0);
    cs.w[XL_CS_COLOR_IN(1)] = ICW(IN(R_R1, 0, MAP_SNEG), IN(R_ZERO, 0, MAP_UINV), 0, 0);
    cs.w[XL_CS_COLOR_OUT(1)] = OCW(0, R_R1, 0);
    final_passes(&cs, R_R1);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.5f, 0.25f, 1.0f, 0));

    /* dot products: AB = dot(t0, v0) in every channel; CD product; SUM = AB + CD into r0 with scale x2 */
    memset(&cs, 0, sizeof cs);
    stage_count(&cs, 1, 0);
    cs.w[XL_CS_COLOR_IN(0)] = ICW(IN(R_T0, 0, 0), IN(R_V0, 0, 0), IN(R_V1, 0, 0), IN(R_ZERO, 0, MAP_UINV));
    cs.w[XL_CS_COLOR_OUT(0)] = OCW(R_V1, R_T3, R_R0) | 1u << 13 | 2u << 15;
    final_passes(&cs, R_T3);
    if (combine(&cs, 1, &ci, &pp, o)) {
        float d = 0.5f * 0.2f + 0.25f * 0.4f + 1.0f * 0.6f;   /* 0.8 */
        EXPECT(same4(o[0], 1, 1, 1, 0));                   /* 2 x 0.8 clamped to 1 in the final */
        (void)d;
    }
    final_passes(&cs, R_V1);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.2f, 0.2f, 0.2f, 0.3f));       /* 2 x 0.1 x 1; the alpha portion left v1.a = 0.3 */

    /* scale and bias table, on AB = t0.r (0.5) times one: none, -0.5, x2, (-0.5)x2, x4, x0.5 */
    {
        static const struct { uint32_t code; float want; } sb[] = {
            { 0, 0.5f }, { 1, 0.0f }, { 2, 1.0f }, { 3, 0.0f }, { 4, 1.0f }, { 6, 0.25f }, { 5, 0.5f }, { 7, 0.5f } };
        for (unsigned k = 0; k < sizeof sb / sizeof sb[0]; k++) {
            memset(&cs, 0, sizeof cs);
            stage_count(&cs, 1, 0);
            cs.w[XL_CS_COLOR_IN(0)] = ICW(IN(R_T0, 0, 0), IN(R_ZERO, 0, MAP_UINV), 0, 0);
            cs.w[XL_CS_COLOR_OUT(0)] = OCW(0, R_R1, 0) | sb[k].code << 15;
            final_passes(&cs, R_R1);
            if (combine(&cs, 1, &ci, &pp, o)) {
                checks++;
                if (fabsf(o[0][0] - sb[k].want) > 1e-6f) {
                    failures++;
                    fprintf(stderr, "FAIL scale code %u: %g want %g\n", sb[k].code, o[0][0], sb[k].want);
                }
            }
        }
    }

    /* mux: SUM = r0.a >= 0.5 ? CD : AB (control bit 8 set). r0.a = t0.a = 0.75 -> CD = v1 */
    memset(&cs, 0, sizeof cs);
    stage_count(&cs, 1, 1u << 8);
    cs.w[XL_CS_COLOR_IN(0)] = ICW(IN(R_V0, 0, 0), IN(R_ZERO, 0, MAP_UINV), IN(R_V1, 0, 0), IN(R_ZERO, 0, MAP_UINV));
    cs.w[XL_CS_COLOR_OUT(0)] = OCW(0, 0, R_R1) | 1u << 14;
    final_passes(&cs, R_R1);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.1f, 0.1f, 0.1f, 0));
    /* LSB rule (bit 8 clear): 0.75 * 255 = 191.25 -> 191, odd -> CD */
    stage_count(&cs, 1, 0);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.1f, 0.1f, 0.1f, 0));
    /* t0.a = 0.8 -> 204, even -> AB = v0 */
    ci.t[0][3] = 0.8f;
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.2f, 0.4f, 0.6f, 0));
    ci.t[0][3] = 0.75f;

    /* without mux, SUM = AB + CD, clamped to [-1, 1] after scale */
    cs.w[XL_CS_COLOR_OUT(0)] = OCW(0, 0, R_R1);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.3f, 0.5f, 0.7f, 0));

    /* blue to alpha: AB = t0 * 1 into r1 with bit 19: r1.a = AB.b = 1.0; CD = v0 into t2 with bit 18 */
    memset(&cs, 0, sizeof cs);
    stage_count(&cs, 1, 0);
    cs.w[XL_CS_COLOR_IN(0)] = ICW(IN(R_T0, 0, 0), IN(R_ZERO, 0, MAP_UINV), IN(R_V0, 0, 0), IN(R_ZERO, 0, MAP_UINV));
    cs.w[XL_CS_COLOR_OUT(0)] = OCW(R_T2, R_R1, 0) | 1u << 19 | 1u << 18;
    cs.w[XL_CS_ALPHA_IN(0)] = ICW(IN(R_ZERO, 0, MAP_UINV), IN(R_ZERO, 0, MAP_UINV), 0, 0);
    cs.w[XL_CS_ALPHA_OUT(0)] = OCW(0, R_R1, 0);     /* alpha AB = 1 into r1.a, replaced by the blue */
    final_passes(&cs, R_R1);
    ci.t[0][2] = 0.4f;
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.5f, 0.25f, 0.4f, 0.4f));
    final_passes(&cs, R_T2);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.2f, 0.4f, 0.6f, 0.6f));
    ci.t[0][2] = 1.0f;

    /* the alpha portion: blue when the alpha flag is clear; alpha mapping invert */
    memset(&cs, 0, sizeof cs);
    stage_count(&cs, 1, 0);
    cs.w[XL_CS_ALPHA_IN(0)] = ICW(IN(R_V0, 0, 0), IN(R_V1, 1, MAP_UINV), 0, 0);   /* v0.b * (1 - v1.a) */
    cs.w[XL_CS_ALPHA_OUT(0)] = OCW(0, R_R1, 0);
    final_passes(&cs, R_R1);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0, 0, 0, 0.6f * 0.7f));

    /* inputs of a stage are read before its outputs are written: AB = r1 into r1 and CD reads r1 too */
    memset(&cs, 0, sizeof cs);
    stage_count(&cs, 2, 0);
    cs.w[XL_CS_COLOR_IN(0)] = ICW(IN(R_V0, 0, 0), IN(R_ZERO, 0, MAP_UINV), 0, 0);
    cs.w[XL_CS_COLOR_OUT(0)] = OCW(0, R_R1, 0);
    cs.w[XL_CS_COLOR_IN(1)] = ICW(IN(R_R1, 0, 0), IN(R_R1, 0, 0), IN(R_R1, 0, 0), IN(R_ZERO, 0, MAP_UINV));
    cs.w[XL_CS_COLOR_OUT(1)] = OCW(R_T1, R_R1, 0);
    final_passes(&cs, R_T1);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.2f, 0.4f, 0.6f, 1));       /* t1.a is the stage input's (1) */
    /* the same register named twice: SUM wins over CD over AB */
    cs.w[XL_CS_COLOR_OUT(1)] = OCW(R_R1, R_R1, R_R1);
    final_passes(&cs, R_R1);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.2f + 0.04f, 0.4f + 0.16f, 0.6f + 0.36f, 0));

    /* c0 per stage with CONTROL bit 12, else stage 0's for every stage */
    memset(&cs, 0, sizeof cs);
    stage_count(&cs, 3, 0);
    for (int s = 0; s < 3; s++) {
        cs.w[XL_CS_COLOR_IN(s)] = ICW(IN(R_C0, 0, 0), IN(R_ZERO, 0, MAP_UINV), IN(R_R1, 0, 0), IN(R_ZERO, 0, MAP_UINV));
        cs.w[XL_CS_COLOR_OUT(s)] = OCW(0, 0, R_R1);
    }
    final_passes(&cs, R_R1);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.3f, 0, 0, 0));
    stage_count(&cs, 3, 1u << 12);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.6f, 0, 0, 0));
    /* c1 with CONTROL bit 16 */
    for (int s = 0; s < 3; s++)
        cs.w[XL_CS_COLOR_IN(s)] = ICW(IN(R_C1, 0, 0), IN(R_ZERO, 0, MAP_UINV), IN(R_R1, 0, 0), IN(R_ZERO, 0, MAP_UINV));
    pp.k1[2][1] = 0.1f;
    stage_count(&cs, 3, 1u << 16);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0, 1.0f, 0, 0));   /* 0.5 + 0.5 + 0.1 clamped by the final */
    stage_count(&cs, 3, 0);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0, 1.0f, 0, 0));
    pp.k1[2][1] = 0.5f;

    /* registers 14 and 15 read 0 in a general stage; register 3 is fog (rgb colour, alpha = clamped fog) */
    memset(&cs, 0, sizeof cs);
    stage_count(&cs, 1, 0);
    cs.w[XL_CS_COLOR_IN(0)] = ICW(IN(R_SUM, 0, MAP_SID), IN(R_ZERO, 0, MAP_UINV), IN(R_FOG, 0, 0),
                               IN(R_ZERO, 0, MAP_UINV));
    cs.w[XL_CS_COLOR_OUT(0)] = OCW(0, 0, R_R1);
    cs.w[XL_CS_ALPHA_IN(0)] = ICW(IN(R_FOG, 1, 0), IN(R_ZERO, 0, MAP_UINV), 0, 0);
    cs.w[XL_CS_ALPHA_OUT(0)] = OCW(0, R_R1, 0);
    final_passes(&cs, R_R1);
    pp.fogc[0] = 0.25f; pp.fogc[1] = 0.5f; pp.fogc[2] = 0.75f; pp.fogc[3] = 0.9f;
    ci.fog[0] = 1.5f;
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.25f, 0.5f, 0.75f, 1.0f));

    /* final combiner: A*B + (1-A)*C + D, factors 0/1 as registers 1/2, invert flag */
    memset(&cs, 0, sizeof cs);
    pp.kf0[0] = 0.5f; pp.kf0[1] = 0.5f; pp.kf0[2] = 0.5f; pp.kf0[3] = 0.25f;
    pp.kf1[0] = 0.1f; pp.kf1[1] = 0.2f; pp.kf1[2] = 0.3f; pp.kf1[3] = 0.4f;
    cs.w[XL_CS_FINAL0] = ICW(IN(R_C0, 0, 0), IN(R_V0, 0, 0), IN(R_T0, 0, 0), IN(R_C1, 0, 0));
    cs.w[XL_CS_FINAL1] = ICW(0, 0, IN(R_C0, 1, 1), 0);   /* G = 1 - fin0.a (invert = bit 5) */
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.5f * 0.2f + 0.5f * 0.5f + 0.1f, 0.5f * 0.4f + 0.5f * 0.25f + 0.2f,
                     fminf(0.5f * 0.6f + 0.5f * 1.0f + 0.3f, 1.0f), 0.75f));

    /* V1+R0 sum (register 14): v1 + r0 with complements (CW1 bits 6 and 5), clamp bit 7; E x F (15) */
    memset(&cs, 0, sizeof cs);
    stage_count(&cs, 1, 0);
    cs.w[XL_CS_COLOR_IN(0)] = ICW(IN(R_V0, 0, 0), IN(R_ZERO, 0, MAP_UINV), 0, 0);
    cs.w[XL_CS_COLOR_OUT(0)] = OCW(0, R_R0, 0);           /* r0 = v0 */
    cs.w[XL_CS_FINAL0] = ICW(0, 0, IN(R_SUM, 0, 0), IN(R_PROD, 0, 0));
    cs.w[XL_CS_FINAL1] = ICW(IN(R_T0, 0, 0), IN(R_V0, 0, 0), IN(R_SUM, 1, 0), 0);
    if (combine(&cs, 1, &ci, &pp, o))
        /* sum = (0.3, 0.5, 0.7); prod = t0 * v0 = (0.1, 0.1, 0.6); out = 0 x 0 + 1 x sum + prod; G = sum.a = 0 */
        EXPECT(same4(o[0], 0.4f, 0.6f, 1.0f, 0));
    cs.w[XL_CS_FINAL1] |= 1u << 6 | 1u << 5;           /* (1 - v1) + (1 - r0) = (1.7, 1.5, 1.3), not clamped */
    cs.w[XL_CS_FINAL0] = ICW(0, 0, IN(R_SUM, 0, 0), 0);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 1, 1, 1, 0));                   /* the final clamp */
    cs.w[XL_CS_FINAL0] = ICW(IN(R_SUM, 0, 0), IN(R_ZERO, 0, 0), IN(R_ZERO, 0, 1), 0);
    /* A = sum clamped to [0,1] (the final input clamp): (1,1,1) -> out = 1*0 + 0*1 = 0 */
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0, 0, 0, 0));
    cs.w[XL_CS_FINAL1] |= 1u << 7;
    cs.w[XL_CS_FINAL1] &= ~(1u << 6);                  /* v1 + (1 - r0) = (0.9, 0.7, 0.5) clamped: same */
    cs.w[XL_CS_FINAL0] = ICW(0, 0, IN(R_SUM, 0, 0), 0);
    if (combine(&cs, 1, &ci, &pp, o))
        EXPECT(same4(o[0], 0.9f, 0.7f, 0.5f, 0));

    /* alpha test: reference 128, rounded vs unrounded */
    memset(&cs, 0, sizeof cs);
    final_passes(&cs, R_V0);
    pp.test[1] = 128;
    ci.alpha[0] = 128.0f / 255.0f;
    ci.alpha[1] = 127.6f / 255.0f;     /* rounds to 128 */
    ci.alpha[2] = 0.0f;
    ci.alpha[3] = 1.0f;
    {
        static const struct { uint32_t fn; int want[4]; } at[] = {
            { 0x200, { 0, 0, 0, 0 } }, { 0x201, { 0, 0, 1, 0 } }, { 0x202, { 1, 1, 0, 0 } }, { 0x203, { 1, 1, 1, 0 } },
            { 0x204, { 0, 0, 0, 1 } }, { 0x205, { 0, 0, 1, 1 } }, { 0x206, { 1, 1, 0, 1 } }, { 0x207, { 1, 1, 1, 1 } },
            { 0x999, { 1, 1, 1, 1 } } };
        for (unsigned k = 0; k < sizeof at / sizeof at[0]; k++) {
            pp.test[0] = (float)at[k].fn;
            if (combine(&cs, 1, &ci, &pp, o))
                for (int i = 0; i < 4; i++) {
                    checks++;
                    if ((o[1 + i][0] != 0) != at[k].want[i]) {
                        failures++;
                        fprintf(stderr, "FAIL alpha func %X sample %d\n", at[k].fn, i);
                    }
                }
        }
        /* unrounded: 127.6 < 128 passes LESS, 255 does not */
        pp.test[0] = 0x201;
        if (combine(&cs, 0, &ci, &pp, o)) {
            EXPECT(o[2][0] != 0);
            EXPECT(o[4][0] == 0);
        }
    }
}

static void test_stage_queries(void)
{
    XlCombState cs;
    uint32_t regs[0x800];
    memset(regs, 0, sizeof regs);
    regs[0x0AC0 / 4] = 1;
    regs[0x0AC0 / 4 + 7] = 2;
    regs[0x1E40 / 4] = 3;
    regs[0x0260 / 4] = 4;
    regs[0x0AA0 / 4 + 7] = 5;
    regs[0x1E60 / 4] = 6;
    regs[0x0288 / 4] = 7;
    regs[0x028C / 4] = 8;
    regs[0x1E70 / 4] = 9;
    regs[0x1E78 / 4] = 10;
    xl_comb_capture(regs, &cs);
    EXPECT(cs.w[XL_CS_COLOR_IN(0)] == 1 && cs.w[XL_CS_COLOR_IN(7)] == 2 && cs.w[XL_CS_COLOR_OUT(0)] == 3);
    EXPECT(cs.w[XL_CS_ALPHA_IN(0)] == 4 && cs.w[XL_CS_ALPHA_OUT(7)] == 5 && cs.w[XL_CS_CONTROL] == 6);
    EXPECT(cs.w[XL_CS_FINAL0] == 7 && cs.w[XL_CS_FINAL1] == 8 && cs.w[XL_CS_STAGES] == 9);
    EXPECT(cs.w[XL_CS_STAGE_INPUT] == 10);

    memset(&cs, 0, sizeof cs);
    /* modes: stage 0 PROJECT2D, 1 CUBE, 2 PASS_THROUGH, 3 DEPENDENT_AR */
    cs.w[XL_CS_STAGES] = 1u | 3u << 5 | 4u << 10 | 15u << 15;
    EXPECT(xl_stage_mode(&cs, 0) == 1 && xl_stage_mode(&cs, 3) == 15);
    EXPECT(xl_stage_kind(&cs, 0) == XL_SAMPLE_2D);
    EXPECT(xl_stage_kind(&cs, 1) == XL_SAMPLE_CUBE);
    EXPECT(xl_stage_kind(&cs, 2) == XL_SAMPLE_NONE);
    EXPECT(xl_stage_kind(&cs, 3) == XL_SAMPLE_2D);
    /* a dependent mode in stage 0 reads nothing */
    cs.w[XL_CS_STAGES] = 16u;
    EXPECT(xl_stage_kind(&cs, 0) == XL_SAMPLE_NONE);
    /* bump modes sample like PROJECT3D */
    cs.w[XL_CS_STAGES] = 7u << 5;
    EXPECT(xl_stage_kind(&cs, 1) == XL_SAMPLE_2D);

    /* read: nothing names t1 -> not read; a general input in stage 0 of 1 -> read */
    memset(&cs, 0, sizeof cs);
    cs.w[XL_CS_STAGES] = 2u << 5;
    EXPECT(!xl_stage_read(&cs, 1));
    cs.w[XL_CS_CONTROL] = 1;
    cs.w[XL_CS_ALPHA_IN(0)] = ICW(0, 0, IN(R_T1, 1, 0), 0);
    EXPECT(xl_stage_read(&cs, 1));
    /* in a stage beyond the count: not read */
    cs.w[XL_CS_ALPHA_IN(0)] = 0;
    cs.w[XL_CS_COLOR_IN(1)] = ICW(IN(R_T1, 0, 0), 0, 0, 0);
    EXPECT(!xl_stage_read(&cs, 1));
    /* final inputs: CW0 any byte, CW1 bytes 3..1 (byte 0 is not an input) */
    cs.w[XL_CS_FINAL1] = IN(R_T1, 0, 0);
    EXPECT(!xl_stage_read(&cs, 1));
    cs.w[XL_CS_FINAL1] = ICW(0, 0, IN(R_T1, 0, 0), 0);
    EXPECT(xl_stage_read(&cs, 1));
    cs.w[XL_CS_FINAL1] = 0;
    cs.w[XL_CS_FINAL0] = IN(R_T1, 0, 0);
    EXPECT(xl_stage_read(&cs, 1));
    cs.w[XL_CS_FINAL0] = 0;
    /* a later dependent stage */
    cs.w[XL_CS_STAGES] = 2u << 5 | 15u << 10;
    EXPECT(xl_stage_read(&cs, 1));
    EXPECT(!xl_stage_read(&cs, 2));
}

/* ======================================================================
 * Whole shaders through render pipelines
 * ====================================================================== */

static id<MTLTexture> tex2d(uint32_t w, uint32_t h, const uint32_t *bgra)
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                 width:w height:h mipmapped:NO];
    id<MTLTexture> t;
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
    d.storageMode = MTLStorageModeShared;
    t = [gpu newTextureWithDescriptor:d];
    [t replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:bgra bytesPerRow:w * 4];
    return t;
}

static id<MTLTexture> cube1(const uint32_t face[6])
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                    size:1 mipmapped:NO];
    id<MTLTexture> t;
    d.usage = MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModeShared;
    t = [gpu newTextureWithDescriptor:d];
    for (NSUInteger f = 0; f < 6; f++)
        [t replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 slice:f withBytes:&face[f] bytesPerRow:4
           bytesPerImage:4];
    return t;
}

/* Draw `count` pre-transformed vertices (attributes: 0 position, 3 diffuse, 9..12 texture
 * coordinates) with the given combiner state into a 4x4 target; returns the BGRA pixels. */
typedef struct {
    float pos[4], col[4], tc[4][4];
} Vtx;

static unsigned draw_projected;            /* the XL_VAR_PROJECTED mask for draw() */
static unsigned draw_var;                  /* the vertex shader variant (XL_VAR_*) for draw() */
static XlFogParams draw_fog;               /* its fog unit state (XL_VAR_FOG) */
static float draw_depth[16];               /* XL_VAR_WDEPTH: the depth buffer after the draw (cleared to 1) */
static XlBumpParams draw_bump;             /* fragment buffer 1 of a program with a bump-environment stage */

static unsigned draw_discard = XL_VAR_DISCARD;     /* the pixel shader holds the alpha test and the clip-range cull (0: not) */

/* Where attribute a lies in a Vtx, -1: a constant. */
static int vtx_offset(int a) { return a == 0 ? 0 : a == 3 ? 16 : (a >= 9 && a <= 12) ? 32 + 16 * (a - 9) : -1; }

static MTLVertexDescriptor *vtx_layout(void)
{
    MTLVertexDescriptor *d = [MTLVertexDescriptor vertexDescriptor];
    for (int a = 0; a < 16; a++) {
        d.attributes[a].bufferIndex = (NSUInteger)a;
        d.attributes[a].format = MTLVertexFormatFloat4;
        d.attributes[a].offset = 0;
        if (vtx_offset(a) >= 0) {
            d.layouts[a].stride = sizeof(Vtx);
            d.layouts[a].stepFunction = MTLVertexStepFunctionPerVertex;
        } else {
            d.layouts[a].stride = 16;
            d.layouts[a].stepFunction = MTLVertexStepFunctionConstant;
            d.layouts[a].stepRate = 0;
        }
    }
    return d;
}

static void vtx_bind(id<MTLRenderCommandEncoder> e, id<MTLBuffer> vb)
{
    static const float zero[4];
    for (int a = 0; a < 16; a++) {
        if (vtx_offset(a) >= 0)
            [e setVertexBuffer:vb offset:(NSUInteger)vtx_offset(a) atIndex:(NSUInteger)a];
        else
            [e setVertexBytes:zero length:16 atIndex:(NSUInteger)a];
    }
}

static int draw(const XlCombState *cs, const XlPixelParams *pp, id<MTLTexture> const tex[4], const Vtx *v, int count,
                MTLPrimitiveType prim, uint32_t px[16], int instances, const uint32_t (*prog)[4], unsigned plen,
                const float *konst)
{
    XlText vtext = { 0 }, ftext = { 0 };
    id<MTLLibrary> vert_lib, frag_lib;
    NSError *err = nil;
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    id<MTLRenderPipelineState> ps;
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                  width:4 height:4 mipmapped:NO];
    id<MTLTexture> target;
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    id<MTLCommandBuffer> cb;
    id<MTLRenderCommandEncoder> e;
    XlVertexParams vp;
    XlFixedParams fixed;
    id<MTLBuffer> vb, kb;
    MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
    id<MTLSamplerState> near;
    unsigned border = 0;

    for (int t = 0; t < 4; t++)
        if (pp->coord[t][2] != 0 || pp->coord[t][3] != 0)
            border = XL_VAR_BORDER;
    if (!xl_emit_vertex_var(&vtext, prog, plen, draw_var) ||
        !xl_emit_pixel_var(&ftext, cs, 1, (draw_var & XL_VAR_WDEPTH) | XL_VAR_PROJECTED(draw_projected) | draw_discard | border))
        return 0;
    vert_lib = build(&vtext, NULL);
    frag_lib = build(&ftext, NULL);
    xl_text_release(&vtext);
    xl_text_release(&ftext);
    if (!vert_lib || !frag_lib)
        return 0;
    d.vertexFunction = [vert_lib newFunctionWithName:@"xl_vertex"];
    d.fragmentFunction = [frag_lib newFunctionWithName:@"xl_pixel"];
    d.vertexDescriptor = vtx_layout();
    d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    if (draw_var & XL_VAR_WDEPTH)
        d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    if (prim == MTLPrimitiveTypePoint)
        d.inputPrimitiveTopology = MTLPrimitiveTopologyClassPoint;
    ps = [gpu newRenderPipelineStateWithDescriptor:d error:&err];
    if (!ps) {
        fprintf(stderr, "pipeline: %s\n", err.localizedDescription.UTF8String);
        return 0;
    }
    td.usage = MTLTextureUsageRenderTarget;
    td.storageMode = MTLStorageModeShared;
    target = [gpu newTextureWithDescriptor:td];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    if (draw_var & XL_VAR_WDEPTH) {
        MTLTextureDescriptor *dd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                                      width:4 height:4 mipmapped:NO];
        dd.usage = MTLTextureUsageRenderTarget;
        dd.storageMode = MTLStorageModePrivate;
        pass.depthAttachment.texture = [gpu newTextureWithDescriptor:dd];
        pass.depthAttachment.loadAction = MTLLoadActionClear;
        pass.depthAttachment.clearDepth = 1.0;
        pass.depthAttachment.storeAction = MTLStoreActionStore;
    }
    memset(&vp, 0, sizeof vp);
    vp.target[0] = 2.0f / 4;
    vp.target[1] = 2.0f / 4;
    vp.target[2] = 1.0f / 0xFFFFFF;
    vp.target[3] = prog ? XL_PATH_PROGRAM : XL_PATH_PRETRANSFORMED;
    vp.pix[0] = vp.pix[1] = 1;
    vp.pix[2] = vp.pix[3] = 0.5f;
    vb = [gpu newBufferWithBytes:v length:sizeof(Vtx) * (size_t)count options:MTLResourceStorageModeShared];
    kb = [gpu newBufferWithLength:192 * 16 * (size_t)(instances > 0 ? instances : 1) options:MTLResourceStorageModeShared];
    if (konst)
        memcpy(kb.contents, konst, 192 * 16 * (size_t)(instances > 0 ? instances : 1));
    sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterNearest;
    sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
    near = [gpu newSamplerStateWithDescriptor:sd];
    cb = [queue commandBuffer];
    e = [cb renderCommandEncoderWithDescriptor:pass];
    [e setRenderPipelineState:ps];
    [e setDepthClipMode:MTLDepthClipModeClamp];     /* as the renderer: no near/far clipping */
    vtx_bind(e, vb);
    [e setVertexBytes:&vp length:sizeof vp atIndex:16];
    [e setVertexBuffer:kb offset:0 atIndex:17];
    memset(&fixed, 0, sizeof fixed);
    [e setVertexBytes:&fixed length:sizeof fixed atIndex:18];
    if (draw_var & XL_VAR_FOG)
        [e setVertexBytes:&draw_fog length:sizeof draw_fog atIndex:19];
    [e setFragmentBytes:pp length:sizeof *pp atIndex:0];
    if (xl_uses_bump(cs))
        [e setFragmentBytes:&draw_bump length:sizeof draw_bump atIndex:1];
    for (int t = 0; t < 4; t++)
        if (tex[t]) {
            [e setFragmentTexture:tex[t] atIndex:(NSUInteger)t];
            [e setFragmentSamplerState:near atIndex:(NSUInteger)t];
        }
    if (draw_var & XL_VAR_WDEPTH) {
        MTLDepthStencilDescriptor *dsd = [MTLDepthStencilDescriptor new];
        dsd.depthCompareFunction = MTLCompareFunctionAlways;
        dsd.depthWriteEnabled = YES;
        [e setDepthStencilState:[gpu newDepthStencilStateWithDescriptor:dsd]];
    }
    [e drawPrimitives:prim vertexStart:0 vertexCount:(NSUInteger)count instanceCount:(NSUInteger)(instances > 0 ? instances : 1)];
    [e endEncoding];
    {
        id<MTLBuffer> db = nil;
        if (draw_var & XL_VAR_WDEPTH) {
            id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
            db = [gpu newBufferWithLength:64 options:MTLResourceStorageModeShared];
            [bl copyFromTexture:pass.depthAttachment.texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                     sourceSize:MTLSizeMake(4, 4, 1) toBuffer:db destinationOffset:0 destinationBytesPerRow:16
          destinationBytesPerImage:64];
            [bl endEncoding];
        }
        [cb commit];
        [cb waitUntilCompleted];
        if (db)
            memcpy(draw_depth, db.contents, sizeof draw_depth);
    }
    [target getBytes:px bytesPerRow:16 fromRegion:MTLRegionMake2D(0, 0, 4, 4) mipmapLevel:0];
    return 1;
}

/* A full-target strip with texture coordinates (s, t, r, q) on all four stages. */
static void strip(Vtx v[4], const float tc[4])
{
    static const float xy[4][2] = { { 0, 0 }, { 4, 0 }, { 0, 4 }, { 4, 4 } };
    memset(v, 0, 4 * sizeof *v);
    for (int i = 0; i < 4; i++) {
        v[i].pos[0] = xy[i][0];
        v[i].pos[1] = xy[i][1];
        v[i].pos[3] = 1;
        v[i].col[0] = 1; v[i].col[3] = 1;
        for (int t = 0; t < 4; t++)
            memcpy(v[i].tc[t], tc, 16);
    }
}

static int px_is(uint32_t got, uint32_t want)
{
    for (int c = 0; c < 32; c += 8) {
        int a = (int)((got >> c) & 0xFF), b = (int)((want >> c) & 0xFF);
        if (abs(a - b) > 1) {
            fprintf(stderr, "  pixel %08X, want %08X\n", got, want);
            return 0;
        }
    }
    return 1;
}

static void test_render(void)
{
    /* 2x2 texture (BGRA words): top-left red, top-right green, bottom-left blue, bottom-right white */
    static const uint32_t img[4] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu };
    id<MTLTexture> t2 = tex2d(2, 2, img);
    id<MTLTexture> tex[4] = { t2, t2, t2, t2 };
    XlCombState cs;
    XlPixelParams pp;
    Vtx v[4];
    uint32_t px[16];

    memset(&pp, 0, sizeof pp);
    pp.test[0] = 0x207;
    for (int t = 0; t < 4; t++)
        pp.coord[t][0] = pp.coord[t][1] = 1;

    /* PROJECT2D: (s/q, t/q) = (0.75, 0.25) -> top-right green */
    memset(&cs, 0, sizeof cs);
    cs.w[XL_CS_STAGES] = 1;
    final_passes(&cs, R_T0);
    strip(v, (float[]){ 1.5f, 0.5f, 0, 2 });
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0xFF00FF00u));
    /* q ~ 0: not divided */
    strip(v, (float[]){ 0.25f, 0.75f, 0, 0 });
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0xFF0000FFu));
    /* coordinate scale (a linear texture of 4x4 texels: scale 1/4): (3, 1) texels -> (0.75, 0.25) */
    pp.coord[0][0] = pp.coord[0][1] = 0.25f;
    strip(v, (float[]){ 3, 1, 0, 1 });
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0xFF00FF00u));
    pp.coord[0][0] = pp.coord[0][1] = 1;
    /* PROJECT3D divides by q too (a 2D texture samples (s/q, t/q)): (150, 50) / 200 -> top-right green; undivided,
     * (150, 50) clamps or wraps to another corner */
    cs.w[XL_CS_STAGES] = 2;
    strip(v, (float[]){ 150, 50, 0, 200 });
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0xFF00FF00u));
    /* border on u: s outside [0, 1] gives the border colour */
    pp.coord[0][2] = 1;
    pp.edge[0][0] = 1; pp.edge[0][1] = 1; pp.edge[0][2] = 0; pp.edge[0][3] = 1;   /* yellow */
    strip(v, (float[]){ 1.5f, 0.25f, 0, 1 });
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0xFFFFFF00u));
    strip(v, (float[]){ 0.25f, 1.5f, 0, 1 });       /* v outside, but only u has border: clamps to bottom-left */
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0xFF0000FFu));
    pp.coord[0][2] = 0;
    /* PASS_THROUGH: coordinates clamped to [0, 1] */
    cs.w[XL_CS_STAGES] = 4;
    strip(v, (float[]){ -1, 0.5f, 2, 0.25f });
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0x400080FFu));   /* rgba (0, 0.5, 1, 0.25) */
    /* CLIP_PLANE: a negative coordinate discards the pixel (target stays clear) */
    cs.w[XL_CS_STAGES] = 5;
    final_passes(&cs, R_V0);
    strip(v, (float[]){ 1, 1, -0.5f, 1 });
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0));
    strip(v, (float[]){ 1, 1, 0.5f, 1 });
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0xFFFF0000u));
    /* DEPENDENT_AR on stage 1 reads stage 0 (pass-through): sample at (alpha, red) = (0.75, 0.25) */
    cs.w[XL_CS_STAGES] = 4 | 15u << 5;
    final_passes(&cs, R_T1);
    strip(v, (float[]){ 0.25f, 0.9f, 0.9f, 0.75f });
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0xFF00FF00u));
    /* DEPENDENT_GB on stage 2, input stage named by OTHER_STAGE_INPUT bits 19..16 = 0: (green, blue) */
    cs.w[XL_CS_STAGES] = 4 | 16u << 10;
    cs.w[XL_CS_STAGE_INPUT] = 0;
    final_passes(&cs, R_T2);
    strip(v, (float[]){ 0, 0.25f, 0.75f, 1 });
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0xFF0000FFu));
    /* CUBE_MAP: direction +Y picks face 2 */
    {
        static const uint32_t faces[6] = { 0xFF000001u, 0xFF000002u, 0xFF0000FFu, 0xFF000004u, 0xFF000005u, 0xFF000006u };
        id<MTLTexture> cube = cube1(faces);
        id<MTLTexture> ct[4] = { cube, nil, nil, nil };
        cs.w[XL_CS_STAGES] = 3;
        cs.w[XL_CS_STAGE_INPUT] = 0;
        final_passes(&cs, R_T0);
        strip(v, (float[]){ 0.1f, 1, 0.1f, 0 });
        if (draw(&cs, &pp, ct, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
            EXPECT(px_is(px[5], 0xFF0000FFu));
    }
    /* alpha test discards in the full shader: diffuse alpha 0.5, reference 200, GREATER */
    memset(&cs, 0, sizeof cs);
    final_passes(&cs, R_V0);
    pp.test[0] = 0x204;
    pp.test[1] = 200;
    strip(v, (float[]){ 0, 0, 0, 1 });
    for (int i = 0; i < 4; i++)
        v[i].col[3] = 0.5f;
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0));
    pp.test[0] = 0x207;
    /* clip-range cull: z / zmax = 0.5 outside [0, 0.25] -> discarded; inside [0.4, 0.6] -> drawn */
    pp.test[2] = 1;
    pp.zrange[0] = 0;
    pp.zrange[1] = 0.25f;
    for (int i = 0; i < 4; i++) {
        v[i].pos[2] = 0.5f * 0xFFFFFF;
        v[i].col[3] = 1;
    }
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0));
    pp.zrange[0] = 0.4f;
    pp.zrange[1] = 0.6f;
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0xFFFF0000u));
    /* clip-range cull of a big near triangle pair (a road under the camera): the test uses the
     * window depth, which is linear in screen space. Top row far (w 100, z 0.9), bottom row past
     * the near clip (w 0.5, z -0.5): per row centre the window depth is 0.725, 0.375, 0.025,
     * -0.325, so with [0.05, 0.95] rows 0 and 1 draw and rows 2 and 3 are culled. Interpolated
     * with perspective weights (the 0.2.0 bug) the near corners dominate and row 0 was culled. */
    pp.zrange[0] = 0.05f;
    pp.zrange[1] = 0.95f;
    for (int i = 0; i < 4; i++) {
        float rhw = i < 2 ? 0.01f : 2.0f;
        v[i].pos[2] = (i < 2 ? 0.9f : -0.5f) * 0xFFFFFF;
        v[i].pos[3] = rhw;
    }
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL)) {
        EXPECT(px_is(px[0 * 4 + 1], 0xFFFF0000u));
        EXPECT(px_is(px[1 * 4 + 2], 0xFFFF0000u));
        EXPECT(px_is(px[2 * 4 + 1], 0));
        EXPECT(px_is(px[3 * 4 + 2], 0));
    }
    for (int i = 0; i < 4; i++)
        v[i].pos[3] = 1;
    pp.test[2] = 0;
    /* a point draw through the same shaders (point size 1) lands on its pixel */
    {
        Vtx pt;
        memset(&pt, 0, sizeof pt);
        pt.pos[0] = 2.5f; pt.pos[1] = 1.5f; pt.pos[3] = 1;
        pt.col[1] = 1; pt.col[3] = 1;
        if (draw(&cs, &pp, tex, &pt, 1, MTLPrimitiveTypePoint, px, 1, NULL, 0, NULL)) {
            EXPECT(px_is(px[1 * 4 + 2], 0xFF00FF00u));
            EXPECT(px_is(px[0], 0));
        }
    }
    /* instancing: a vertex program that moves the vertex by c0.x; two instances with c0.x = 0 and 2
     * draw the left half and the right half */
    {
        Op p[3];
        uint32_t ins[3][4];
        float k[2][192][4];
        memset(k, 0, sizeof k);
        k[1][0][0] = 2;
        /* oPos = v0 + c0 (x only moves) ; oD0 = v3 */
        p[0] = op(M_ADD, I_NOP);
        p[0].a_kind = SRC_IN; p[0].in_reg = 0;
        p[0].c_kind = SRC_CONST; p[0].cnum = 0;
        p[0].out_mask = MASK_XYZW; p[0].out_is_reg = 1; p[0].out_addr = O_POS;
        p[1] = op(M_MOV, I_NOP);
        p[1].a_kind = SRC_IN; p[1].in_reg = 3;
        p[1].out_mask = MASK_XYZW; p[1].out_is_reg = 1; p[1].out_addr = O_D0;
        p[1].last = 1;
        pack(&p[0], ins[0]);
        pack(&p[1], ins[1]);
        /* a 2 x 4 strip on the left */
        strip(v, (float[]){ 0, 0, 0, 1 });
        v[1].pos[0] = 2;
        v[3].pos[0] = 2;
        for (int i = 0; i < 4; i++)
            v[i].col[0] = 1;
        if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, (const uint32_t (*)[4])ins, 2,
                 &k[0][0][0])) {
            EXPECT(px_is(px[5], 0xFFFF0000u));
            EXPECT(px_is(px[7], 0));
        }
        if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 2, (const uint32_t (*)[4])ins, 2,
                 &k[0][0][0])) {
            EXPECT(px_is(px[5], 0xFFFF0000u));
            EXPECT(px_is(px[7], 0xFFFF0000u));
        }
    }
}


/* ======================================================================
 * Fixed-function lighting, texgen, texture matrix (xl_fixed_vertex), projective q <= 0
 * ====================================================================== */

/* A 1x1 RGBA32Float texture: (r, g, b, a) as given (a signed bump texel as the renderer decodes it). */
static id<MTLTexture> texf1(float r, float g, float b, float a)
{
    const float v[4] = { r, g, b, a };
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                                 width:1 height:1 mipmapped:NO];
    id<MTLTexture> t;
    d.usage = MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModeShared;
    t = [gpu newTextureWithDescriptor:d];
    [t replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:v bytesPerRow:16];
    return t;
}

/* BUMPENVMAP (6) / BUMPENVMAP_LUMINANCE (7): stage 1 samples at its (s, t) + M (du, dv), (du, dv) = stage 0's (b, g),
 * u' = u + m00 du + m10 dv, v' = v + m01 du + m11 dv; _LUMINANCE scales the colour by r * scale + offset. */
static void test_bump_env(void)
{
    static const uint32_t img[4] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu };   /* red green / blue white */
    id<MTLTexture> t2 = tex2d(2, 2, img);
    XlCombState cs;
    XlPixelParams pp;
    Vtx v[4];
    uint32_t px[16];
    uint32_t regs[0x2000 / 4];
    XlBumpParams bp;
    float f;

    memset(&pp, 0, sizeof pp);
    pp.test[0] = 0x207;
    for (int t = 0; t < 4; t++)
        pp.coord[t][0] = pp.coord[t][1] = 1;
    memset(&cs, 0, sizeof cs);
    cs.w[XL_CS_STAGES] = 1u | 6u << 5;            /* stage 0 PROJECT2D (the bump map), stage 1 BUMPENVMAP */
    final_passes(&cs, R_T1);
    EXPECT(xl_stage_bump(&cs, 1) && !xl_stage_bump(&cs, 0) && xl_uses_bump(&cs));
    EXPECT(xl_stage_kind(&cs, 1) == XL_SAMPLE_2D && xl_stage_read(&cs, 0));
    strip(v, (float[]){ 0.25f, 0.25f, 0, 1 });    /* unperturbed: top-left red */

    memset(&draw_bump, 0, sizeof draw_bump);
    draw_bump.mat[1][0] = draw_bump.mat[1][3] = 1;   /* identity */
    {
        id<MTLTexture> tex[4] = { texf1(0, 0, 0.5f, 1), t2, nil, nil };   /* du +0.5 -> top-right green */
        if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
            EXPECT(px_is(px[5], 0xFF00FF00u));
    }
    {
        id<MTLTexture> tex[4] = { texf1(0, 0.5f, 0, 1), t2, nil, nil };   /* dv +0.5 -> bottom-left blue */
        if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
            EXPECT(px_is(px[5], 0xFF0000FFu));
    }
    /* the matrix turns du into v (m01 = 1, m00 = 0): du +0.5 -> bottom-left blue */
    draw_bump.mat[1][0] = 0;
    draw_bump.mat[1][1] = 1;
    {
        id<MTLTexture> tex[4] = { texf1(0, 0, 0.5f, 1), t2, nil, nil };
        if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
            EXPECT(px_is(px[5], 0xFF0000FFu));
    }
    /* negative offsets: from (0.75, 0.75) (white), du = dv = -0.5 with identity -> top-left red */
    draw_bump.mat[1][0] = draw_bump.mat[1][3] = 1;
    draw_bump.mat[1][1] = 0;
    strip(v, (float[]){ 0.75f, 0.75f, 0, 1 });
    {
        id<MTLTexture> tex[4] = { texf1(0, -0.5f, -0.5f, 1), t2, nil, nil };
        if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
            EXPECT(px_is(px[5], 0xFFFF0000u));
    }
    /* _LUMINANCE: zero offset, colour * saturate(r * scale + offset) = white * (0.5 * 1 + 0.25) */
    cs.w[XL_CS_STAGES] = 1u | 7u << 5;
    draw_bump.lum[1][0] = 1;
    draw_bump.lum[1][1] = 0.25f;
    {
        id<MTLTexture> tex[4] = { texf1(0.5f, 0, 0, 1), t2, nil, nil };
        if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
            EXPECT(px_is(px[5], 0xFFBFBFBFu));
    }
    /* an unsigned-read source (no sign bits): its blue / green bytes are two's complement. From (0.75, 0.75): blue 0xC0
     * (-64/127) and green 0x00 -> u 0.246 -> bottom-left blue; from (0.25, 0.25): blue 0x40 -> u 0.754 -> green */
    cs.w[XL_CS_STAGES] = 1u | 6u << 5;
    draw_bump.conv[1][0] = draw_bump.conv[1][1] = 1;
    {
        static const uint32_t neg[1] = { 0xFF0000C0u }, pos[1] = { 0xFF000040u };
        id<MTLTexture> tex[4] = { tex2d(1, 1, neg), t2, nil, nil };
        if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
            EXPECT(px_is(px[5], 0xFF0000FFu));
        strip(v, (float[]){ 0.25f, 0.25f, 0, 1 });
        tex[0] = tex2d(1, 1, pos);
        if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
            EXPECT(px_is(px[5], 0xFF00FF00u));
    }
    /* _LUMINANCE with a red decoded signed: read back as unsigned (-0.5 -> (-63.5 + 256) / 255 = 0.755); at (0.25, 0.25) red */
    cs.w[XL_CS_STAGES] = 1u | 7u << 5;
    memset(&draw_bump.conv, 0, sizeof draw_bump.conv);
    draw_bump.conv[1][2] = 1;
    draw_bump.lum[1][1] = 0;
    {
        id<MTLTexture> tex[4] = { texf1(-0.5f, 0, 0, 1), t2, nil, nil };
        if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
            EXPECT(px_is(px[5], 0xFFC00000u) || px_is(px[5], 0xFFC10000u));
    }
    /* a bump mode on stage 0 has no source: a plain 2D sample, no bump buffer */
    cs.w[XL_CS_STAGES] = 6u;
    EXPECT(!xl_uses_bump(&cs) && xl_stage_kind(&cs, 0) == XL_SAMPLE_2D);

    /* xl_bump_fill: words m00, m01, m11, m10, scale, offset at 0x1B28 + 0x40 t, for the bump stages only; the source's
     * signedness (stage 3 reads stage 1 through SET_SHADER_OTHER_STAGE_INPUT bits 20..23) */
    memset(regs, 0, sizeof regs);
    for (int t = 0; t < 4; t++)
        for (int i = 0; i < 6; i++) {
            f = (float)(10 * t + i) + 0.5f;
            memcpy(&regs[(0x1B28u + 0x40u * (uint32_t)t) / 4 + (uint32_t)i], &f, sizeof f);
        }
    memset(&cs, 0, sizeof cs);
    cs.w[XL_CS_STAGES] = 1u | 6u << 5 | 1u << 10 | 7u << 15;
    cs.w[XL_CS_STAGE_INPUT] = 1u << 20;
    {
        const unsigned sg[4] = { 0, 0xEu, 0, 0 };    /* stage 1's texture decoded with R, G, B signed */
        xl_bump_fill(regs, &cs, sg, &bp);
    }
    EXPECT(bp.mat[1][0] == 10.5f && bp.mat[1][1] == 11.5f && bp.mat[1][2] == 13.5f && bp.mat[1][3] == 12.5f);
    EXPECT(bp.lum[1][0] == 14.5f && bp.lum[1][1] == 15.5f && bp.conv[1][0] == 1 && bp.conv[1][1] == 1);
    EXPECT(bp.conv[1][2] == 0 && bp.mat[2][0] == 0 && bp.mat[0][0] == 0);   /* stage 2 (PROJECT2D) and 0: none */
    EXPECT(bp.mat[3][2] == 33.5f && bp.lum[3][1] == 35.5f);
    EXPECT(bp.conv[3][0] == 0 && bp.conv[3][1] == 0 && bp.conv[3][2] == 1);
}

static uint32_t fx_regs[0x2000 / 4];

static void fx_set(uint32_t method, float v) { memcpy(&fx_regs[method / 4], &v, 4); }

static void fx_identity(uint32_t base)
{
    for (int i = 0; i < 16; i++)
        fx_set(base + 4u * (uint32_t)i, i % 5 == 0 ? 1.0f : 0.0f);
}

/* Fresh registers: identity model-view and inverse, material alpha 1. */
static void fx_reset(void)
{
    memset(fx_regs, 0, sizeof fx_regs);
    fx_identity(0x0480);
    fx_identity(0x0580);
    fx_set(0x03B4, 1.0f);
}

static const char kFixedKernel[] =
    "kernel void t_fixed(device const float4 *in [[buffer(0)]], constant XlFixedParams &F [[buffer(1)]],\n"
    "                    device float4 *out [[buffer(2)]]) {\n"
    "    float4 col = in[2];\n"
    "    float4 tc[4] = { in[4], in[5], in[6], in[7] };\n"
    "    xl_fixed_vertex(in[0], in[1], in[2], in[3], col, tc, F);\n"
    "    out[0] = col; out[1] = tc[0]; out[2] = tc[1]; out[3] = tc[2]; out[4] = tc[3];\n"
    "}\n";

/* in: position, normal, diffuse, specular, texture coordinates 0..3; out: colour 0, coordinates 0..3. */
static int fixed_run(const float in[8][4], float out[5][4])
{
    XlFixedState fs;
    XlFixedParams F;
    XlText t = { 0 };
    id<MTLLibrary> lib;
    float a[8][4];
    void *data[3] = { a, &F, out };
    size_t size[3] = { sizeof a, sizeof F, 5 * 16 };
    if (!xl_fixed_capture(fx_regs, 0xF, &fs) || !xl_emit_vertex(&t, NULL, 0)) {
        failures++;
        xl_text_release(&t);
        return 0;
    }
    xl_fixed_fill(fx_regs, &fs, &F);
    memcpy(a, in, sizeof a);
    lib = build(&t, kFixedKernel);
    xl_text_release(&t);
    if (!lib) {
        failures++;
        return 0;
    }
    run(lib, "t_fixed", 3, data, size);
    return 1;
}

static void test_fixed_lighting(void)
{
    float o[5][4];
    const float r2 = 0.70710678f;
    /* F1.1: one infinite light towards +z, diffuse (1, 0.5, 0.25), identity model-view, no ambient */
    fx_reset();
    fx_regs[0x0314 / 4] = 1;                 /* lighting */
    fx_regs[0x03A4 / 4] = 1;                 /* normalise */
    fx_regs[0x03BC / 4] = 1;                 /* light 0 infinite */
    fx_set(0x1000 + 0x0C, 1.0f); fx_set(0x1000 + 0x10, 0.5f); fx_set(0x1000 + 0x14, 0.25f);
    fx_set(0x1000 + 0x3C, 1.0f);             /* direction (0, 0, 1) */
    {
        float in[8][4] = { { 0, 0, 0, 1 }, { 0, 0, 1, 0 }, { 0.3f, 0.3f, 0.3f, 0.5f }, { 0 } };
        if (fixed_run(in, o))
            EXPECT(same4(o[0], 1, 0.5f, 0.25f, 1));
        in[1][2] = -1;                       /* facing away: not turned round, unlit */
        if (fixed_run(in, o))
            EXPECT(same4(o[0], 0, 0, 0, 1));
    }
    /* F1.2: model-view diag(2, 1, 1): the eye normal of (1, 1, 0)/sqrt2 is unit (0.5, 1, 0), not (2, 1, 0).
     * Light along +x, white: n.L = 0.5 / |(0.5, 1, 0)|; the normal-map coordinates show the normal itself. */
    fx_set(0x0480, 2.0f);
    fx_set(0x0580, 0.5f);
    fx_set(0x1000 + 0x10, 1.0f); fx_set(0x1000 + 0x14, 1.0f);
    fx_set(0x1000 + 0x34, 1.0f); fx_set(0x1000 + 0x3C, 0.0f);
    fx_regs[0x03C0 / 4] = 0x8511; fx_regs[0x03C4 / 4] = 0x8511; fx_regs[0x03C8 / 4] = 0x8511;
    {
        float in[8][4] = { { 0, 0, 0, 1 }, { r2, r2, 0, 0 }, { 0 }, { 0 }, { 0, 0, 0, 1 } };
        float k = 0.5f / sqrtf(1.25f);
        if (fixed_run(in, o)) {
            EXPECT(same4(o[0], k, k, k, 1));
            EXPECT(same4(o[1], k, 1.0f / sqrtf(1.25f), 0, 1));
        }
    }
    /* F1.3: local light at (0, 0, 10), range 5, vertex at the origin: nothing; no range and
     * attenuation (1, 0, 0): full diffuse */
    fx_reset();
    fx_regs[0x0314 / 4] = 1;
    fx_regs[0x03A4 / 4] = 1;
    fx_regs[0x03BC / 4] = 2;                 /* light 0 local */
    fx_set(0x1000 + 0x0C, 1.0f); fx_set(0x1000 + 0x10, 1.0f); fx_set(0x1000 + 0x14, 1.0f);
    fx_set(0x1000 + 0x64, 10.0f);            /* position z */
    fx_set(0x1000 + 0x24, 5.0f);             /* range */
    fx_set(0x1000 + 0x68, 1.0f);             /* attenuation constant */
    {
        float in[8][4] = { { 0, 0, 0, 1 }, { 0, 0, 1, 0 }, { 0 }, { 0 } };
        if (fixed_run(in, o))
            EXPECT(same4(o[0], 0, 0, 0, 1));
        fx_set(0x1000 + 0x24, 0.0f);
        if (fixed_run(in, o))
            EXPECT(same4(o[0], 1, 1, 1, 1));
        fx_set(0x1000 + 0x6C, 0.1f);         /* linear attenuation: 1 / (1 + 0.1 x 10) */
        if (fixed_run(in, o))
            EXPECT(same4(o[0], 0.5f, 0.5f, 0.5f, 1));
        in[0][2] = 2; in[0][3] = 2;          /* the point (0, 0, 1) with w 2: d = 9, not 8 */
        if (fixed_run(in, o))
            EXPECT(same4(o[0], 1 / 1.9f, 1 / 1.9f, 1 / 1.9f, 1));
    }
    /* a model-view turning 90 degrees about z: the 0x0580 matrix (inverse MV, stored transposed) is the
     * rotation itself; the normal (1, 0, 0) turns to (0, 1, 0), lit by a light along +y */
    fx_reset();
    fx_regs[0x0314 / 4] = 1;
    fx_regs[0x03BC / 4] = 1;
    fx_set(0x1000 + 0x0C, 1.0f); fx_set(0x1000 + 0x10, 1.0f); fx_set(0x1000 + 0x14, 1.0f);
    fx_set(0x1000 + 0x38, 1.0f);             /* direction (0, 1, 0) */
    for (int b = 0; b < 2; b++) {
        uint32_t m = b ? 0x0580 : 0x0480;
        fx_set(m + 0, 0.0f); fx_set(m + 4, -1.0f); fx_set(m + 16, 1.0f); fx_set(m + 20, 0.0f);
    }
    fx_regs[0x03C0 / 4] = 0x8511; fx_regs[0x03C4 / 4] = 0x8511; fx_regs[0x03C8 / 4] = 0x8511;
    {
        float in[8][4] = { { 0, 0, 0, 1 }, { 1, 0, 0, 0 }, { 0 }, { 0 }, { 0, 0, 0, 1 } };
        if (fixed_run(in, o)) {
            EXPECT(same4(o[0], 1, 1, 1, 1));
            EXPECT(same4(o[1], 0, 1, 0, 1));
        }
    }
    /* F1.4: lighting off and no texgen / matrix: no feature, all parameters zero */
    fx_reset();
    {
        XlFixedState fs;
        XlFixedParams F, zero;
        memset(&zero, 0, sizeof zero);
        EXPECT(!xl_fixed_capture(fx_regs, 0xF, &fs));
        xl_fixed_fill(fx_regs, &fs, &F);
        EXPECT(!memcmp(&F, &zero, sizeof F));
    }
}

static void test_fixed_emission(void)
{
    float o[5][4];
    float in[8][4] = { { 0, 0, 0, 1 }, { 0, 0, 1, 0 }, { 0.5f, 0.2f, 0.9f, 0.7f }, { 0.3f, 0.6f, 0.0f, 0.4f } };
    fx_reset();
    fx_regs[0x0314 / 4] = 1;                 /* lighting on, light mask 0: a pre-lit room */
    fx_set(0x0A10, 0.1f); fx_set(0x0A14, 0.1f); fx_set(0x0A18, 0.1f);
    fx_set(0x03B4, 0.25f);                   /* material alpha */
    fx_set(0x03A8, 1.0f); fx_set(0x03AC, 1.0f); fx_set(0x03B0, 1.0f);   /* what the vertex emission is scaled by */
    fx_regs[0x0298 / 4] = 0x01;              /* emission from vertex diffuse */
    if (fixed_run(in, o))
        EXPECT(same4(o[0], 0.6f, 0.3f, 1.0f, 0.25f));
    fx_regs[0x0298 / 4] = 0x02;              /* emission from vertex specular */
    if (fixed_run(in, o))
        EXPECT(same4(o[0], 0.4f, 0.7f, 0.1f, 0.25f));
    fx_regs[0x0298 / 4] = 0x11;              /* diffuse from the vertex too: its alpha */
    if (fixed_run(in, o))
        EXPECT(same4(o[0], 0.6f, 0.3f, 1.0f, 0.7f));
    fx_regs[0x0298 / 4] = 0x20;              /* diffuse from the vertex specular: its alpha */
    if (fixed_run(in, o))
        EXPECT(same4(o[0], 0.1f, 0.1f, 0.1f, 0.4f));
    fx_regs[0x0298 / 4] = 0x04;              /* ambient from the vertex diffuse (no light: scaled like emission) */
    fx_set(0x03A8, 0.5f); fx_set(0x03AC, 0.5f); fx_set(0x03B0, 0.5f);
    if (fixed_run(in, o))
        EXPECT(same4(o[0], 0.35f, 0.2f, 0.55f, 0.25f));
    fx_regs[0x0298 / 4] = 0x09;              /* emission diffuse, ambient specular: emission + ambient x 0x03A8 */
    if (fixed_run(in, o))
        EXPECT(same4(o[0], 0.65f, 0.5f, 0.9f, 0.25f));
    fx_regs[0x0298 / 4] = 0x01;
    fx_set(0x03A8, 1.0f); fx_set(0x03AC, 1.0f); fx_set(0x03B0, 1.0f);
    fx_set(0x0A10, 0.8f); fx_set(0x0A14, 0.8f); fx_set(0x0A18, 0.8f);
    if (fixed_run(in, o))
        EXPECT(same4(o[0], 1, 1, 1, 0.25f));
}

static void test_fixed_texgen(void)
{
    XlCombState project2d = { { 0x1u | 0x1u << 5 | 0x1u << 10 | 0x1u << 15 } };
    float o[5][4];
    float in[8][4] = { { 4, 5, 6, 1 }, { 0, 0, 1, 0 }, { 0 }, { 0 }, { 7, 8, 9, 1 } };
    /* F3.1: S, T eye linear, R, Q passed; model-view translate (1, 2, 3) */
    fx_reset();
    fx_set(0x0480 + 4 * 3, 1.0f); fx_set(0x0480 + 4 * 7, 2.0f); fx_set(0x0480 + 4 * 11, 3.0f);
    fx_regs[0x03C0 / 4] = 0x2400; fx_regs[0x03C4 / 4] = 0x2400;
    fx_set(0x0840 + 0, 1.0f);                /* plane S (1, 0, 0, 0) */
    fx_set(0x0840 + 16 + 4, 1.0f);           /* plane T (0, 1, 0, 0) */
    if (fixed_run(in, o))
        EXPECT(same4(o[1], 5, 7, 9, 1));
    /* F3.2: object linear */
    fx_regs[0x03C0 / 4] = 0x2401; fx_regs[0x03C4 / 4] = 0x2401;
    if (fixed_run(in, o))
        EXPECT(same4(o[1], 4, 5, 9, 1));
    /* F3.3: texture matrix rows (1 2 0 0) (0 1 0 0) (0 0 1 0) (0 0 1 0): R moves into Q */
    fx_reset();
    fx_regs[0x0420 / 4] = 1;
    fx_identity(0x06C0);
    fx_set(0x06C0 + 4, 2.0f);
    fx_set(0x06C0 + 4 * 14, 1.0f); fx_set(0x06C0 + 4 * 15, 0.0f);
    {
        float in2[8][4] = { { 0, 0, 0, 1 }, { 0 }, { 0 }, { 0 }, { 5, 7, 9, 1 }, { 1, 2, 3, 4 } };
        if (fixed_run(in2, o)) {
            EXPECT(same4(o[1], 19, 7, 9, 9));
            EXPECT(same4(o[2], 1, 2, 3, 4));     /* stage 1 untouched */
        }
    }
    {
        XlFixedState fs;
        EXPECT(xl_fixed_capture(fx_regs, 0xF, &fs) && fs.matrix == 0x11u);      /* its last row makes q */
        EXPECT(!xl_fixed_capture(fx_regs, 0xE, &fs));                          /* stage 0 not used: nothing */
        fx_set(0x06C0 + 4 * 14, 0.0f); fx_set(0x06C0 + 4 * 15, 1.0f);
        EXPECT(xl_fixed_capture(fx_regs, 0xF, &fs) && fs.matrix == 0x1u);       /* last row (0 0 0 1) */
        EXPECT(xl_fixed_projected(&fs, &project2d) == 0);
    }
    /* F3.4: matrix enable 0 with a matrix written: no feature at all */
    fx_regs[0x0420 / 4] = 0;
    {
        XlFixedState fs;
        EXPECT(!xl_fixed_capture(fx_regs, 0xF, &fs));
    }
    /* reflection, normal and sphere maps (D3D camera space, eye at the origin looking along +z) */
    fx_reset();
    for (int c = 0; c < 3; c++) {
        fx_regs[(0x03C0 + 4 * c) / 4] = 0x8512;             /* stage 0: reflection */
        fx_regs[(0x03D0 + 4 * c) / 4] = 0x8511;             /* stage 1: normal */
    }
    fx_regs[0x03E0 / 4] = 0x2402; fx_regs[0x03E4 / 4] = 0x2402;   /* stage 2: sphere */
    {
        float in3[8][4] = { { 0, 0, 1, 1 }, { 0, 0, -1, 0 }, { 0 }, { 0 }, { 0, 0, 0, 1 }, { 0, 0, 0, 1 },
                            { 0, 0, 0, 1 } };
        if (fixed_run(in3, o)) {
            EXPECT(same4(o[1], 0, 0, -1, 1));
            EXPECT(same4(o[2], 0, 0, -1, 1));
        }
        in3[1][0] = 1; in3[1][2] = 0;        /* normal across the view: r = u = (0, 0, 1), m = 4 */
        if (fixed_run(in3, o))
            EXPECT(same4(o[3], 0.5f, 0.5f, 0, 1));
    }
    /* projected stages: matrix or a generated q */
    {
        XlFixedState fs = { 0, { 0x1000u, 0 }, 0x44u };
        XlCombState plain = { { 0 } };
        EXPECT(xl_fixed_projected(&fs, &project2d) == 0x5u);
        EXPECT(xl_fixed_projected(&fs, &plain) == 0);           /* no projective stage: the same pixel shader */
        fs.matrix = 0x4u;
        EXPECT(xl_fixed_projected(&fs, &project2d) == 0x1u);
    }
}

/* ======================================================================
 * The one fixed-function vertex shader against the per-state texts it replaced (fixed_vertex_ref.h): every output of
 * the real vertex function, bit for bit
 * ====================================================================== */

typedef struct {
    float pos[4], normal[4], dif[4], spec[4], fog[4], tc[4][4];
} FixVtx;

#define FIX_COUNT 256
#define FIX_OUT 9                           /* float4 per vertex written by kFixFragment */

static uint32_t fix_rng = 0x9E3779B9u;
static uint32_t fix_next(void)
{
    fix_rng ^= fix_rng << 13;
    fix_rng ^= fix_rng >> 17;
    fix_rng ^= fix_rng << 5;
    return fix_rng;
}

/* A number of random size and sign, now and then exactly 0 or 1. */
static float fix_num(void)
{
    static const float size[8] = { 1e-6f, 1e-2f, 1, 1, 1, 10, 100, 1e4f };
    uint32_t r = fix_next();
    float f = (float)(fix_next() & 0xFFFFFF) / 8388608.0f - 1.0f;
    if (r % 13 == 0)
        return 0;
    if (r % 17 == 0)
        return 1;
    return f * size[(r >> 8) & 7];
}

static void fix_fill(float *f, size_t n)
{
    for (size_t i = 0; i < n; i++)
        f[i] = fix_num();
}

static float fix_unit(void) { return (float)(fix_next() & 0xFFFF) / 65535.0f; }

/* One point a vertex; the fragment copies what the vertex function gave, flat, to the vertex's place in `out`. */
static NSString *const kFixFragment = @
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct In {\n"
    "    float4 pos [[position]];\n"
    "    float4 col0 [[user(xl_col0), flat]]; float4 col1 [[user(xl_col1), flat]];\n"
    "    float4 tc0 [[user(xl_tc0), flat]]; float4 tc1 [[user(xl_tc1), flat]];\n"
    "    float4 tc2 [[user(xl_tc2), flat]]; float4 tc3 [[user(xl_tc3), flat]];\n"
    "    float fogv [[user(xl_fogv), flat]]; float2 zw [[user(xl_zw), flat]];\n"
    "};\n"
    "fragment void f(In in [[stage_in]], uint id [[primitive_id]], device float4 *out [[buffer(0)]]) {\n"
    "    device float4 *o = out + 9 * id;\n"
    "    o[0] = in.pos; o[1] = in.col0; o[2] = in.col1; o[3] = in.tc0; o[4] = in.tc1; o[5] = in.tc2; o[6] = in.tc3;\n"
    "    o[7] = float4(in.fogv, in.zw, 1.0); o[8] = float4(1.0);\n"
    "}\n";

static id<MTLRenderPipelineState> fix_pipeline(const XlText *t, id<MTLFunction> frag)
{
    static const int offs[16] = { 0, -1, 16, 32, 48, 64, -1, -1, -1, 80, 96, 112, 128, -1, -1, -1 };
    NSError *err = nil;
    id<MTLLibrary> lib = build(t, NULL);
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
    id<MTLRenderPipelineState> ps;
    if (!lib)
        return nil;
    for (NSUInteger a = 0; a < 16; a++) {
        vd.attributes[a].bufferIndex = 0;
        vd.attributes[a].format = MTLVertexFormatFloat4;
        vd.attributes[a].offset = offs[a] < 0 ? 0 : (NSUInteger)offs[a];
    }
    vd.layouts[0].stride = sizeof(FixVtx);
    d.vertexFunction = [lib newFunctionWithName:@"xl_vertex"];
    d.fragmentFunction = frag;
    d.vertexDescriptor = vd;
    d.inputPrimitiveTopology = MTLPrimitiveTopologyClassPoint;
    d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    d.colorAttachments[0].writeMask = MTLColorWriteMaskNone;
    ps = [gpu newRenderPipelineStateWithDescriptor:d error:&err];
    if (!ps)
        fprintf(stderr, "fixed pipeline: %s\n", err.localizedDescription.UTF8String);
    return ps;
}

/* Draw `count` points; GPU time in ms. out: FIX_OUT x float4 a vertex. */
static double fix_draw(id<MTLRenderPipelineState> ps, id<MTLBuffer> vb, NSUInteger count, const XlVertexParams *vp,
                       const XlFixedParams *F, const XlFogParams *G, id<MTLBuffer> out)
{
    static id<MTLTexture> target;
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLRenderCommandEncoder> e;
    if (!target) {
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                      width:64 height:64 mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget;
        td.storageMode = MTLStorageModePrivate;
        target = [gpu newTextureWithDescriptor:td];
    }
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    e = [cb renderCommandEncoderWithDescriptor:pass];
    [e setRenderPipelineState:ps];
    [e setDepthClipMode:MTLDepthClipModeClamp];
    [e setVertexBuffer:vb offset:0 atIndex:0];
    [e setVertexBytes:vp length:sizeof *vp atIndex:16];
    [e setVertexBytes:F length:sizeof *F atIndex:18];
    [e setVertexBytes:G length:sizeof *G atIndex:19];
    [e setFragmentBuffer:out offset:0 atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypePoint vertexStart:0 vertexCount:count];
    [e endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    EXPECT(cb.status == MTLCommandBufferStatusCompleted);
    return (cb.GPUEndTime - cb.GPUStartTime) * 1e3;
}

/* A state as xl_fixed_capture can give it: colour sources 0..2, texgen XL_GEN_*, light kinds 0..3. */
static XlFixedState fix_state(int i)
{
    XlFixedState fs = { 0 };
    static const uint32_t light[] = {
        0, 0x1u, 0x3u, 0x00010001u, 0x00010003u, 0x00020003u, 0x00030003u, 0x002A0003u, 0x02AA0001u, 0xFFFF0003u,
        0x55550001u, 0x80000003u, 0x001A0003u, 0x00011101u, 0x002A1103u, 0x00020101u, 0x00020403u, 0x00020503u,
        0x00020903u, 0x00021003u, 0x00022003u, 0x00022A03u, 0x00020603u, 0x00021503u,
    };
    const int named = (int)(sizeof light / sizeof light[0]);
    if (i < named) {
        fs.light = light[i];
        return fs;
    }
    if (i < named + 5) {                    /* one texgen mode on all components of every stage */
        fs.texgen[0] = fs.texgen[1] = 0x11111111u * (uint32_t)(i - named + 1);
        return fs;
    }
    if (i == named + 5) {                   /* texture matrices alone */
        fs.matrix = 0xFF;
        return fs;
    }
    if (fix_next() % 5) {
        fs.light = XL_FX_LIGHT | (fix_next() & XL_FX_NORMALIZE);
        for (int k = 0; k < 4; k++)
            fs.light |= (fix_next() % 3) << (8 + 2 * k);
        for (int l = 0; l < 8; l++)
            if (fix_next() % 3 == 0)
                fs.light |= (fix_next() & 3) << (16 + 2 * l);
    }
    if (fix_next() % 3)
        for (int c = 0; c < 16; c++)
            if (fix_next() & 1)
                fs.texgen[c >> 3] |= (fix_next() % 6) << (4 * (c & 7));
    if (fix_next() & 1)
        fs.matrix = fix_next() & 0xFF;
    return fs;
}

static void fix_params(const XlFixedState *fs, int set, XlFixedParams *F)
{
    uint32_t w[4] = { fs->light, fs->texgen[0], fs->texgen[1], fs->matrix };
    fix_fill((float *)F, offsetof(XlFixedParams, state) / 4);
    if (set == 0) {                          /* a plain scene: identity transforms, colours 0..1, sane attenuation */
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++) {
                F->mv[i][j] = F->nm[i][j] = i == j;
                for (int t = 0; t < 4; t++)
                    F->tm[4 * t + i][j] = i == j;
            }
        for (int k = 0; k < 4; k++)
            F->scene[k] = fix_unit(), F->emission[k] = 1;
        for (int l = 0; l < 8; l++)
            for (int k = 0; k < 4; k++) {
                F->light[l].amb[k] = fix_unit() * 0.2f;
                F->light[l].dif[k] = fix_unit();
                F->light[l].dir[k] = k == 2;
                F->light[l].att[k] = k == 0 ? 1 : 0.01f;
            }
    }
    if (set == 1)                            /* no attenuation terms: k is 0 */
        for (int l = 0; l < 8; l++)
            memset(F->light[l].att, 0, 16);
    memcpy(F->state, w, 16);
}

static void bench_fixed(id<MTLFunction> frag);

static void test_fixed_equals_reference(void)
{
    static const char marker[] = "struct XlLightParams";
    const unsigned vars[2] = { 0, XL_VAR_FOG };
    enum { STATES = 150, SETS = 3 };
    NSError *err = nil;
    id<MTLLibrary> flib = [gpu newLibraryWithSource:kFixFragment options:opts() error:&err];
    id<MTLFunction> frag = [flib newFunctionWithName:@"f"];
    id<MTLBuffer> vb = [gpu newBufferWithLength:FIX_COUNT * sizeof(FixVtx) options:MTLResourceStorageModeShared];
    id<MTLBuffer> out[2];
    id<MTLRenderPipelineState> one[2];
    XlText text[2] = { { 0 }, { 0 } };
    size_t common[2] = { 0, 0 };
    FixVtx *v = vb.contents;
    int bad_states = 0;
    long shown = 0, compared = 0;
    if (!frag) {
        failures++;
        fprintf(stderr, "fixed fragment: %s\n", err.localizedDescription.UTF8String);
        return;
    }
    for (int k = 0; k < 2; k++) {
        const char *m;
        out[k] = [gpu newBufferWithLength:FIX_COUNT * FIX_OUT * 16 options:MTLResourceStorageModeShared];
        EXPECT(xl_emit_vertex_var(&text[k], NULL, 0, vars[k]));
        m = strstr(text[k].buf, marker);
        EXPECT(m != NULL);
        one[k] = m ? fix_pipeline(&text[k], frag) : nil;
        if (!one[k]) {
            failures++;
            return;
        }
        common[k] = (size_t)(m - text[k].buf);
    }
    for (int i = 0; i < STATES; i++) {
        int k = i % 4 == 3, bad = 0;
        XlFixedState fs = fix_state(i);
        XlText rt = { 0 };
        id<MTLRenderPipelineState> ref;
        EXPECT(ref_emit_fixed_vertex(&rt, text[k].buf, common[k], &fs, vars[k]));
        ref = fix_pipeline(&rt, frag);
        xl_text_release(&rt);
        if (!ref) {
            failures++;
            continue;
        }
        for (int set = 0; set < SETS; set++) {
            /* a pre-transformed batch reaches the shader with an all-zero state only */
            int pre = set == 2 && !(fs.light | fs.texgen[0] | fs.texgen[1] | fs.matrix);
            XlFixedParams F;
            XlFogParams G;
            XlVertexParams vp;
            fix_params(&fs, set, &F);
            memset(&vp, 0, sizeof vp);
            fix_fill(vp.xf[0], 8);
            for (int c = 0; c < 8; c++)
                vp.xf[c >> 2][c & 3] *= 1e-4f;   /* near the middle of the 64 x 64 target */
            vp.xf[2][2] = 0.5f;
            vp.xf[3][3] = 1;
            vp.xf_off[0] = vp.xf_off[1] = 32;
            vp.target[0] = vp.target[1] = 2.0f / 64;
            vp.target[2] = 1.0f / 0xFFFFFF;
            vp.target[3] = pre ? XL_PATH_PRETRANSFORMED : XL_PATH_FIXED;
            vp.pix[0] = vp.pix[1] = 1;
            vp.pix[2] = vp.pix[3] = 0.5f;
            memset(&G, 0, sizeof G);
            fix_fill(G.plane, 20);
            G.k[0] = 1 + (float)(fix_next() % 3);
            G.k[1] = (float)(fix_next() & 1);
            G.k[2] = 1.5f;
            G.k[3] = -0.01f;
            G.gen[0] = (float)(fix_next() % 7);
            for (int n = 0; n < FIX_COUNT; n++) {
                FixVtx *q = &v[n];
                fix_fill((float *)q, sizeof *q / 4);
                q->pos[3] = 1;
                for (int c = 0; c < 4; c++) {
                    q->dif[c] = fix_unit();
                    q->spec[c] = fix_unit();
                }
                if (pre) {
                    q->pos[0] = 64 * fix_unit();
                    q->pos[1] = 64 * fix_unit();
                }
                if (n % 16 == 0)
                    memset(q->normal, 0, 16);            /* no normal */
                if (n % 16 == 1)
                    memcpy(q->pos, F.light[n % 8].pos, 12);   /* at a light (identity model-view) */
                if (n % 16 == 2)
                    q->pos[0] = q->pos[1] = q->pos[2] = 0;    /* at the eye */
                if (n % 16 == 3)
                    memset(q->tc, 0, sizeof q->tc);
            }
            memset(out[0].contents, 0, out[0].length);
            memset(out[1].contents, 0, out[1].length);
            fix_draw(ref, vb, FIX_COUNT, &vp, &F, &G, out[0]);
            fix_draw(one[k], vb, FIX_COUNT, &vp, &F, &G, out[1]);
            for (int n = 0; n < FIX_COUNT; n++) {
                const uint32_t *a = (const uint32_t *)out[0].contents + n * FIX_OUT * 4;
                const uint32_t *b = (const uint32_t *)out[1].contents + n * FIX_OUT * 4;
                compared++;
                shown += a[FIX_OUT * 4 - 1] != 0;
                for (int c = 0; c < FIX_OUT * 4 && !bad; c++)
                    if (a[c] != b[c]) {
                        fprintf(stderr, "  state %d (light %08X texgen %08X %08X matrix %02X var %u) set %d vertex %d out "
                                "%d.%d: %08X, want %08X\n", i, fs.light, fs.texgen[0], fs.texgen[1], fs.matrix, vars[k],
                                set, n, c / 4, c % 4, b[c], a[c]);
                        bad++;
                    }
            }
        }
        bad_states += bad != 0;
    }
    printf("fixed-function shader against the per-state texts: %d states, %ld of %ld vertices drawn, %d states differ\n",
           (int)STATES, shown, compared, bad_states);
    EXPECT(bad_states == 0);
    EXPECT(shown > compared * 9 / 10);       /* the comparison saw the vertices */
    xl_text_release(&text[0]);
    xl_text_release(&text[1]);
    bench_fixed(frag);
}

/* MTL_FIXED_BENCH=1: vertex time of the one shader and of the per-state text (4M vertices, all off the target). */
static void bench_fixed(id<MTLFunction> frag)
{
    static const struct { const char *name; XlFixedState fs; } kind[] = {
        { "no feature", { 0 } },
        { "1 infinite light", { 0x00010003u, { 0, 0 }, 0 } },
        { "3 local lights", { 0x002A0003u, { 0, 0 }, 0 } },
        { "8 local lights", { 0xAAAA0003u, { 0, 0 }, 0 } },
        { "3 local lights, reflection, matrix", { 0x002A0003u, { 0x555u, 0 }, 1 } },
    };
    enum { N = 4000000 };
    XlText t = { 0 };
    id<MTLBuffer> vb, none;
    id<MTLRenderPipelineState> one;
    size_t common;
    XlVertexParams vp;
    XlFogParams G;
    if (!getenv("MTL_FIXED_BENCH") || !xl_emit_vertex(&t, NULL, 0))
        return;
    vb = [gpu newBufferWithLength:(NSUInteger)N * sizeof(FixVtx) options:MTLResourceStorageModeShared];
    fix_fill(vb.contents, (size_t)N * sizeof(FixVtx) / 4);
    memset(&vp, 0, sizeof vp);
    memset(&G, 0, sizeof G);
    vp.xf_off[0] = 1e5f;                     /* w is 1e-6 (the matrix is 0), x far to the right */
    vp.pix[0] = vp.pix[1] = 1;
    vp.target[0] = vp.target[1] = 2.0f / 64;
    vp.target[3] = XL_PATH_FIXED;
    common = (size_t)(strstr(t.buf, "struct XlLightParams") - t.buf);
    none = [gpu newBufferWithLength:FIX_OUT * 16 options:MTLResourceStorageModePrivate];
    one = fix_pipeline(&t, frag);
    for (size_t i = 0; i < sizeof kind / sizeof kind[0]; i++) {
        XlText rt = { 0 };
        id<MTLRenderPipelineState> ref;
        XlFixedParams F;
        double best[2] = { 1e9, 1e9 };
        ref_emit_fixed_vertex(&rt, t.buf, common, &kind[i].fs, 0);
        ref = fix_pipeline(&rt, frag);
        xl_text_release(&rt);
        fix_params(&kind[i].fs, 0, &F);
        for (int r = 0; r < 12; r++) {
            best[0] = fmin(best[0], fix_draw(ref, vb, N, &vp, &F, &G, none));
            best[1] = fmin(best[1], fix_draw(one, vb, N, &vp, &F, &G, none));
        }
        printf("bench %-36s per-state %.2f ms, one shader %.2f ms (4M vertices)\n", kind[i].name, best[0], best[1]);
    }
    xl_text_release(&t);
}

static void test_projected_q(void)
{
    static const uint32_t img[4] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu };
    id<MTLTexture> t2 = tex2d(2, 2, img);
    id<MTLTexture> tex[4] = { t2, t2, t2, t2 };
    XlCombState cs;
    XlPixelParams pp;
    Vtx v[4];
    uint32_t px[16];
    memset(&pp, 0, sizeof pp);
    pp.test[0] = 0x207;
    for (int t = 0; t < 4; t++)
        pp.coord[t][0] = pp.coord[t][1] = 1;
    memset(&cs, 0, sizeof cs);
    cs.w[XL_CS_STAGES] = 1;                  /* PROJECT2D */
    final_passes(&cs, R_T0);
    /* q from -1 (left) to +1 (right), (s, t) = (0.75, 0.25) q: q > 0 projects to green, q <= 0 is behind
     * the projector and gets the (0, 0) corner (red) */
    strip(v, (float[]){ 0, 0, 0, 0 });
    for (int i = 0; i < 4; i++) {
        float q = i & 1 ? 1.0f : -1.0f;
        v[i].tc[0][0] = 0.75f * q;
        v[i].tc[0][1] = 0.25f * q;
        v[i].tc[0][3] = q;
    }
    draw_projected = 1;
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL)) {
        EXPECT(px_is(px[4], 0xFFFF0000u) && px_is(px[5], 0xFFFF0000u));
        EXPECT(px_is(px[6], 0xFF00FF00u) && px_is(px[7], 0xFF00FF00u));
    }
    draw_projected = 0;                      /* without the rule (vertex programs, passed q): divided anyway */
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[4], 0xFF00FF00u) && px_is(px[7], 0xFF00FF00u));
    /* q exactly 0 at the left vertices: every pixel centre has q > 0 and projects */
    for (int i = 0; i < 4; i += 2)
        v[i].tc[0][0] = v[i].tc[0][1] = v[i].tc[0][3] = 0;
    draw_projected = 1;
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[4], 0xFF00FF00u) && px_is(px[7], 0xFF00FF00u));
    /* small positive q still projects */
    strip(v, (float[]){ 0.75e-4f, 0.25e-4f, 0, 1e-4f });
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL))
        EXPECT(px_is(px[5], 0xFF00FF00u));
    draw_projected = 0;
}


/* ======================================================================
 * The fog unit (XL_VAR_FOG): the vertex side turns the fog coordinate into the factor the FOG alpha reads
 * ====================================================================== */

static void set_reg_f(uint32_t *regs, uint32_t method, float f)
{
    memcpy(&regs[method / 4], &f, 4);
}

/* Pre-transformed strip, planar fog with the plane (0, 0, 0, d): the coordinate is d at every vertex. The final
 * combiner outputs the FOG alpha in rgb and alpha. Returns the factor read back (0..255), or -1. */
static int fog_factor(uint32_t mode, float bias, float scale, float d)
{
    static uint32_t regs[0x2000 / 4];
    XlCombState cs;
    XlPixelParams pp;
    id<MTLTexture> tex[4] = { nil, nil, nil, nil };
    Vtx v[4];
    uint32_t px[16];
    const float tc[4] = { 0, 0, 0, 1 };
    memset(regs, 0, sizeof regs);
    regs[0x029C / 4] = mode;
    regs[0x02A0 / 4] = 2;                  /* SET_FOG_GEN_MODE planar */
    set_reg_f(regs, 0x09C0, bias);
    set_reg_f(regs, 0x09C4, scale);
    set_reg_f(regs, 0x09DC, d);            /* plane w */
    xl_fog_fill(regs, &draw_fog);
    memset(&cs, 0, sizeof cs);
    cs.w[XL_CS_FINAL0] = ICW(IN(R_ZERO, 0, 0), IN(R_ZERO, 0, 0), IN(R_FOG, 1, 0), IN(R_ZERO, 0, 0));
    cs.w[XL_CS_FINAL1] = ICW(IN(R_ZERO, 0, 0), IN(R_ZERO, 0, 0), IN(R_FOG, 1, 0), 0);
    memset(&pp, 0, sizeof pp);
    pp.test[0] = 0x207;
    strip(v, tc);
    draw_var = XL_VAR_FOG;
    if (!draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL)) {
        draw_var = 0;
        failures++;
        return -1;
    }
    draw_var = 0;
    return (int)(px[5] & 0xFF);
}

static int near_byte(int got, float want)
{
    int w = (int)lrintf(want * 255.0f);
    if (abs(got - w) <= 1)
        return 1;
    fprintf(stderr, "  fog factor %d, want %d\n", got, w);
    return 0;
}

static void test_fog_unit(void)
{
    /* linear (0x2601): bias + d scale - 1; params 2, -1 (an XDK 5028 title's) make it 1 - d */
    EXPECT(near_byte(fog_factor(0x2601, 2.0f, -1.0f, 0.25f), 0.75f));
    EXPECT(near_byte(fog_factor(0x2601, 1.0f, 1.0f, 0.4f), 0.4f));     /* params 1, 1: the coordinate itself */
    EXPECT(near_byte(fog_factor(0x2601, 2.0f, -1.0f, -0.5f), 1.0f));   /* clamped */
    /* linear ABS (0x804) on |d| */
    EXPECT(near_byte(fog_factor(0x804, 2.0f, -1.0f, -0.25f), 0.75f));
    /* exp (0x800): bias + 2^(d scale 16) - 1.5 */
    EXPECT(near_byte(fog_factor(0x800, 1.5f, -0.25f, 0.25f), 0.5f));
    /* exp2 (0x801): bias + 2^(-d^2 scale^2 32) - 1.5 */
    EXPECT(near_byte(fog_factor(0x801, 1.5f, 0.25f, 0.5f), 0.70710678f));
    /* exp2 ABS (0x803) gives the same for -d */
    EXPECT(near_byte(fog_factor(0x803, 1.5f, 0.25f, -0.5f), 0.70710678f));
    /* the plain shader text is the variant-0 text */
    {
        XlText a = { 0 }, b = { 0 }, c = { 0 };
        EXPECT(xl_emit_vertex(&a, NULL, 0) && xl_emit_vertex_var(&b, NULL, 0, 0) && xl_emit_vertex_var(&c, NULL, 0, XL_VAR_FOG));
        EXPECT(a.len == b.len && !memcmp(a.buf, b.buf, a.len));
        EXPECT(c.len != a.len);
        xl_text_release(&a);
        xl_text_release(&b);
        xl_text_release(&c);
    }
}


/* W-buffer (XL_VAR_WDEPTH): the fragment's depth is its true w / zmax, w interpolated perspective-correct */
static void test_wdepth(void)
{
    XlCombState cs;
    XlPixelParams pp;
    id<MTLTexture> tex[4] = { nil, nil, nil, nil };
    Vtx v[4];
    uint32_t px[16];
    const float tc[4] = { 0, 0, 0, 1 };
    const float zmax = 16777215.0f, wl = 0x100000, wr = 0x400000;
    memset(&cs, 0, sizeof cs);
    final_passes(&cs, R_V0);
    memset(&pp, 0, sizeof pp);
    pp.test[0] = 0x207;
    pp.zrange[2] = 1.0f / zmax;
    strip(v, tc);
    for (int i = 0; i < 4; i++) {
        v[i].pos[2] = 0.9f * zmax;                     /* window z: not what is stored */
        v[i].pos[3] = 1.0f / (v[i].pos[0] == 0 ? wl : wr);   /* pre-transformed: rhw */
    }
    draw_var = XL_VAR_WDEPTH;
    if (draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px, 1, NULL, 0, NULL)) {
        for (int x = 0; x < 4; x++) {
            float t = (x + 0.5f) / 4.0f;
            float w = 1.0f / ((1.0f - t) / wl + t / wr);  /* the true w at the pixel centre */
            float got = draw_depth[4 + x] * zmax;
            if (fabsf(got - w) > w * 2e-3f)
                fprintf(stderr, "  W depth x %d: %g, want %g\n", x, got, w);
            EXPECT(fabsf(got - w) <= w * 2e-3f);
        }
        EXPECT(px_is(px[5], 0xFFFF0000u));            /* the colour still comes out */
    }
    draw_var = 0;
    /* the plain pixel shader is the variant-0 text; W changes only the W text */
    {
        XlText a = { 0 }, b = { 0 }, c = { 0 };
        EXPECT(xl_emit_pixel(&a, &cs, 1) && xl_emit_pixel_var(&b, &cs, 1, 0) &&
               xl_emit_pixel_var(&c, &cs, 1, XL_VAR_WDEPTH));
        EXPECT(a.len == b.len && !memcmp(a.buf, b.buf, a.len));
        EXPECT(c.len != a.len);
        xl_text_release(&a);
        xl_text_release(&b);
        xl_text_release(&c);
    }
}

/* ======================================================================
 * Golden text: the shaders of state the renderer already handled stay byte for byte the same
 * ====================================================================== */

static uint32_t golden_rng = 0x2545F491u;
static uint32_t golden_next(void)
{
    golden_rng ^= golden_rng << 13;
    golden_rng ^= golden_rng >> 17;
    golden_rng ^= golden_rng << 5;
    return golden_rng;
}

static uint64_t golden_mix(uint64_t h, const XlText *t)
{
    for (size_t i = 0; i < t->len; i++)
        h = (h ^ (uint8_t)t->buf[i]) * 0x100000001b3ull;
    return h;
}

/* Digests recorded at commit e6de144 (before the fixed-function lighting, texgen and projective-q work). The pixel
 * digest was recorded again (the water fix branch) for two intended text changes: the bump-environment modes (6, 7 on stages
 * 1..3) and PROJECT3D (2) dividing by q like PROJECT2D. The vertex digest was recorded again at commit 736e19e over the
 * vertex programs alone, when the fixed-function shader became one text (test_fixed_equals_reference covers that one). */
#define GOLDEN_VERTEX 0x53292EDEF39A9C4Full
#define GOLDEN_PIXEL 0x9ABA96DB44B7C74Aull

/* The cold-measurement number: in the text of every kind of shader, and no pixel changes. */
static void test_cold_nonce(void)
{
    static const uint32_t img[4] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu };
    id<MTLTexture> t2 = tex2d(2, 2, img);
    id<MTLTexture> tex[4] = { t2, t2, t2, t2 };
    const uint32_t nop[1][4] = { { 0, 0, 0, 1 } };
    XlCombState cs;
    XlPixelParams pp;
    Vtx v[4];
    uint32_t px[2][16];
    XlText t[3] = { { 0 } };
    memset(&cs, 0, sizeof cs);
    cs.w[XL_CS_STAGES] = 1;
    final_passes(&cs, R_T0);
    memset(&pp, 0, sizeof pp);
    pp.test[0] = 0x207;
    pp.coord[0][0] = pp.coord[0][1] = 1;
    strip(v, (float[]){ 1.5f, 0.5f, 0, 2 });
    EXPECT(draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px[0], 1, NULL, 0, NULL));
    xl_set_cold_nonce(1234567);
    EXPECT(xl_emit_vertex(&t[0], NULL, 0) && xl_emit_vertex(&t[1], nop, 1) && xl_emit_pixel(&t[2], &cs, 1));
    EXPECT(!strstr(t[2].buf, "discard_fragment"));      /* the number does not bring a discard back */
    for (int i = 0; i < 3; i++) {
        EXPECT(strstr(t[i].buf, "== 1234567.0") != NULL);
        xl_text_release(&t[i]);
    }
    EXPECT(draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px[1], 1, NULL, 0, NULL));
    EXPECT(!memcmp(px[0], px[1], sizeof px[0]));
    xl_set_cold_nonce(0);
}

static void test_golden_text(void)
{
    uint64_t hv = 0xcbf29ce484222325ull, hp = 0xcbf29ce484222325ull;
    XlText t = { 0 };
    golden_rng = 0x2545F491u;
    /* 300 programs of 1..40 random instructions */
    for (int p = 0; p < 300; p++) {
        uint32_t ins[40][4];
        unsigned n = 1 + golden_next() % 40;
        for (unsigned i = 0; i < n; i++)
            for (int d = 0; d < 4; d++)
                ins[i][d] = golden_next();
        for (unsigned i = 0; i < n; i++)
            ins[i][3] &= ~1u;
        ins[n - 1][3] |= 1u;
        EXPECT(xl_emit_vertex(&t, (const uint32_t (*)[4])ins, n));
        hv = golden_mix(hv, &t);
        xl_text_release(&t);
    }
    /* 600 random combiner states (every stage mode, projective stages included), both alpha-test roundings */
    for (int s = 0; s < 600; s++) {
        XlCombState cs;
        for (int i = 0; i < XL_CS_COUNT; i++)
            cs.w[i] = golden_next();
        if (s % 3 == 0)                       /* some states with every stage projective (mode 1) */
            cs.w[XL_CS_STAGES] = 0x1u | 0x1u << 5 | 0x1u << 10 | 0x1u << 15;
        EXPECT(xl_emit_pixel_var(&t, &cs, s & 1, XL_VAR_PLAIN));
        hp = golden_mix(hp, &t);
        xl_text_release(&t);
    }
    if (hv != GOLDEN_VERTEX || hp != GOLDEN_PIXEL)
        fprintf(stderr, "golden: vertex 0x%016llXull pixel 0x%016llXull\n", (unsigned long long)hv,
                (unsigned long long)hp);
    EXPECT(hv == GOLDEN_VERTEX);
    EXPECT(hp == GOLDEN_PIXEL);
}

/* ======================================================================
 * XL_VAR_DISCARD: which draws can drop a pixel, and the shader of those that cannot
 * ====================================================================== */

/* Every (alpha test, function, clip-range control, clip range, depth buffer) state against what the two tests do. */
static void test_discard_var(void)
{
    static uint32_t regs[0x2000 / 4];
    static const struct { uint32_t fn; int drops; } fns[] = {
        { 0, 0 }, { 0x1FF, 0 }, { 0x200, 1 }, { 0x201, 1 }, { 0x202, 1 }, { 0x203, 1 }, { 0x204, 1 }, { 0x205, 1 },
        { 0x206, 1 }, { 0x207, 0 }, { 0x208, 0 } };
    static const struct { uint32_t control; int cull; } ctl[] = { { 0, 1 }, { 1, 1 }, { 0x101, 1 }, { 0x10, 0 }, { 0x11, 0 } };
    static const uint32_t zmaxes[3] = { 0, 0xFFFF, 0xFFFFFF };                          /* 0: the cull does not apply */
    static const struct { float lo, hi; int cull; uint32_t full; } range[] = {          /* full: for this depth buffer */
        { 0, 16777215.0f, 1, 0xFFFFFF }, { 0, 65535.0f, 1, 0xFFFF }, { -0.0f, 65535.0f, 1, 0xFFFF }, { 0, 65534.0f, 1, 0 },
        { 0, 65536.0f, 1, 0 }, { 0, 16777214.0f, 1, 0 }, { 1, 16777215.0f, 1, 0 }, { -1, 65535.0f, 1, 0 },
        { 0.25f, 0.5f, 1, 0 }, { 0, 0, 0, 0 }, { 5, 1, 0, 0 } };
    int wrong = 0;
    for (int on = 0; on < 2; on++)
        for (unsigned f = 0; f < sizeof fns / sizeof fns[0]; f++)
            for (unsigned c = 0; c < sizeof ctl / sizeof ctl[0]; c++)
                for (unsigned r = 0; r < sizeof range / sizeof range[0]; r++)
                    for (int d = 0; d < 3; d++) {
                        int alpha = on && fns[f].drops, cull = zmaxes[d] && ctl[c].cull && range[r].cull;
                        int full = cull && range[r].full == zmaxes[d];
                        unsigned want = (alpha || (cull && !full) ? XL_VAR_DISCARD : 0) | (full ? XL_VAR_CLIP_FULL : 0), got;
                        regs[0x300 / 4] = (uint32_t)on;
                        regs[0x33C / 4] = fns[f].fn;
                        regs[0x1D78 / 4] = ctl[c].control;
                        memcpy(&regs[0x394 / 4], &range[r].lo, 4);
                        memcpy(&regs[0x398 / 4], &range[r].hi, 4);
                        got = xl_discard_var(regs, zmaxes[d]);
                        checks++;
                        if (got != want) {
                            wrong++;
                            fprintf(stderr, "FAIL discard bits: test %d func %X control %X range %g..%g zmax %X: %X, want %X\n",
                                    on, fns[f].fn, ctl[c].control, range[r].lo, range[r].hi, zmaxes[d], got, want);
                        }
                    }
    failures += wrong;
    EXPECT(((XL_VAR_DISCARD | XL_VAR_CLIP_FULL | XL_VAR_BORDER | XL_VAR_PLAIN) &
            (XL_VAR_FOG | XL_VAR_WDEPTH | XL_VAR_PROJECTED(0xF))) == 0);
}

static int text_has(const XlCombState *cs, unsigned var, const char *what)
{
    XlText t = { 0 };
    int has;
    EXPECT(xl_emit_pixel_var(&t, cs, 1, var));
    has = t.buf && strstr(t.buf, what) != NULL;
    xl_text_release(&t);
    return has;
}

/* The shader without the bit: no discard in it, and the picture and the depth of every draw that drops no pixel are the
 * same bit for bit; a draw that does drop pixels shows that the comparison sees them. */
static void test_no_discard(void)
{
    static const uint32_t img[4] = { 0x40FF0000u, 0x8000FF00u, 0xC00000FFu, 0xFFFFFFFFu };
    static const struct { uint32_t stages; int reg; } sets[] = {
        { 0, R_V0 }, { 1, R_T0 }, { 1 | 1 << 5, R_T1 }, { 4, R_T0 }, { 1 | 5 << 5, R_T0 } };     /* 5: a clip-plane stage */
    id<MTLTexture> t2 = tex2d(2, 2, img);
    id<MTLTexture> tex[4] = { t2, t2, t2, t2 };
    static const unsigned vars[2] = { 0, XL_VAR_WDEPTH };
    for (unsigned s = 0; s < sizeof sets / sizeof sets[0]; s++) {
        int planes = s == sizeof sets / sizeof sets[0] - 1;
        XlCombState cs;
        XlPixelParams pp;
        Vtx v[4];
        memset(&cs, 0, sizeof cs);
        cs.w[XL_CS_STAGES] = sets[s].stages;
        final_passes(&cs, sets[s].reg);
        for (int k = 0; k < 2; k++) {
            uint32_t px[3][16];
            float depth[2][16];
            EXPECT(text_has(&cs, vars[k] | XL_VAR_DISCARD, "xl_alpha_pass") &&
                   text_has(&cs, vars[k] | XL_VAR_DISCARD, "P.zrange.x"));
            EXPECT(!text_has(&cs, vars[k], "xl_alpha_pass") && !text_has(&cs, vars[k], "P.zrange.x"));
            EXPECT(text_has(&cs, vars[k], "discard_fragment") == planes);      /* a clip-plane stage keeps its own */
            memset(&pp, 0, sizeof pp);
            pp.test[0] = 0x207;
            pp.test[1] = 200;
            pp.zrange[2] = 1.0f / 0xFFFFFF;
            for (int t = 0; t < 4; t++)
                pp.coord[t][0] = pp.coord[t][1] = 1;
            strip(v, (float[]){ 0.25f, 0.75f, 0.5f, 1 });
            for (int i = 0; i < 4; i++) {
                v[i].pos[2] = (0.2f + 0.2f * (float)i) * 0xFFFFFF;
                v[i].pos[3] = 1.0f / (float)(0x100000 * (i + 1));
                v[i].col[1] = 0.3f * (float)i;
                v[i].col[3] = 0.25f * (float)(i + 1);
                v[i].tc[0][0] = (float)(i & 1);
                v[i].tc[1][0] = (float)(i & 1) - 0.5f;          /* the clip plane cuts the left half */
            }
            draw_var = vars[k];
            for (int bit = 0; bit < 2; bit++) {
                draw_discard = bit ? XL_VAR_DISCARD : 0;
                EXPECT(draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px[bit], 1, NULL, 0, NULL));
                memcpy(depth[bit], draw_depth, sizeof draw_depth);
            }
            EXPECT(!memcmp(px[0], px[1], sizeof px[0]));
            if (vars[k])
                EXPECT(!memcmp(depth[0], depth[1], sizeof depth[0]));
            pp.test[0] = 0x200;                                  /* NEVER: only the shader with the bit obeys it */
            EXPECT(draw(&cs, &pp, tex, v, 4, MTLPrimitiveTypeTriangleStrip, px[2], 1, NULL, 0, NULL));
            EXPECT(memcmp(px[1], px[2], sizeof px[1]) != 0);
        }
    }
    draw_var = 0;
    draw_discard = XL_VAR_DISCARD;
}

/* ======================================================================
 * Pixel text chosen per draw: every choice gives the bits of the plain text
 * ====================================================================== */

/* The kernel around xl_combine: COMB_SETS sets of inputs (t0..t3, v0, v1, fog) to the final colour. */
enum { COMB_SETS = 512 };
static const char kCombSets[] =
    "kernel void t_sets(device const float4 *in [[buffer(0)]], constant XlPixelParams &P [[buffer(1)]],\n"
    "                   device float4 *out [[buffer(2)]]) {\n"
    "    for (int i = 0; i < 512; i++) {\n"
    "        float4 t[4] = { in[7 * i], in[7 * i + 1], in[7 * i + 2], in[7 * i + 3] };\n"
    "        out[i] = xl_combine(t, in[7 * i + 4], in[7 * i + 5], in[7 * i + 6].x, P);\n"
    "    }\n"
    "}\n";

/* The last general stage leaves its clamps to the final combiner, which saturates everything it reads: random combiner
 * states of 1..3 stages, inputs from -2 to 2 with the ends, both zeros, infinities and NaN among them. */
static void test_last_stage_clamp(void)
{
    static const float odd[] = { 0.0f, -0.0f, 1.0f, -1.0f, 0.5f, INFINITY, -INFINITY, NAN };
    static float in[7 * COMB_SETS][4], out[2][COMB_SETS][4];
    int unlike = 0, varied = 0;
    golden_rng = 0x1B873593u;
    for (int s = 0; s < 80; s++) {
        XlCombState cs;
        XlPixelParams pp;
        for (int i = 0; i < XL_CS_COUNT; i++)
            cs.w[i] = golden_next();
        cs.w[XL_CS_STAGES] = 0;
        cs.w[XL_CS_CONTROL] = (cs.w[XL_CS_CONTROL] & ~0xFFu) | (1u + (uint32_t)s % 3u);
        if (s % 2 == 0) {                       /* half of them surely show the last stage: its sums in r0, r0 out */
            int last = s % 3;
            cs.w[XL_CS_COLOR_OUT(last)] = (cs.w[XL_CS_COLOR_OUT(last)] & ~0xF00u) | OCW(0, 0, R_R0);
            cs.w[XL_CS_ALPHA_OUT(last)] = (cs.w[XL_CS_ALPHA_OUT(last)] & ~0xF00u) | OCW(0, 0, R_R0);
            final_passes(&cs, R_R0);
        }
        memset(&pp, 0, sizeof pp);
        for (int i = 0; i < 8; i++)
            for (int c = 0; c < 4; c++) {
                pp.k0[i][c] = (float)(golden_next() & 0xFF) / 255.0f;
                pp.k1[i][c] = (float)(golden_next() & 0xFF) / 255.0f;
            }
        for (int i = 0; i < 7 * COMB_SETS; i++)
            for (int c = 0; c < 4; c++) {
                uint32_t r = golden_next();
                in[i][c] = r % 16 == 0 ? odd[(r >> 8) & 7] : (float)(r >> 8) / (float)0xFFFFFF * 4.0f - 2.0f;
            }
        for (int k = 0; k < 2; k++) {
            XlText t = { 0 };
            void *data[3] = { in, &pp, out[k] };
            size_t size[3] = { sizeof in, sizeof pp, sizeof out[k] };
            id<MTLLibrary> lib;
            EXPECT(xl_emit_pixel_var(&t, &cs, 1, k ? 0 : XL_VAR_PLAIN));
            lib = build(&t, kCombSets);
            xl_text_release(&t);
            EXPECT(lib != nil);
            if (!lib)
                return;
            run(lib, "t_sets", 3, data, size);
        }
        unlike += memcmp(out[0], out[1], sizeof out[0]) != 0;
        varied += memcmp(out[0][0], out[0][1], 16) != 0;
    }
    if (unlike)
        fprintf(stderr, "  %d of 80 combiner states differ\n", unlike);
    EXPECT(unlike == 0);
    EXPECT(varied > 40);
}

static int text_count(const XlCombState *cs, unsigned var, const char *what)
{
    XlText t = { 0 };
    int n = 0;
    EXPECT(xl_emit_pixel_var(&t, cs, 1, var));
    for (const char *p = t.buf; p && (p = strstr(p, what)); p++)
        n++;
    xl_text_release(&t);
    return n;
}

static void test_last_stage_text(void)
{
    XlCombState cs;
    memset(&cs, 0, sizeof cs);
    for (unsigned n = 0; n <= 8; n++) {
        cs.w[XL_CS_CONTROL] = n;
        EXPECT(text_count(&cs, XL_VAR_PLAIN, "clamp(") == 6 * (int)n);
        EXPECT(text_count(&cs, 0, "clamp(") == (n ? 6 * (int)(n - 1) : 0));      /* an earlier stage keeps its own */
    }
}

/* One quad of the pictures below: the depth and w of its corners, the size of its texture coordinates and their q. */
typedef struct { float z[4], w[4], q[4]; } Quad;
static const Quad kQuads[] = {
    { { 0.5f, 0.5f, 0.5f, 0.5f }, { 1, 1, 1, 1 }, { 1, 1, 1, 1 } },                     /* flat */
    { { 0.1f, 0.4f, 0.7f, 0.9f }, { 1, 4.7f, 3.3f, 7 }, { 1, 1, 1, 1 } },               /* in perspective */
    { { -0.4f, 1.3f, 0.2f, 0.8f }, { 1, 4.7f, 3.3f, 7 }, { 1, 0.3f, 2, 1.7f } },        /* through both ends of the depth */
    { { 0.0f, 1.0f, 0.0f, 1.0f }, { 1, 2.1f, 3.3f, 0.7f }, { 1, 1, 1, 1 } },            /* from end to end */
    { { 0.0f, 0.0f, 1.0f, 1.0f }, { 1, 5, 9, 2 }, { 1, 0, -1, 0.5f } },                 /* q through 0 */
    { { 1.0f, 1.0f, 1.0f, 1.0f }, { 1, 3, 5, 9 }, { -1, -1, -2, -1 } },                 /* on the far end; q below 0 */
    { { 0.0f, 0.0f, 0.0f, 0.0f }, { 1, 3, 5, 9 }, { 0, 0, 0, 0 } } };                   /* on the near end; q 0 */
enum { PIC = 64 };
static const uint32_t (*pic_prog)[4];       /* a vertex program for picture(); NULL: the pre-transformed path */
static unsigned pic_len;

/* The quad over a PIC x PIC target with the pixel text of `var`; every pixel's colour. zmax: the depth buffer's. */
static int picture(const XlCombState *cs, const XlPixelParams *pp, unsigned var, const Quad *q, float zmax,
                   uint32_t px[PIC * PIC])
{
    static NSMutableDictionary<NSString *, id<MTLRenderPipelineState>> *made;      /* by pixel text */
    static NSMutableDictionary<NSString *, id<MTLLibrary>> *verts;
    id<MTLLibrary> vert;
    static id<MTLTexture> tex;
    static id<MTLSamplerState> smp;
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                  width:PIC height:PIC mipmapped:NO];
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    id<MTLRenderPipelineState> ps;
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLRenderCommandEncoder> e;
    XlVertexParams vp;
    XlFixedParams fixed;
    XlText vt = { 0 }, ft = { 0 };
    NSString *key, *vkey;
    Vtx v[4];
    if (!made) {
        static uint32_t img[16 * 16];
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        made = [NSMutableDictionary dictionary];
        verts = [NSMutableDictionary dictionary];
        for (int i = 0; i < 256; i++)
            img[i] = golden_next();
        tex = tex2d(16, 16, img);
        sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
        sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeRepeat;
        smp = [gpu newSamplerStateWithDescriptor:sd];
    }
    EXPECT(xl_emit_vertex(&vt, pic_prog, pic_len) && xl_emit_pixel_var(&ft, cs, 1, var));
    vkey = @(vt.buf);
    key = [vkey stringByAppendingString:@(ft.buf)];
    if (!(vert = verts[vkey]) && (vert = build(&vt, NULL)))
        verts[vkey] = vert;
    xl_text_release(&vt);
    if (!(ps = made[key])) {
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        NSError *err = nil;
        d.vertexFunction = [vert newFunctionWithName:@"xl_vertex"];
        d.fragmentFunction = [build(&ft, NULL) newFunctionWithName:@"xl_pixel"];
        d.vertexDescriptor = vtx_layout();
        d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        ps = d.fragmentFunction ? [gpu newRenderPipelineStateWithDescriptor:d error:&err] : nil;
        if (ps)
            made[key] = ps;
    }
    xl_text_release(&ft);
    if (!ps)
        return 0;
    td.usage = MTLTextureUsageRenderTarget;
    td.storageMode = MTLStorageModeShared;
    pass.colorAttachments[0].texture = [gpu newTextureWithDescriptor:td];
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0.2, 0.4, 0.6, 0.8);          /* a dropped pixel shows */
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    strip(v, (float[]){ 0, 0, 0, 1 });
    for (int i = 0; i < 4; i++) {
        v[i].pos[0] *= PIC / 4;
        v[i].pos[1] *= PIC / 4;
        v[i].pos[2] = q->z[i] * zmax;
        v[i].pos[3] = 1.0f / q->w[i];
        for (int c = 0; c < 4; c++)
            v[i].col[c] = 0.25f + 0.25f * (float)((i + c) & 3);
        for (int t = 0; t < 4; t++) {                              /* -0.6 .. 1.7: over both borders */
            v[i].tc[t][0] = (i & 1 ? 1.7f : -0.6f) + 0.1f * (float)t;
            v[i].tc[t][1] = i & 2 ? 1.4f : -0.3f;
            v[i].tc[t][3] = q->q[i];
        }
    }
    memset(&vp, 0, sizeof vp);
    vp.target[0] = vp.target[1] = 2.0f / PIC;
    vp.target[2] = 1.0f / zmax;
    vp.target[3] = pic_prog ? XL_PATH_PROGRAM : XL_PATH_PRETRANSFORMED;
    vp.pix[0] = vp.pix[1] = 1;
    vp.pix[2] = vp.pix[3] = 0.5f;
    memset(&fixed, 0, sizeof fixed);
    e = [cb renderCommandEncoderWithDescriptor:pass];
    [e setRenderPipelineState:ps];
    [e setDepthClipMode:MTLDepthClipModeClamp];
    vtx_bind(e, [gpu newBufferWithBytes:v length:sizeof v options:MTLResourceStorageModeShared]);
    [e setVertexBytes:&vp length:sizeof vp atIndex:16];
    [e setVertexBuffer:[gpu newBufferWithLength:192 * 16 options:MTLResourceStorageModeShared] offset:0 atIndex:17];
    [e setVertexBytes:&fixed length:sizeof fixed atIndex:18];
    [e setFragmentBytes:pp length:sizeof *pp atIndex:0];
    for (NSUInteger t = 0; t < 4; t++) {
        [e setFragmentTexture:tex atIndex:t];
        [e setFragmentSamplerState:smp atIndex:t];
    }
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [e endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    [pass.colorAttachments[0].texture getBytes:px bytesPerRow:PIC * 4 fromRegion:MTLRegionMake2D(0, 0, PIC, PIC)
                                   mipmapLevel:0];
    return cb.error == nil;
}

/* A state whose picture shows stage t's texture: stage 0..t sample with `mode` on stage t, plain ones before it. */
static XlCombState one_texture(int t, unsigned mode)
{
    XlCombState cs;
    memset(&cs, 0, sizeof cs);
    for (int s = 0; s < t; s++)
        cs.w[XL_CS_STAGES] |= 1u << (5 * s);
    cs.w[XL_CS_STAGES] |= mode << (5 * t);
    cs.w[XL_CS_CONTROL] = 1;
    cs.w[XL_CS_COLOR_IN(0)] = ICW(IN(R_T0 + t, 0, 0), IN(R_V0, 0, 0), 0, 0);
    cs.w[XL_CS_COLOR_OUT(0)] = OCW(0, 0, R_R0);
    cs.w[XL_CS_ALPHA_IN(0)] = ICW(IN(R_T0 + t, 1, 0), IN(R_V0, 1, 0), 0, 0);
    cs.w[XL_CS_ALPHA_OUT(0)] = OCW(0, 0, R_R0);
    final_passes(&cs, R_R0);
    return cs;
}

/* xl_border_var: exactly the draws whose parameters switch a border test on. */
static void test_border_var(void)
{
    static uint32_t regs[0x2000 / 4];
    static const struct { uint32_t address; int border; } ad[] = {
        { 0, 0 }, { 0x00010101u, 0 }, { 0x00030303u, 0 }, { 0x00010104u, 1 }, { 0x00010401u, 1 }, { 0x00040404u, 1 },
        { 0x00040101u, 0 }, { 0x00050505u, 0 } };                            /* the third axis (P) is not used */
    for (int t = 0; t < 4; t++)
        for (unsigned m = 0; m < 19; m++)
            for (unsigned a = 0; a < sizeof ad / sizeof ad[0]; a++) {
                XlCombState cs = one_texture(t, m);
                int want = ad[a].border && xl_stage_kind(&cs, t) == XL_SAMPLE_2D;
                memset(regs, 0, sizeof regs);
                regs[(0x1B08 + 0x40 * t) / 4] = ad[a].address;
                EXPECT(xl_border_var(regs, &cs) == (want ? XL_VAR_BORDER : 0));
            }
}

static void test_no_border(void)
{
    static uint32_t px[2][PIC * PIC];
    int shown = 0;
    for (int t = 0; t < 4; t += 3)
        for (int m = 0; m < 4; m++) {
            static const unsigned modes[4] = { 1, 2, 9, 1 };
            unsigned projected = m == 3 ? XL_VAR_PROJECTED(1u << t) : 0;
            XlCombState cs = one_texture(t, modes[m]);
            EXPECT(text_has(&cs, XL_VAR_BORDER | projected, "bool off") && text_has(&cs, XL_VAR_PLAIN | projected, "bool off"));
            EXPECT(!text_has(&cs, projected, "bool off"));
            for (unsigned q = 0; q < sizeof kQuads / sizeof kQuads[0]; q++)
                for (int b = 0; b < 4; b++) {                              /* border on neither, u, v, both */
                    XlPixelParams pp;
                    memset(&pp, 0, sizeof pp);
                    pp.test[0] = 0x207;
                    for (int s = 0; s < 4; s++) {
                        pp.coord[s][0] = pp.coord[s][1] = 1;
                        pp.edge[s][0] = pp.edge[s][3] = 1;
                    }
                    pp.coord[t][2] = (float)(b & 1);
                    pp.coord[t][3] = (float)(b >> 1);
                    EXPECT(picture(&cs, &pp, XL_VAR_PLAIN | projected, &kQuads[q], 0xFFFFFF, px[0]));
                    EXPECT(picture(&cs, &pp, (b ? XL_VAR_BORDER : 0) | projected, &kQuads[q], 0xFFFFFF, px[1]));
                    EXPECT(!memcmp(px[0], px[1], sizeof px[0]));
                    if (b) {                                     /* the text without the test: the border is missing */
                        EXPECT(picture(&cs, &pp, projected, &kQuads[q], 0xFFFFFF, px[1]));
                        shown += memcmp(px[0], px[1], sizeof px[0]) != 0;
                    }
                }
        }
    EXPECT(shown > 100);
}

/* mov o[reg].mask <- v[in] */
static Op mov_out(int reg, int mask, int in)
{
    Op o = op(1, 0);
    o.a_kind = 2;
    o.in_reg = in;
    o.out_is_reg = 1;
    o.out_addr = reg;
    o.out_mask = mask;
    return o;
}

/* Which outputs keep w = 1: any write that touches w counts, by either unit; writes elsewhere and after the end do not. */
static void test_prog_q_one(void)
{
    uint32_t ins[4][4];
    XlCombState cs;
    Op o[4];
    for (int t = 0; t < 4; t++)
        for (int mask = 0; mask < 16; mask++)
            for (int ilu = 0; ilu < 2; ilu++) {
                unsigned want = mask & 1 ? 0xFu & ~(1u << t) : 0xFu;
                o[0] = mov_out(O_POS, MASK_XYZW, 0);
                o[1] = mov_out(O_T0 + t, mask, 9);
                o[1].out_ilu = ilu;
                o[2] = mov_out(O_D0, MASK_XYZW, 3);
                o[2].last = 1;
                o[3] = mov_out(O_T0 + (t + 1) % 4, MASK_XYZW, 9);                   /* after the end */
                for (int i = 0; i < 4; i++)
                    pack(&o[i], ins[i]);
                EXPECT(xl_prog_q_one((const uint32_t (*)[4])ins, 4) == want);
                o[1].out_is_reg = 0;                                               /* a constant, not an output */
                pack(&o[1], ins[1]);
                EXPECT(xl_prog_q_one((const uint32_t (*)[4])ins, 4) == 0xF);
            }
    EXPECT(xl_prog_q_one(NULL, 0) == 0);                                           /* no program: not known */
    memset(&cs, 0, sizeof cs);
    cs.w[XL_CS_STAGES] = 1 | 2 << 5 | 9 << 10 | 3 << 15;                           /* 2D, 3D projective, others */
    EXPECT(xl_q_one_var(0xF, &cs) == XL_VAR_Q_ONE(3) && xl_q_one_var(2, &cs) == XL_VAR_Q_ONE(2) && !xl_q_one_var(0, &cs));
    EXPECT((XL_VAR_Q_ONE(0xF) & (XL_VAR_FOG | XL_VAR_WDEPTH | XL_VAR_DISCARD | XL_VAR_CLIP_FULL | XL_VAR_PROJECTED(0xF) |
                                 XL_VAR_BORDER | XL_VAR_PLAIN)) == 0 && XL_VAR_Q_ONE(0xF) <= 0x7FFF);
}

/* w = 1 at every vertex: the text without the division gives the plain text's bytes, in perspective too. */
static void test_q_one(void)
{
    static uint32_t px[2][PIC * PIC];
    Op o[4] = { mov_out(O_POS, MASK_XYZW, 0), mov_out(O_D0, MASK_XYZW, 3), mov_out(O_T0, MASK_XYZW, 9),
                mov_out(O_T0 + 1, MASK_XYZW, 10) };
    static const unsigned modes[2] = { 1, 2 };
    int shown = 0;
    golden_rng = 0x6A09E667u;
    o[3].last = 1;
    for (int m = 0; m < 2; m++)
        for (int t = 0; t < 2; t++) {
            XlCombState cs = one_texture(t, modes[m]);
            XlPixelParams pp;
            uint32_t xy[4][4], all[4][4];
            unsigned var;
            for (int i = 0; i < 4; i++) {
                o[i].out_mask = MASK_XYZW;
                pack(&o[i], all[i]);
                o[i].out_mask = i < 2 ? MASK_XYZW : 0xC;
                pack(&o[i], xy[i]);
            }
            var = xl_q_one_var(xl_prog_q_one((const uint32_t (*)[4])xy, 4), &cs);
            EXPECT(var && !text_has(&cs, var, "/ tc[") && text_has(&cs, XL_VAR_PLAIN | var, "/ tc["));
            EXPECT(xl_q_one_var(xl_prog_q_one((const uint32_t (*)[4])all, 4), &cs) == 0);
            memset(&pp, 0, sizeof pp);
            pp.test[0] = 0x207;
            for (int s = 0; s < 4; s++) {
                pp.coord[s][0] = 0.9f;                    /* as a sub-rectangle: the scale stays */
                pp.coord[s][1] = 1.1f;
            }
            for (unsigned q = 0; q < sizeof kQuads / sizeof kQuads[0] + 60; q++) {
                Quad quad = kQuads[q % (sizeof kQuads / sizeof kQuads[0])];
                if (q >= sizeof kQuads / sizeof kQuads[0])
                    for (int i = 0; i < 4; i++)
                        quad.w[i] = exp2f((float)(golden_next() & 0xFFF) / 409.6f - 5.0f);        /* 1/32 .. 32 */
                pic_prog = (const uint32_t (*)[4])xy;
                pic_len = 4;
                EXPECT(picture(&cs, &pp, XL_VAR_PLAIN, &quad, 0xFFFFFF, px[0]));
                EXPECT(picture(&cs, &pp, var, &quad, 0xFFFFFF, px[1]));
                EXPECT(!memcmp(px[0], px[1], sizeof px[0]));
                pic_prog = (const uint32_t (*)[4])all;                     /* a q of its own: the division is needed */
                EXPECT(picture(&cs, &pp, XL_VAR_PLAIN, &quad, 0xFFFFFF, px[0]));
                EXPECT(picture(&cs, &pp, var, &quad, 0xFFFFFF, px[1]));
                shown += memcmp(px[0], px[1], sizeof px[0]) != 0;
            }
        }
    pic_prog = NULL;
    pic_len = 0;
    EXPECT(shown > 50);
}

/* The kernel that counts, over many (z times w, w) pairs, where the compare of the XL_VAR_CLIP_FULL text (xl_clip_full)
 * and the plain text's divided test disagree: out[0] pairs, out[1] unlike, out[2] dropped, out[3..4] the first unlike. */
static const char kClipPairs[] =
    "static bool plain_cut(float2 zw) { float z = zw.x / zw.y; return zw.y > 0.0 && (z < 0.0 || z > 1.0); }\n"
    "kernel void t_clip(device atomic_uint *out [[buffer(0)]], uint2 id [[thread_position_in_grid]]) {\n"
    "    uint r = (id.x * 0x9E3779B1u) ^ (id.y * 0x85EBCA77u + 0x1234567u);\n"
    "    r ^= r >> 15; r *= 0x2C1B3C6Du; r ^= r >> 12; r *= 0x297A2D39u; r ^= r >> 15;\n"
    "    float w = as_type<float>((r & 0x7FFFFFu) | ((64u + (r >> 23) % 128u) << 23));\n"      /* 2^-63 .. 2^64 */
    "    float z;\n"
    "    switch (id.y % 5u) {\n"
    "    case 0: z = as_type<float>(as_type<uint>(w) + (id.x & 15u) - 8u); break;\n"            /* w and its neighbours */
    "    case 1: z = w * (float(id.x & 0xFFFFu) / 32768.0 - 0.5); break;\n"
    "    case 2: z = ((id.x & 1u) ? -1.0 : 1.0) * w * exp2(-float(id.x % 60u)); break;\n"       /* about 0 */
    "    case 3: z = as_type<float>(as_type<uint>(-w * 0x1p-126) + (id.x & 15u) - 8u); break;\n"  /* the smallest quotient */
    "    default: z = as_type<float>((r * 0x9E3779B1u & 0x807FFFFFu) | ((64u + (id.x >> 3) % 128u) << 23)); break;\n"
    "    }\n"
    "    if (id.x % 97u == 0u) z = (id.x & 1u) ? 0.0 : -0.0;\n"
    "    if (id.x % 101u == 0u) w = (id.x & 2u) ? 0.0 : -w;\n"
    "    if (id.x % 103u == 0u) w = INFINITY;\n"
    "    if (id.x % 107u == 0u) z = (id.x & 1u) ? INFINITY : -INFINITY;\n"
    "    if (id.x % 109u == 0u) z = NAN;\n"
    "    float2 zw = float2(z, w);\n"
    "    bool a = plain_cut(zw), b = xl_clip_full(zw);\n"
    "    atomic_fetch_add_explicit(&out[0], 1u, memory_order_relaxed);\n"
    "    atomic_fetch_add_explicit(&out[2], a ? 1u : 0u, memory_order_relaxed);\n"
    "    if (a != b && atomic_fetch_add_explicit(&out[1], 1u, memory_order_relaxed) == 0u) {\n"
    "        atomic_store_explicit(&out[3], as_type<uint>(z), memory_order_relaxed);\n"
    "        atomic_store_explicit(&out[4], as_type<uint>(w), memory_order_relaxed);\n"
    "    }\n"
    "}\n";

static void test_clip_full_pairs(void)
{
    XlCombState cs = one_texture(0, 1);
    XlText t = { 0 };
    NSError *err = nil;
    id<MTLLibrary> lib;
    id<MTLComputePipelineState> ps;
    id<MTLBuffer> out = [gpu newBufferWithLength:32 options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLComputeCommandEncoder> e;
    const uint32_t *o = out.contents;
    if (!text_has(&cs, XL_VAR_CLIP_FULL, "xl_clip_full")) {
        EXPECT(!"the text has no xl_clip_full");
        return;
    }
    EXPECT(xl_emit_pixel_var(&t, &cs, 1, XL_VAR_CLIP_FULL));
    lib = build(&t, kClipPairs);
    xl_text_release(&t);
    ps = lib ? [gpu newComputePipelineStateWithFunction:[lib newFunctionWithName:@"t_clip"] error:&err] : nil;
    EXPECT(ps != nil);
    if (!ps)
        return;
    e = [cb computeCommandEncoder];
    [e setComputePipelineState:ps];
    [e setBuffer:out offset:0 atIndex:0];
    [e dispatchThreads:MTLSizeMake(8192, 8192, 1) threadsPerThreadgroup:MTLSizeMake(32, 8, 1)];
    [e endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    EXPECT(o[0] == 8192u * 8192u && o[2] > o[0] / 8 && o[2] < o[0] / 8 * 7);
    EXPECT(o[1] == 0);
    if (o[1])
        fprintf(stderr, "  %u of %u pairs differ, the first: %08X / %08X\n", o[1], o[0], o[3], o[4]);
}

/* The pictures of the clip-range texts. A range wider than the depth buffer is not the full one: the plain test lets a
 * depth beyond the far end pass (the depth is clamped), so such a draw keeps the divided test. */
static void test_clip_full(void)
{
    static uint32_t px[3][PIC * PIC], regs[0x2000 / 4];
    static const struct { float hi; uint32_t zmax; int full; } sets[] = {
        { 16777215.0f, 0xFFFFFF, 1 }, { 65535.0f, 0xFFFF, 1 }, { 16777215.0f, 0xFFFF, 0 } };
    XlCombState cs = one_texture(0, 1);
    int cut = 0, wide = 0;
    EXPECT(!text_has(&cs, XL_VAR_CLIP_FULL, "P.zrange") && !text_has(&cs, XL_VAR_CLIP_FULL, "xl_alpha_pass"));
    EXPECT(text_has(&cs, XL_VAR_CLIP_FULL, "discard_fragment"));
    EXPECT(!text_has(&cs, XL_VAR_CLIP_FULL | XL_VAR_DISCARD, "P.zrange.x") &&
           text_has(&cs, XL_VAR_CLIP_FULL | XL_VAR_DISCARD, "xl_alpha_pass"));
    for (unsigned s = 0; s < sizeof sets / sizeof sets[0]; s++)
        for (int alpha = 0; alpha < 2; alpha++)
            for (unsigned q = 0; q < sizeof kQuads / sizeof kQuads[0]; q++) {
                XlPixelParams pp;
                unsigned var;
                memset(regs, 0, sizeof regs);
                memcpy(&regs[0x398 / 4], &sets[s].hi, 4);
                regs[0x300 / 4] = (uint32_t)alpha;
                regs[0x33C / 4] = 0x204;
                var = xl_discard_var(regs, sets[s].zmax);
                EXPECT(var == ((sets[s].full ? XL_VAR_CLIP_FULL : 0) | (alpha || !sets[s].full ? XL_VAR_DISCARD : 0)));
                memset(&pp, 0, sizeof pp);
                pp.coord[0][0] = pp.coord[0][1] = 1;
                pp.test[0] = (float)xl_alpha_func(regs);
                pp.test[1] = 60;
                pp.test[2] = 1;
                pp.zrange[1] = sets[s].hi / (float)sets[s].zmax;
                EXPECT(picture(&cs, &pp, XL_VAR_PLAIN, &kQuads[q], (float)sets[s].zmax, px[0]));
                EXPECT(picture(&cs, &pp, var, &kQuads[q], (float)sets[s].zmax, px[1]));
                EXPECT(!memcmp(px[0], px[1], sizeof px[0]));
                EXPECT(picture(&cs, &pp, var & XL_VAR_DISCARD ? XL_VAR_CLIP_FULL | XL_VAR_DISCARD : 0, &kQuads[q],
                               (float)sets[s].zmax, px[2]));
                if (sets[s].full && !alpha)
                    cut += memcmp(px[0], px[2], sizeof px[0]) != 0;          /* the cull drops pixels here */
                if (!sets[s].full)
                    wide += memcmp(px[0], px[2], sizeof px[0]) != 0;         /* taken as the full range: another picture */
            }
    EXPECT(cut > 0);
    EXPECT(wide > 0);
}

/* MTL_DISCARD_BENCH=1: GPU time of 16 full-target layers drawn back to front, each covering the ones before (the best case
 * of hidden-surface removal: one layer's shading instead of 16), for what may switch that off in our pipeline: a discard,
 * a depth written by the shader, the alpha channel masked, blending, and the depth clip mode. */
static void bench_discard(void)
{
    enum { SIZE = 2048, LAYERS = 16, RUNS = 12 };
    static const struct { const char *name; unsigned var; MTLColorWriteMask mask; int blend; MTLDepthClipMode clip; } rows[] = {
        { "may discard (today)", XL_VAR_DISCARD, MTLColorWriteMaskAll, 0, MTLDepthClipModeClamp },
        { "no discard", 0, MTLColorWriteMaskAll, 0, MTLDepthClipModeClamp },
        { "no discard, clip mode clip", 0, MTLColorWriteMaskAll, 0, MTLDepthClipModeClip },
        { "no discard, W depth", XL_VAR_WDEPTH, MTLColorWriteMaskAll, 0, MTLDepthClipModeClamp },
        { "no discard, alpha masked", 0, MTLColorWriteMaskAll & ~MTLColorWriteMaskAlpha, 0, MTLDepthClipModeClamp },
        { "may discard, alpha masked", XL_VAR_DISCARD, MTLColorWriteMaskAll & ~MTLColorWriteMaskAlpha, 0, MTLDepthClipModeClamp },
        { "no discard, blended", 0, MTLColorWriteMaskAll, 1, MTLDepthClipModeClamp },
        { "may discard, blended", XL_VAR_DISCARD, MTLColorWriteMaskAll, 1, MTLDepthClipModeClamp } };
    static const uint32_t img[4] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu };
    id<MTLTexture> t2 = tex2d(2, 2, img), colour, depth;
    id<MTLSamplerState> smp;
    id<MTLDepthStencilState> ds;
    id<MTLBuffer> vb, kb = [gpu newBufferWithLength:192 * 16 options:MTLResourceStorageModeShared];
    MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
    MTLDepthStencilDescriptor *dsd = [MTLDepthStencilDescriptor new];
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                  width:SIZE height:SIZE mipmapped:NO];
    XlCombState cs;
    XlPixelParams pp;
    XlVertexParams vp;
    XlFixedParams fixed;
    Vtx v[LAYERS][4];
    td.usage = MTLTextureUsageRenderTarget;
    td.storageMode = MTLStorageModePrivate;
    colour = [gpu newTextureWithDescriptor:td];
    td.pixelFormat = MTLPixelFormatDepth32Float_Stencil8;
    depth = [gpu newTextureWithDescriptor:td];
    sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
    smp = [gpu newSamplerStateWithDescriptor:sd];
    dsd.depthCompareFunction = MTLCompareFunctionLessEqual;
    dsd.depthWriteEnabled = YES;
    ds = [gpu newDepthStencilStateWithDescriptor:dsd];
    memset(&cs, 0, sizeof cs);
    cs.w[XL_CS_STAGES] = 1 | 1 << 5 | 1 << 10 | 1 << 15;
    cs.w[XL_CS_CONTROL] = 1;
    cs.w[XL_CS_COLOR_IN(0)] = ICW(IN(R_T0, 0, 0), IN(R_T1, 0, 0), IN(R_T2, 0, 0), IN(R_T3, 0, 0));
    cs.w[XL_CS_COLOR_OUT(0)] = OCW(0, 0, R_R0);
    final_passes(&cs, R_R0);
    memset(&pp, 0, sizeof pp);
    pp.test[0] = 0x207;
    pp.zrange[2] = 1.0f / 0xFFFFFF;
    for (int t = 0; t < 4; t++)
        pp.coord[t][0] = pp.coord[t][1] = 1;
    memset(&vp, 0, sizeof vp);
    vp.target[0] = vp.target[1] = 2.0f / 4;
    vp.target[2] = 1.0f / 0xFFFFFF;
    vp.pix[0] = vp.pix[1] = 1;
    vp.pix[2] = vp.pix[3] = 0.5f;
    memset(&fixed, 0, sizeof fixed);
    for (int l = 0; l < LAYERS; l++) {
        strip(v[l], (float[]){ 0.5f, 0.5f, 0, 1 });
        for (int i = 0; i < 4; i++) {
            float z = 0.9f - 0.05f * (float)l;
            v[l][i].pos[2] = z * 0xFFFFFF;
            v[l][i].pos[3] = 1.0f / (z * 0xFFFFFF);              /* w falls as z does: the W depth has the same order */
            v[l][i].tc[0][0] = (float)(i & 1);
        }
    }
    vb = [gpu newBufferWithBytes:v length:sizeof v options:MTLResourceStorageModeShared];
    for (unsigned r = 0; r < sizeof rows / sizeof rows[0]; r++) {
        XlText vt = { 0 }, ft = { 0 };
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        id<MTLRenderPipelineState> ps;
        NSError *err = nil;
        double best = 1e9;
        EXPECT(xl_emit_vertex(&vt, NULL, 0) && xl_emit_pixel_var(&ft, &cs, 1, rows[r].var));
        d.vertexFunction = [build(&vt, NULL) newFunctionWithName:@"xl_vertex"];
        d.fragmentFunction = [build(&ft, NULL) newFunctionWithName:@"xl_pixel"];
        xl_text_release(&vt);
        xl_text_release(&ft);
        d.vertexDescriptor = vtx_layout();
        d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        d.colorAttachments[0].writeMask = rows[r].mask;
        if (rows[r].blend) {
            d.colorAttachments[0].blendingEnabled = YES;
            d.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
            d.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        }
        d.depthAttachmentPixelFormat = d.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
        ps = [gpu newRenderPipelineStateWithDescriptor:d error:&err];
        EXPECT(ps != nil);
        if (!ps)
            return;
        for (int run = 0; run < RUNS; run++) {
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            id<MTLRenderCommandEncoder> e;
            pass.colorAttachments[0].texture = colour;
            pass.colorAttachments[0].loadAction = MTLLoadActionClear;
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            pass.depthAttachment.texture = pass.stencilAttachment.texture = depth;
            pass.depthAttachment.loadAction = pass.stencilAttachment.loadAction = MTLLoadActionClear;
            pass.depthAttachment.storeAction = pass.stencilAttachment.storeAction = MTLStoreActionStore;
            pass.depthAttachment.clearDepth = 1.0;
            e = [cb renderCommandEncoderWithDescriptor:pass];
            [e setRenderPipelineState:ps];
            [e setDepthStencilState:ds];
            [e setDepthClipMode:rows[r].clip];
            vtx_bind(e, vb);
            [e setVertexBytes:&vp length:sizeof vp atIndex:16];
            [e setVertexBuffer:kb offset:0 atIndex:17];
            [e setVertexBytes:&fixed length:sizeof fixed atIndex:18];
            [e setFragmentBytes:&pp length:sizeof pp atIndex:0];
            for (NSUInteger t = 0; t < 4; t++) {
                [e setFragmentTexture:t2 atIndex:t];
                [e setFragmentSamplerState:smp atIndex:t];
            }
            for (int l = 0; l < LAYERS; l++)
                [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:(NSUInteger)(4 * l) vertexCount:4];
            [e endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            best = fmin(best, (cb.GPUEndTime - cb.GPUStartTime) * 1e3);
        }
        printf("discard bench: %-28s %6.2f ms\n", rows[r].name, best);
    }
}

int main(void)
{
    @autoreleasepool {
        test_golden_text();
        test_discard_var();
        test_border_var();
        test_prog_q_one();
        gpu = MTLCreateSystemDefaultDevice();
        if (!gpu) {
            printf("mtl_translate: no Metal device, GPU checks skipped (%d failures in the text checks)\n", failures);
            return failures ? 1 : 0;
        }
        queue = [gpu newCommandQueue];
        test_stage_queries();
        test_prog_basics();
        test_prog_ilu();
        test_prog_paired();
        test_place();
        test_combiners();
        test_render();
        test_bump_env();
        test_fixed_lighting();
        test_fixed_emission();
        test_fixed_texgen();
        test_fixed_equals_reference();
        test_projected_q();
        test_fog_unit();
        test_wdepth();
        test_cold_nonce();
        test_no_discard();
        test_last_stage_text();
        test_last_stage_clamp();
        test_no_border();
        test_q_one();
        test_clip_full_pairs();
        test_clip_full();
        if (getenv("MTL_DISCARD_BENCH"))
            bench_discard();
    }
    printf("mtl_translate: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
