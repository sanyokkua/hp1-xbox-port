// SPDX-License-Identifier: MIT
/*
 * Unit tests for the pure parts of the pushbuffer executor: vertex-program
 * decode and opcodes (nv2a_vsh.c), the culling slice and its bound, attribute
 * formats, SET_VERTEX_DATA* methods, near-plane clipping (nv2a_vtx.c).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/nv2a_vsh.h"
#include "kernel/nv2a_vtx.h"

static int g_fail, g_checks;

#define CHECK(cond)                                                             \
    do {                                                                        \
        g_checks++;                                                             \
        if (!(cond)) {                                                          \
            g_fail++;                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
        }                                                                       \
    } while (0)

static int near_eq(float a, float b, float tol)
{
    return fabsf(a - b) <= tol * (1.0f + fabsf(b));
}

/* ---- an instruction encoder (the inverse of the documented field table) ---- */

typedef struct {
    unsigned mux, temp, neg, swz;
} Src;

typedef struct {
    unsigned ilu, mac, cindex, input;
    Src a, b, c;
    unsigned mac_mask, dest, ilu_mask, out_mask, out_file, out_addr, out_ilu, rel, final;
} Ins;

#define SWZ(x, y, z, w) ((x) << 6 | (y) << 4 | (z) << 2 | (w))
#define XYZW SWZ(0, 1, 2, 3)

static void enc(const Ins *i, uint32_t w[4])
{
    w[0] = 0;
    w[1] = i->ilu << 25 | i->mac << 21 | i->cindex << 13 | i->input << 9 | i->a.neg << 8 | i->a.swz;
    w[2] = i->a.temp << 28 | i->a.mux << 26 | i->b.neg << 25 | i->b.swz << 17 | i->b.temp << 13
         | i->b.mux << 11 | i->c.neg << 10 | i->c.swz << 2 | (i->c.temp >> 2);
    w[3] = (i->c.temp & 3) << 30 | i->c.mux << 28 | i->mac_mask << 24 | i->dest << 20
         | i->ilu_mask << 16 | i->out_mask << 12 | i->out_file << 11 | i->out_addr << 3
         | i->out_ilu << 2 | i->rel << 1 | i->final;
}

static uint32_t g_prog[NV2A_VSH_SLOTS][4];
static float g_c[NV2A_VSH_CONSTS][4];
static float g_in[16][4];

static void load(const Ins *ins, int n)
{
    int k;
    memset(g_prog, 0, sizeof g_prog);
    for (k = 0; k < n; k++)
        enc(&ins[k], g_prog[k]);
}

static void test_decode(void)
{
    Ins i = { 0 };
    Nv2aVshIns d;
    i.ilu = 5; i.mac = 9; i.cindex = 0xA7; i.input = 0xC;
    i.a = (Src){ 1, 0xB, 1, SWZ(3, 2, 1, 0) };
    i.b = (Src){ 2, 0x5, 0, SWZ(1, 1, 2, 3) };
    i.c = (Src){ 3, 0xE, 1, SWZ(0, 3, 0, 3) };
    i.mac_mask = 0xA; i.dest = 7; i.ilu_mask = 5; i.out_mask = 0xC; i.out_file = 1;
    i.out_addr = 0x93; i.out_ilu = 1; i.rel = 1; i.final = 1;
    load(&i, 1);
    nv2a_vsh_decode(g_prog[0], &d);
    CHECK(d.ilu == 5 && d.mac == 9 && d.cindex == 0xA7 && d.input == 0xC);
    CHECK(d.s[0].mux == 1 && d.s[0].temp == 0xB && d.s[0].neg == 1);
    CHECK(d.s[0].sw[0] == 3 && d.s[0].sw[1] == 2 && d.s[0].sw[2] == 1 && d.s[0].sw[3] == 0);
    CHECK(d.s[1].mux == 2 && d.s[1].temp == 5 && !d.s[1].neg && d.s[1].sw[0] == 1 && d.s[1].sw[3] == 3);
    CHECK(d.s[2].mux == 3 && d.s[2].temp == 0xE && d.s[2].neg && d.s[2].sw[1] == 3);
    CHECK(d.mac_mask == 0xA && d.dest == 7 && d.ilu_mask == 5 && d.out_mask == 0xC);
    CHECK(d.out_file && d.out_addr == 0x93 && d.out_ilu && d.rel && d.final);
}

/* One MAC op, A = v1, B = c0, result to output slot 3 (xyzw). */
static void run_mac(unsigned mac, const float a[4], const float b[4], float out[4])
{
    Ins i = { 0 };
    Nv2aVshResult r;
    i.mac = mac; i.cindex = 0; i.input = 1;
    i.a = (Src){ 2, 0, 0, XYZW };
    i.b = (Src){ 3, 0, 0, XYZW };
    i.out_mask = 0xF; i.out_file = 1; i.out_addr = 3; i.final = 1;
    load(&i, 1);
    memcpy(g_in[1], a, 16);
    memcpy(g_c[0], b, 16);
    nv2a_vsh_run((const uint32_t (*)[4])g_prog, 0, (const float (*)[4])g_in, g_c, &r);
    memcpy(out, r.d0, 16);
}

static void test_mac_ops(void)
{
    const float a[4] = { 1.5f, -2.0f, 3.0f, 0.5f }, b[4] = { 2.0f, 4.0f, -1.0f, 8.0f };
    float o[4];

    run_mac(1, a, b, o);                         /* MOV */
    CHECK(o[0] == 1.5f && o[1] == -2.0f && o[2] == 3.0f && o[3] == 0.5f);
    run_mac(2, a, b, o);                         /* MUL */
    CHECK(o[0] == 3.0f && o[1] == -8.0f && o[2] == -3.0f && o[3] == 4.0f);
    run_mac(5, a, b, o);                         /* DP3 = 3 - 8 - 3 */
    CHECK(o[0] == -8.0f && o[3] == -8.0f);
    run_mac(6, a, b, o);                         /* DPH = DP3 + b.w */
    CHECK(o[0] == 0.0f);
    run_mac(7, a, b, o);                         /* DP4 = DP3 + 4 */
    CHECK(o[1] == -4.0f);
    run_mac(8, a, b, o);                         /* DST */
    CHECK(o[0] == 1.0f && o[1] == -8.0f && o[2] == 3.0f && o[3] == 8.0f);
    run_mac(9, a, b, o);                         /* MIN */
    CHECK(o[0] == 1.5f && o[1] == -2.0f && o[2] == -1.0f && o[3] == 0.5f);
    run_mac(10, a, b, o);                        /* MAX */
    CHECK(o[0] == 2.0f && o[1] == 4.0f && o[2] == 3.0f && o[3] == 8.0f);
    run_mac(11, a, b, o);                        /* SLT */
    CHECK(o[0] == 1.0f && o[1] == 1.0f && o[2] == 0.0f && o[3] == 1.0f);
    run_mac(12, a, b, o);                        /* SGE */
    CHECK(o[0] == 0.0f && o[1] == 0.0f && o[2] == 1.0f && o[3] == 0.0f);
}

static void test_add_mad_swizzle_negate(void)
{
    Ins i = { 0 };
    Nv2aVshResult r;
    /* MAD o3 = v1.wzyx * c0 + (-c0) */
    i.mac = 4; i.input = 1; i.cindex = 0;
    i.a = (Src){ 2, 0, 0, SWZ(3, 2, 1, 0) };
    i.b = (Src){ 3, 0, 0, XYZW };
    i.c = (Src){ 3, 0, 1, XYZW };
    i.out_mask = 0xF; i.out_file = 1; i.out_addr = 3; i.final = 1;
    load(&i, 1);
    g_in[1][0] = 1; g_in[1][1] = 2; g_in[1][2] = 3; g_in[1][3] = 4;
    g_c[0][0] = 10; g_c[0][1] = 20; g_c[0][2] = 30; g_c[0][3] = 40;
    nv2a_vsh_run((const uint32_t (*)[4])g_prog, 0, (const float (*)[4])g_in, g_c, &r);
    CHECK(r.d0[0] == 30.0f && r.d0[1] == 40.0f && r.d0[2] == 30.0f && r.d0[3] == 0.0f);
    /* ADD o3.xz = v1 + c0 (mask: x and z only; y, w keep 0 and 1) */
    i.mac = 3; i.a = (Src){ 2, 0, 0, XYZW }; i.c = (Src){ 3, 0, 0, XYZW }; i.out_mask = 8 | 2;
    load(&i, 1);
    nv2a_vsh_run((const uint32_t (*)[4])g_prog, 0, (const float (*)[4])g_in, g_c, &r);
    CHECK(r.d0[0] == 11.0f && r.d0[1] == 0.0f && r.d0[2] == 33.0f && r.d0[3] == 1.0f);
}

static void test_arl_relative(void)
{
    Ins p[2] = { { 0 }, { 0 } };
    Nv2aVshResult r;
    /* ARL a0.x, v1.x ; MOV o3, c[a0 + 5] */
    p[0].mac = 13; p[0].input = 1; p[0].a = (Src){ 2, 0, 0, XYZW };
    p[1].mac = 1; p[1].cindex = 5; p[1].a = (Src){ 3, 0, 0, XYZW }; p[1].rel = 1;
    p[1].out_mask = 0xF; p[1].out_file = 1; p[1].out_addr = 3; p[1].final = 1;
    load(p, 2);
    g_in[1][0] = 2.9995f;                              /* floor(x + 0.001) = 3 */
    g_c[8][0] = 7; g_c[8][1] = 6; g_c[8][2] = 5; g_c[8][3] = 4;
    nv2a_vsh_run((const uint32_t (*)[4])g_prog, 0, (const float (*)[4])g_in, g_c, &r);
    CHECK(r.d0[0] == 7.0f && r.d0[3] == 4.0f);
}

static float run_ilu(unsigned ilu, float x, int comp)
{
    Ins i = { 0 };
    Nv2aVshResult r;
    i.ilu = ilu; i.input = 1; i.c = (Src){ 2, 0, 0, XYZW };
    i.out_mask = 0xF; i.out_file = 1; i.out_addr = 9; i.out_ilu = 1; i.final = 1;
    load(&i, 1);
    g_in[1][0] = x; g_in[1][1] = 0.5f; g_in[1][2] = 0; g_in[1][3] = 2.0f;
    nv2a_vsh_run((const uint32_t (*)[4])g_prog, 0, (const float (*)[4])g_in, g_c, &r);
    return r.t0[comp];
}

static void test_ilu_ops(void)
{
    CHECK(run_ilu(1, 3.0f, 3) == 2.0f);                        /* MOV takes C as is */
    CHECK(run_ilu(2, 4.0f, 0) == 0.25f && run_ilu(2, 4.0f, 3) == 0.25f);
    CHECK(run_ilu(2, 0.0f, 0) == NV2A_VSH_BIG);                /* RCP(0) */
    CHECK(run_ilu(3, 1e-30f, 1) == NV2A_VSH_BIG);              /* RCC clamps */
    CHECK(run_ilu(3, -1e30f, 1) == -NV2A_VSH_SMALL);
    CHECK(run_ilu(3, -2.0f, 1) == -0.5f);
    CHECK(run_ilu(4, -16.0f, 0) == 0.25f);                     /* RSQ of |x| */
    CHECK(run_ilu(4, 0.0f, 0) == NV2A_VSH_BIG);
    CHECK(run_ilu(5, 2.5f, 0) == 4.0f && run_ilu(5, 2.5f, 1) == 0.5f
          && near_eq(run_ilu(5, 2.5f, 2), 5.656854f, 1e-6f) && run_ilu(5, 2.5f, 3) == 1.0f);
    CHECK(run_ilu(6, 12.0f, 0) == 3.0f && run_ilu(6, 12.0f, 1) == 1.5f
          && near_eq(run_ilu(6, 12.0f, 2), 3.5849625f, 1e-6f));
    CHECK(run_ilu(6, 0.0f, 0) == -NV2A_VSH_BIG && run_ilu(6, 0.0f, 1) == 1.0f);
    /* LIT (x 3, y 0.5, w 2): (1, 3, 0.5^2, 1) */
    CHECK(run_ilu(7, 3.0f, 0) == 1.0f && run_ilu(7, 3.0f, 1) == 3.0f
          && near_eq(run_ilu(7, 3.0f, 2), 0.25f, 1e-6f) && run_ilu(7, 3.0f, 3) == 1.0f);
    CHECK(run_ilu(7, -1.0f, 2) == 0.0f);
}

static void test_paired_and_const_write(void)
{
    Ins p[3] = { { 0 }, { 0 }, { 0 } };
    Nv2aVshResult r;
    int cw;
    /* MOV R5, v1 + RCP R1, v1.x (paired: the ILU goes to R1); MOV o3, R1; MOV o9, R5 */
    p[0].mac = 1; p[0].ilu = 2; p[0].input = 1; p[0].a = (Src){ 2, 0, 0, XYZW };
    p[0].c = (Src){ 2, 0, 0, XYZW }; p[0].mac_mask = 0xF; p[0].dest = 5; p[0].ilu_mask = 0xF;
    p[1].mac = 1; p[1].a = (Src){ 1, 1, 0, XYZW }; p[1].out_mask = 0xF; p[1].out_file = 1; p[1].out_addr = 3;
    p[2].mac = 1; p[2].a = (Src){ 1, 5, 0, XYZW }; p[2].out_mask = 0xF; p[2].out_file = 1; p[2].out_addr = 9;
    p[2].final = 1;
    load(p, 3);
    g_in[1][0] = 8; g_in[1][1] = 1; g_in[1][2] = 2; g_in[1][3] = 3;
    cw = nv2a_vsh_run((const uint32_t (*)[4])g_prog, 0, (const float (*)[4])g_in, g_c, &r);
    CHECK(!cw && r.d0[0] == 0.125f && r.d0[3] == 0.125f && r.t0[0] == 8.0f && r.t0[3] == 3.0f);
    /* a constant write: MOV c[10].x, v1 */
    p[0] = (Ins){ 0 };
    p[0].mac = 1; p[0].input = 1; p[0].a = (Src){ 2, 0, 0, XYZW }; p[0].out_mask = 8; p[0].out_addr = 10;
    p[0].final = 1;
    load(p, 1);
    cw = nv2a_vsh_run((const uint32_t (*)[4])g_prog, 0, (const float (*)[4])g_in, g_c, &r);
    CHECK(cw && g_c[10][0] == 8.0f);
    CHECK(!r.usable);                                  /* oPos never written: w = 0 */
}

/* ---- the XDK shape and the culling slice ---- */

static int xdk_program(Ins *p, unsigned recip)
{
    int n = 0, k;
    const unsigned rows[4] = { 96, 97, 98, 99 };
    for (k = 0; k < 4; k++) {                          /* DP4 oPos.<k>, v0, c[96 + k] */
        p[n] = (Ins){ 0 };
        p[n].mac = 7; p[n].input = 0; p[n].cindex = rows[k];
        p[n].a = (Src){ 2, 0, 0, XYZW }; p[n].b = (Src){ 3, 0, 0, XYZW };
        p[n].out_mask = 8 >> k; p[n].out_file = 1; p[n].out_addr = 0;
        n++;
    }
    p[n] = (Ins){ 0 };                                 /* RCC R1.x, R12.w */
    p[n].ilu = recip; p[n].c = (Src){ 1, 12, 0, SWZ(3, 3, 3, 3) }; p[n].ilu_mask = 8; p[n].dest = 1;
    n++;
    p[n] = (Ins){ 0 };                                 /* MUL oPos.xyz, R12, c[58] */
    p[n].mac = 2; p[n].cindex = 58; p[n].a = (Src){ 1, 12, 0, XYZW }; p[n].b = (Src){ 3, 0, 0, XYZW };
    p[n].out_mask = 0xE; p[n].out_file = 1;
    n++;
    p[n] = (Ins){ 0 };                                 /* MAD oPos.xyz, R12, R1.x, c[59] */
    p[n].mac = 4; p[n].cindex = 59; p[n].a = (Src){ 1, 12, 0, XYZW }; p[n].b = (Src){ 1, 1, 0, 0 };
    p[n].c = (Src){ 3, 0, 0, XYZW }; p[n].out_mask = 0xE; p[n].out_file = 1; p[n].final = 1;
    n++;
    return n;
}

/* The fast form reads c[] directly: a constant index past the 192-entry file (an 8-bit field) must leave the
 * slice on the checked evaluator, not read past the array (audit 2026-12-20). */
static void test_slice_fast_form_constant_range(void)
{
    static const int which[] = { 0, 3, 5, 6 };   /* DP4 x row, DP4 w row, MUL scale, MAD offset */
    Ins p[16];
    Nv2aVshSlice sl;
    unsigned k;
    for (k = 0; k < sizeof which / sizeof which[0]; k++) {
        int n = xdk_program(p, 3);
        p[which[k]].cindex = 200;
        load(p, n);
        nv2a_vsh_slice((const uint32_t (*)[4])g_prog, 0, &sl);
        CHECK(!sl.fast);
    }
}

static float frand(float lo, float hi)
{
    return lo + (hi - lo) * (float)rand() / (float)RAND_MAX;
}

static void set_camera(void)
{
    int r, c;
    memset(g_c, 0, sizeof g_c);
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            g_c[96 + r][c] = frand(-1.0f, 1.0f);
    g_c[99][3] = frand(5.0f, 20.0f);                   /* w mostly positive near the origin */
    g_c[58][0] = 320.0f; g_c[58][1] = -240.0f; g_c[58][2] = 1.0f;
    g_c[59][0] = 320.0f; g_c[59][1] = 240.0f;
}

static void test_slice_xdk(void)
{
    Ins p[16];
    Nv2aVshSlice sl, gen;
    int n = xdk_program(p, 3), t, k, same = 1, bounded = 1, compared = 0;

    load(p, n);
    nv2a_vsh_slice((const uint32_t (*)[4])g_prog, 0, &sl);
    CHECK(sl.eligible && sl.n == 6 && sl.fast && sl.fast_rcc && sl.den == 3);
    CHECK(sl.c_x == 96 && sl.c_y == 97 && sl.c_w == 99 && sl.c_scale == 58 && sl.c_off == 59);
    gen = sl;
    gen.fast = 0;

    srand(1);
    for (t = 0; t < 300; t++) {
        float lo[3], hi[3], mnx = INFINITY, mxx = -INFINITY, mny = INFINITY, mxy = -INFINITY;
        int ok = 1;
        set_camera();
        for (k = 0; k < 3; k++) {
            lo[k] = frand(-3, 3);
            hi[k] = lo[k] + frand(0, 3);
        }
        for (k = 0; k < 8 && ok; k++) {
            float c[3] = { k & 1 ? hi[0] : lo[0], k & 2 ? hi[1] : lo[1], k & 4 ? hi[2] : lo[2] };
            float x1, y1, d1, x2, y2, d2;
            int a = nv2a_vsh_slice_eval(&sl, (const float (*)[4])g_c, c, &x1, &y1, &d1);
            int b = nv2a_vsh_slice_eval(&gen, (const float (*)[4])g_c, c, &x2, &y2, &d2);
            if (a != b || (a && (x1 != x2 || y1 != y2 || d1 != d2)))
                same = 0;
            if (!a) { ok = 0; break; }
            if (x1 < mnx) mnx = x1;
            if (x1 > mxx) mxx = x1;
            if (y1 < mny) mny = y1;
            if (y1 > mxy) mxy = y1;
        }
        if (!ok)
            continue;
        compared++;
        /* every vertex inside the box, through the full interpreter, lands in the corner box */
        for (k = 0; k < 200; k++) {
            Nv2aVshResult r;
            float in[16][4] = { { 0 } };
            float tol;
            in[0][0] = frand(lo[0], hi[0]); in[0][1] = frand(lo[1], hi[1]);
            in[0][2] = frand(lo[2], hi[2]); in[0][3] = 1.0f;
            load(p, n);
            nv2a_vsh_run((const uint32_t (*)[4])g_prog, 0, (const float (*)[4])in, g_c, &r);
            tol = 1e-3f * (fabsf(mnx) + fabsf(mxx) + fabsf(mny) + fabsf(mxy) + 1.0f);
            if (!r.usable || r.pos[0] < mnx - tol || r.pos[0] > mxx + tol
                || r.pos[1] < mny - tol || r.pos[1] > mxy + tol)
                bounded = 0;
        }
    }
    CHECK(same);
    CHECK(bounded);
    CHECK(compared > 100);
}

static void test_slice_rejects(void)
{
    Ins p[16];
    Nv2aVshSlice sl;
    int n;

    /* constant write anywhere: not eligible */
    n = xdk_program(p, 2);
    p[n] = p[n - 1];
    p[n - 1].final = 0;
    p[n] = (Ins){ 0 };
    p[n].mac = 1; p[n].a = (Src){ 2, 0, 0, XYZW }; p[n].out_mask = 8; p[n].out_addr = 3; p[n].final = 1;
    load(p, n + 1);
    nv2a_vsh_slice((const uint32_t (*)[4])g_prog, 0, &sl);
    CHECK(!sl.eligible && !strcmp(sl.why, "writes constants"));

    /* no FINAL */
    n = xdk_program(p, 2);
    p[n - 1].final = 0;
    load(p, n);
    nv2a_vsh_slice((const uint32_t (*)[4])g_prog, 0, &sl);
    CHECK(!sl.eligible && !strcmp(sl.why, "no FINAL"));

    /* oPos.x = v0.x * v0.y (quadratic): not eligible */
    n = xdk_program(p, 2);
    p[0].mac = 2; p[0].b = (Src){ 2, 0, 0, SWZ(1, 1, 1, 1) };
    load(p, n);
    nv2a_vsh_slice((const uint32_t (*)[4])g_prog, 0, &sl);
    CHECK(!sl.eligible && !strcmp(sl.why, "oPos type"));

    /* oPos.y from another input (skinning weights): not eligible */
    n = xdk_program(p, 2);
    p[1].input = 4;
    load(p, n);
    nv2a_vsh_slice((const uint32_t (*)[4])g_prog, 0, &sl);
    CHECK(!sl.eligible);

    /* a0 from an input indexes the matrix: not eligible */
    {
        Ins q[16];
        int m = xdk_program(q + 1, 2) + 1;
        q[0] = (Ins){ 0 };
        q[0].mac = 13; q[0].input = 3; q[0].a = (Src){ 2, 0, 0, XYZW };
        q[1].rel = 1;
        load(q, m);
        nv2a_vsh_slice((const uint32_t (*)[4])g_prog, 0, &sl);
        CHECK(!sl.eligible);
    }

    /* dead code (an unrelated DP4 to a temp) is not in the slice; RCP form still fast */
    n = xdk_program(p, 2);
    memmove(&p[1], &p[0], n * sizeof p[0]);
    p[0] = (Ins){ 0 };
    p[0].mac = 7; p[0].input = 2; p[0].a = (Src){ 2, 0, 0, XYZW }; p[0].b = (Src){ 3, 0, 0, XYZW };
    p[0].mac_mask = 0xF; p[0].dest = 4;
    load(p, n + 1);
    nv2a_vsh_slice((const uint32_t (*)[4])g_prog, 0, &sl);
    CHECK(sl.eligible && sl.n == 6 && sl.fast && !sl.fast_rcc);
}

static void test_slice_behind(void)
{
    Ins p[16];
    Nv2aVshSlice sl;
    float x, y, d;
    int n = xdk_program(p, 3);

    load(p, n);
    nv2a_vsh_slice((const uint32_t (*)[4])g_prog, 0, &sl);
    memset(g_c, 0, sizeof g_c);
    g_c[96][0] = g_c[97][1] = 1;
    g_c[99][2] = 1;                                    /* w = z */
    g_c[58][0] = g_c[58][1] = 1;
    {
        float f[3] = { 1, 1, 2 }, b[3] = { 1, 1, -2 }, z[3] = { 1, 1, 0 };
        CHECK(nv2a_vsh_slice_eval(&sl, (const float (*)[4])g_c, f, &x, &y, &d) && x == 0.5f && d == 2.0f);
        CHECK(!nv2a_vsh_slice_eval(&sl, (const float (*)[4])g_c, b, &x, &y, &d));
        CHECK(!nv2a_vsh_slice_eval(&sl, (const float (*)[4])g_c, z, &x, &y, &d));
    }
}

/* ---- attribute formats and current values ---- */

static void test_attr_decode(void)
{
    float o[4];
    uint8_t col[4] = { 0x00, 0x80, 0xFF, 0x40 };        /* B G R A */
    int16_t s[3] = { -32768, 32767, 0 };
    uint32_t cmp;

    CHECK(nv2a_attr_decode(0, 4, col, o) && o[0] == 1.0f && o[1] == 128 / 255.0f && o[2] == 0.0f
          && o[3] == 64 / 255.0f);
    CHECK(nv2a_attr_decode(4, 2, col, o) && o[0] == 0.0f && o[1] == 128 / 255.0f && o[2] == 0.0f
          && o[3] == 1.0f);
    CHECK(nv2a_attr_decode(1, 3, (const uint8_t *)s, o) && o[0] == -1.0f && o[1] == 1.0f && o[2] == 0.0f);
    CHECK(nv2a_attr_decode(5, 2, (const uint8_t *)s, o) && o[0] == -32768.0f && o[1] == 32767.0f
          && o[2] == 0.0f && o[3] == 1.0f);
    /* CMP: x = -1023 (11 bits), y = +1023, z = -511 (10 bits) */
    cmp = (0x401u) | (0x3FFu << 11) | (0x201u << 22);
    CHECK(nv2a_attr_decode(6, 3, (const uint8_t *)&cmp, o) && o[0] == -1.0f && o[1] == 1.0f && o[2] == -1.0f
          && o[3] == 1.0f);
    CHECK(!nv2a_attr_decode(3, 3, col, o) && o[3] == 1.0f);
    CHECK(nv2a_attr_inline_bytes(0, 4) == 4 && nv2a_attr_inline_bytes(2, 3) == 12
          && nv2a_attr_inline_bytes(4, 4) == 4 && nv2a_attr_inline_bytes(1, 3) == 6
          && nv2a_attr_inline_bytes(5, 2) == 4 && nv2a_attr_inline_bytes(6, 3) == 4);
}

static void test_vertex_data(void)
{
    float cur[16][4];
    float half = 0.5f;
    uint32_t h;

    memset(cur, 0, sizeof cur);
    memcpy(&h, &half, 4);
    CHECK(nv2a_vertex_data(0x1880 + 9 * 8 + 4, h, cur) && cur[9][1] == 0.5f && cur[9][3] == 1.0f);
    CHECK(nv2a_vertex_data(0x1900 + 2 * 4, 0xFFFE0003u, cur) && cur[2][0] == 3.0f && cur[2][1] == -2.0f
          && cur[2][2] == 0.0f && cur[2][3] == 1.0f);
    CHECK(nv2a_vertex_data(0x1940 + 3 * 4, 0x80FF0040u, cur) && cur[3][0] == 64 / 255.0f
          && cur[3][1] == 0.0f && cur[3][2] == 1.0f && cur[3][3] == 128 / 255.0f);
    cur[4][0] = cur[4][1] = 9;
    CHECK(nv2a_vertex_data(0x1980 + 4 * 8 + 4, 0x0005FFFFu, cur) && cur[4][2] == -1.0f && cur[4][3] == 5.0f
          && cur[4][0] == 9.0f);
    CHECK(nv2a_vertex_data(0x1A00 + 15 * 16 + 12, h, cur) && cur[15][3] == 0.5f);
    CHECK(!nv2a_vertex_data(0x1B00, h, cur) && !nv2a_vertex_data(0x187C, h, cur));
}

/* ---- culling maths ---- */

static void test_box(void)
{
    float lo[3], hi[3];
    float f3[3][3] = { { 1, 5, -2 }, { -4, 2, 7 }, { 0, 9, 0 } };
    float f4[2][4] = { { 1, 2, 3, 1 }, { 4, 5, 6, 0.5f } };
    float f2[2][2] = { { 1, 2 }, { -1, 3 } };
    int16_t s1[2][3] = { { -32768, 0, 100 }, { 16384, -5, 0 } };

    CHECK(nv2a_attr_box(2, 3, 12, (const uint8_t *)f3, 3, lo, hi) && lo[0] == -4 && hi[0] == 1
          && lo[1] == 2 && hi[1] == 9 && lo[2] == -2 && hi[2] == 7);
    CHECK(!nv2a_attr_box(2, 4, 16, (const uint8_t *)f4, 2, lo, hi));     /* w != 1 */
    CHECK(nv2a_attr_box(2, 4, 16, (const uint8_t *)f4, 1, lo, hi));
    CHECK(nv2a_attr_box(2, 2, 8, (const uint8_t *)f2, 2, lo, hi) && lo[2] == 0 && hi[2] == 0 && hi[1] == 3);
    f3[1][1] = NAN;
    CHECK(!nv2a_attr_box(2, 3, 12, (const uint8_t *)f3, 3, lo, hi));
    f3[1][1] = INFINITY;
    CHECK(!nv2a_attr_box(2, 3, 12, (const uint8_t *)f3, 3, lo, hi));
    CHECK(nv2a_attr_box(1, 3, 6, (const uint8_t *)s1, 2, lo, hi) && lo[0] == -1.0f
          && hi[0] == 16384 / 32767.0f && lo[1] == -5 / 32767.0f);
    CHECK(nv2a_attr_box(5, 3, 6, (const uint8_t *)s1, 2, lo, hi) && lo[0] == -32768.0f && hi[2] == 100.0f);
    CHECK(!nv2a_attr_box(1, 4, 8, (const uint8_t *)s1, 1, lo, hi));
    CHECK(!nv2a_attr_box(4, 3, 4, (const uint8_t *)s1, 1, lo, hi));
}

static void test_offscreen(void)
{
    /* clip 100..740 x 50..530 */
    CHECK(!nv2a_box_offscreen(0, 98, 60, 70, 100, 50, 640, 480));         /* within the margin */
    CHECK(nv2a_box_offscreen(0, 97.9f, 60, 70, 100, 50, 640, 480));
    CHECK(nv2a_box_offscreen(742.1f, 800, 60, 70, 100, 50, 640, 480));
    CHECK(!nv2a_box_offscreen(742, 800, 60, 70, 100, 50, 640, 480));
    CHECK(nv2a_box_offscreen(200, 300, 0, 47.9f, 100, 50, 640, 480));
    CHECK(nv2a_box_offscreen(200, 300, 532.5f, 900, 100, 50, 640, 480));
    CHECK(!nv2a_box_offscreen(-1000, 1000, -1000, 1000, 100, 50, 640, 480));
}

/* The fixed-function corner bound holds for every point of the box, so a
 * culled box never hides a visible vertex. */
static void test_ff_bound(void)
{
    int t, k, bounded = 1, culled_visible = 0, tested = 0;
    float off[4] = { 320, 240, 0, 0 };

    srand(7);
    for (t = 0; t < 2000; t++) {
        float m[16], lo[3], hi[3], mnx = INFINITY, mxx = -INFINITY, mny = INFINITY, mxy = -INFINITY;
        int ok = 1, cull;
        for (k = 0; k < 16; k++)
            m[k] = frand(-200, 200);
        m[15] = frand(2, 40);
        for (k = 0; k < 3; k++) {
            lo[k] = frand(-5, 5);
            hi[k] = lo[k] + frand(0, 4);
        }
        for (k = 0; k < 8 && ok; k++) {
            float c[3] = { k & 1 ? hi[0] : lo[0], k & 2 ? hi[1] : lo[1], k & 4 ? hi[2] : lo[2] }, x, y;
            if (!nv2a_ff_screen(m, off, 2.0f, 2.0f, c, &x, &y)) { ok = 0; break; }
            if (x < mnx) mnx = x;
            if (x > mxx) mxx = x;
            if (y < mny) mny = y;
            if (y > mxy) mxy = y;
        }
        if (!ok)
            continue;
        tested++;
        cull = nv2a_box_offscreen(mnx, mxx, mny, mxy, 0, 0, 1280, 960);
        for (k = 0; k < 100; k++) {
            float p[3] = { frand(lo[0], hi[0]), frand(lo[1], hi[1]), frand(lo[2], hi[2]) }, x, y;
            float tol = 1e-4f * (fabsf(mnx) + fabsf(mxx) + fabsf(mny) + fabsf(mxy) + 1.0f);
            if (!nv2a_ff_screen(m, off, 2.0f, 2.0f, p, &x, &y)
                || x < mnx - tol || x > mxx + tol || y < mny - tol || y > mxy + tol)
                bounded = 0;
            else if (cull && x >= 0 && x <= 1280 && y >= 0 && y <= 960)
                culled_visible = 1;
        }
    }
    CHECK(tested > 500);
    CHECK(bounded);
    CHECK(!culled_visible);
    {
        float m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0 }, x, y;
        float behind[3] = { 1, 1, -1 }, zero[3] = { 1, 1, 0 };
        CHECK(!nv2a_ff_screen(m, off, 1, 1, behind, &x, &y));            /* w = z */
        CHECK(!nv2a_ff_screen(m, off, 1, 1, zero, &x, &y));
    }
}

/* ---- near-plane clip ---- */

static Nv2aVertex vtx(float x, float y, float w, uint32_t argb)
{
    Nv2aVertex v;
    v.x = x; v.y = y; v.z = 0.5f; v.rhw = 1.0f / w; v.diffuse = argb; v.u = x; v.v = y;
    return v;
}

static void test_clip(void)
{
    Nv2aVertex in[3], out[4];
    int n, k;

    in[0] = vtx(0, 0, 1, 0xFF000000u); in[1] = vtx(10, 0, 2, 0xFFFFFFFFu); in[2] = vtx(0, 10, 3, 0);
    CHECK(nv2a_clip_near(in, out) == 3 && !memcmp(out, in, sizeof in));
    in[1].rhw = -1.0f;                                  /* one behind: a quad */
    n = nv2a_clip_near(in, out);
    CHECK(n == 4);
    for (k = 0; k < n; k++)
        CHECK(out[k].rhw > 0 && 1.0f / out[k].rhw >= NV2A_NEAR_W * 0.999f);
    in[2].rhw = -2.0f;                                  /* two behind: a triangle */
    CHECK(nv2a_clip_near(in, out) == 3 && out[0].x == 0.0f && out[1].rhw == 1.0f / NV2A_NEAR_W);
    in[0].rhw = -3.0f;
    CHECK(nv2a_clip_near(in, out) == 0);
    /* the cut point: edge from w 1 at (0,0) to w -1 at (10,0) (x*w = -10): w = near at t ~ 0.5 */
    in[0] = vtx(0, 0, 1, 0xFF000000u); in[1] = vtx(-10, 0, -1, 0xFFFFFFFFu); in[2] = vtx(0, 10, 1, 0xFF000000u);
    n = nv2a_clip_near(in, out);
    CHECK(n == 4);
    CHECK(near_eq(out[1].x * NV2A_NEAR_W, 5.0f * (1 - NV2A_NEAR_W) * 2 / 2, 1e-3f));
    CHECK(((out[1].diffuse >> 16) & 0xFF) == 0x80 || ((out[1].diffuse >> 16) & 0xFF) == 0x7F);
}

static void test_viewport_ctx_slots(void)
{
    CHECK(nv2a_xfctx_viewport_slot(0x0AF0) == 58);
    CHECK(nv2a_xfctx_viewport_slot(0x0AFC) == 58);
    CHECK(nv2a_xfctx_viewport_slot(0x0A20) == 59);
    CHECK(nv2a_xfctx_viewport_slot(0x0A2C) == 59);
    CHECK(nv2a_xfctx_viewport_slot(0x0A1C) == -1);
    CHECK(nv2a_xfctx_viewport_slot(0x0A30) == -1);
    CHECK(nv2a_xfctx_viewport_slot(0x0B00) == -1);
}

static void test_clear_value_format(void)
{
    CHECK(nv2a_clear_argb(3, 0xFFFF) == 0xFFFFFFFFu);
    CHECK(nv2a_clear_argb(3, 0xF800) == 0xFFFF0000u);
    CHECK(nv2a_clear_argb(3, 0x07E0) == 0xFF00FF00u);
    CHECK(nv2a_clear_argb(3, 0x001F) == 0xFF0000FFu);
    CHECK(nv2a_clear_argb(3, 0x0000) == 0xFF000000u);
    CHECK(nv2a_clear_argb(1, 0x7FFF) == 0xFFFFFFFFu);
    CHECK(nv2a_clear_argb(2, 0x7C00) == 0xFFFF0000u);
    CHECK(nv2a_clear_argb(8, 0x80123456u) == 0x80123456u);
    CHECK(nv2a_clear_argb(4, 0x00123456u) == 0x00123456u);
}

int main(void)
{
    test_clear_value_format();
    test_decode();
    test_mac_ops();
    test_add_mad_swizzle_negate();
    test_arl_relative();
    test_ilu_ops();
    test_paired_and_const_write();
    test_slice_xdk();
    test_slice_fast_form_constant_range();
    test_slice_rejects();
    test_slice_behind();
    test_attr_decode();
    test_vertex_data();
    test_box();
    test_offscreen();
    test_ff_bound();
    test_clip();
    test_viewport_ctx_slots();
    printf("test_nv2a_exec: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
