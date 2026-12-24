/*
 * mtl_translate.c -- NV2A shader state to MSL (see mtl_translate.h).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * Layout of the generated text:
 *   common part   structs shared with the renderer (params, varyings) and small helpers;
 *   vertex side   xl_screen_* (the three position paths), xl_snap / xl_place (sub-pixel
 *                 snap and clip space), xl_program (the vertex program, straight-line code,
 *                 one block per instruction) and the entry point xl_vertex;
 *   pixel side    xl_combine (general stages then the final combiner, one block per stage),
 *                 xl_alpha_pass (XL_VAR_DISCARD), and the entry point xl_pixel that evaluates the texture
 *                 stages and applies clip-range cull and alpha test.
 * The tests call the helpers directly from compute kernels, so their names are part of the
 * contract with engine/tests/test_mtl_translate.m.
 */
#include "mtl_translate.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ======================================================================
 * Text
 * ====================================================================== */

static void add(XlText *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void add(XlText *t, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (t->oom)
        return;
    for (;;) {
        size_t room = t->cap - t->len;
        va_start(ap, fmt);
        n = vsnprintf(t->buf ? t->buf + t->len : NULL, t->buf ? room : 0, fmt, ap);
        va_end(ap);
        if (n < 0) {
            t->oom = 1;
            return;
        }
        if (t->buf && (size_t)n < room) {
            t->len += (size_t)n;
            return;
        }
        {
            size_t want = t->cap ? t->cap * 2 : 16384;
            char *grown;
            while (want < t->len + (size_t)n + 1)
                want *= 2;
            grown = realloc(t->buf, want);
            if (!grown) {
                t->oom = 1;
                return;
            }
            t->buf = grown;
            t->cap = want;
        }
    }
}

void xl_text_release(XlText *t)
{
    free(t->buf);
    memset(t, 0, sizeof *t);
}

/* ======================================================================
 * Register capture and stage queries
 * ====================================================================== */

void xl_comb_capture(const uint32_t *regs, XlCombState *out)
{
    out->w[XL_CS_STAGES] = regs[0x1E70 / 4];
    out->w[XL_CS_STAGE_INPUT] = regs[0x1E78 / 4];
    out->w[XL_CS_CONTROL] = regs[0x1E60 / 4];
    out->w[XL_CS_FINAL0] = regs[0x0288 / 4];
    out->w[XL_CS_FINAL1] = regs[0x028C / 4];
    for (int s = 0; s < 8; s++) {
        uint32_t *g = &out->w[XL_CS_COLOR_IN(s)];
        g[0] = regs[0x0AC0 / 4 + s];
        g[1] = regs[0x0260 / 4 + s];
        g[2] = regs[0x1E40 / 4 + s];
        g[3] = regs[0x0AA0 / 4 + s];
    }
}

unsigned xl_stage_mode(const XlCombState *cs, int t)
{
    return (cs->w[XL_CS_STAGES] >> (5 * t)) & 0x1F;
}

/* Modes sampled as a plain 2D texture at the stage's own coordinates (BRDF and dot-product
 * modes are not emulated and fall back to this; so does a bump-environment mode on stage 0,
 * which has no earlier stage to read). */
static int plain_2d_mode(unsigned m)
{
    return (m >= 6 && m <= 14) || m == 17 || m == 18;
}

int xl_stage_bump(const XlCombState *cs, int t)
{
    unsigned m = xl_stage_mode(cs, t);
    return t > 0 && t < 4 && (m == 6 || m == 7);
}

int xl_uses_bump(const XlCombState *cs)
{
    for (int t = 1; t < 4; t++)
        if (xl_stage_bump(cs, t))
            return 1;
    return 0;
}

static int dependent_source(const XlCombState *cs, int t);

/* SET_TEXTURE_SET_BUMP_ENV_MAT (0x1B28 + 0x40 t; its four words are m00, m01, m11, m10, the NV2A order),
 * _SCALE (0x1B38), _OFFSET (0x1B3C). signed_read[t]: the channels of stage t's texture the renderer decoded as
 * signed (SET_TEXTURE_FILTER >> 28 where it converted, else 0): the bump stage reads the source's blue and green as
 * two's complement, and its red (luminance) as unsigned, whatever the texture's own signedness. */
void xl_bump_fill(const uint32_t *regs, const XlCombState *cs, const unsigned signed_read[4], XlBumpParams *out)
{
    memset(out, 0, sizeof *out);
    for (int t = 1; t < 4; t++) {
        const uint32_t *st = &regs[(0x1B28u + 0x40u * (uint32_t)t) / 4];
        unsigned sg;
        if (!xl_stage_bump(cs, t))
            continue;
        memcpy(&out->mat[t][0], &st[0], sizeof(float));      /* m00 */
        memcpy(&out->mat[t][1], &st[1], sizeof(float));      /* m01 */
        memcpy(&out->mat[t][3], &st[2], sizeof(float));      /* m11 */
        memcpy(&out->mat[t][2], &st[3], sizeof(float));      /* m10 */
        memcpy(&out->lum[t][0], &st[4], sizeof(float));
        memcpy(&out->lum[t][1], &st[5], sizeof(float));
        sg = signed_read[dependent_source(cs, t)];
        out->conv[t][0] = (sg & 8u) ? 0.0f : 1.0f;            /* blue read unsigned: reinterpret */
        out->conv[t][1] = (sg & 4u) ? 0.0f : 1.0f;            /* green */
        out->conv[t][2] = (sg & 2u) ? 1.0f : 0.0f;            /* red decoded signed: back to unsigned */
    }
}

int xl_stage_kind(const XlCombState *cs, int t)
{
    unsigned m = xl_stage_mode(cs, t);
    if (m == 3)
        return XL_SAMPLE_CUBE;
    if (m == 1 || m == 2 || plain_2d_mode(m))
        return XL_SAMPLE_2D;
    if ((m == 15 || m == 16) && t > 0)
        return XL_SAMPLE_2D;
    return XL_SAMPLE_NONE;
}

int xl_stage_read(const XlCombState *cs, int t)
{
    uint32_t want = 8u + (uint32_t)t;
    unsigned stages = cs->w[XL_CS_CONTROL] & 0xF;
    if (stages > 8)
        stages = 8;
    for (unsigned s = 0; s < stages; s++)
        for (int b = 0; b < 4; b++) {
            if (((cs->w[XL_CS_COLOR_IN(s)] >> (8 * b)) & 0xF) == want)
                return 1;
            if (((cs->w[XL_CS_ALPHA_IN(s)] >> (8 * b)) & 0xF) == want)
                return 1;
        }
    for (int b = 0; b < 4; b++)
        if (((cs->w[XL_CS_FINAL0] >> (8 * b)) & 0xF) == want)
            return 1;
    for (int b = 1; b < 4; b++)
        if (((cs->w[XL_CS_FINAL1] >> (8 * b)) & 0xF) == want)
            return 1;
    for (int later = t + 1; later < 4; later++)
        if (xl_stage_mode(cs, later) > 5)
            return 1;
    return 0;
}

/* ======================================================================
 * Vertex program decode
 * ====================================================================== */

unsigned xl_prog_length(const uint32_t (*slots)[4], unsigned first, unsigned nslots)
{
    unsigned n = 0;
    for (unsigned i = first; i < nslots; i++) {
        n++;
        if (slots[i][3] & 1)
            break;
    }
    return n;
}

uint64_t xl_prog_key(const uint32_t (*ins)[4], unsigned count)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned i = 0; i < count; i++)
        for (int d = 0; d < 4; d++)
            for (int b = 0; b < 32; b += 8)
                h = (h ^ ((ins[i][d] >> b) & 0xFF)) * 0x100000001b3ull;
    return h ? h : 1;
}

typedef struct {
    unsigned mac, ilu, in_reg, cnum, rel, last;
    unsigned kind[3], reg[3], neg[3], swz[3];
    unsigned dst, mac_mask, ilu_mask, out_mask, out_ilu, out_addr, out_is_reg;
} Decoded;

static unsigned bits(uint32_t v, int hi, int lo) { return (v >> lo) & ((1u << (hi - lo + 1)) - 1); }

static void decode(const uint32_t d[4], Decoded *x)
{
    x->last = bits(d[3], 0, 0);
    x->mac = bits(d[1], 24, 21);
    x->ilu = bits(d[1], 27, 25);
    x->in_reg = bits(d[1], 12, 9);
    x->cnum = bits(d[1], 20, 13);
    x->rel = bits(d[3], 1, 1);
    x->kind[0] = bits(d[2], 27, 26);
    x->reg[0] = bits(d[2], 31, 28);
    x->neg[0] = bits(d[1], 8, 8);
    x->swz[0] = bits(d[1], 7, 0);
    x->kind[1] = bits(d[2], 12, 11);
    x->reg[1] = bits(d[2], 16, 13);
    x->neg[1] = bits(d[2], 25, 25);
    x->swz[1] = bits(d[2], 24, 17);
    x->kind[2] = bits(d[3], 29, 28);
    x->reg[2] = bits(d[2], 1, 0) << 2 | bits(d[3], 31, 30);
    x->neg[2] = bits(d[2], 10, 10);
    x->swz[2] = bits(d[2], 9, 2);
    x->dst = bits(d[3], 23, 20);
    x->mac_mask = bits(d[3], 27, 24);
    x->ilu_mask = bits(d[3], 19, 16);
    x->out_mask = bits(d[3], 15, 12);
    x->out_ilu = bits(d[3], 2, 2);
    x->out_addr = bits(d[3], 10, 3);
    x->out_is_reg = bits(d[3], 11, 11);
}

unsigned xl_prog_q_one(const uint32_t (*ins)[4], unsigned count)
{
    unsigned one = count ? 0xFu : 0;
    for (unsigned i = 0; i < count; i++) {
        Decoded x;
        decode(ins[i], &x);
        if (x.out_is_reg && (x.out_mask & 1) && x.out_addr >= 9 && x.out_addr <= 12)
            one &= ~(1u << (x.out_addr - 9));
        if (x.last)
            break;
    }
    return one;
}

unsigned xl_q_one_var(unsigned q_one, const XlCombState *cs)
{
    unsigned mask = 0;
    for (int t = 0; t < 4; t++) {
        unsigned m = xl_stage_mode(cs, t);
        if (((q_one >> t) & 1) && (m == 1 || m == 2))
            mask |= 1u << t;
    }
    return XL_VAR_Q_ONE(mask);
}

/* ".xz" for a write mask (x = bit 3). */
static const char *mask_text(unsigned m, char buf[6])
{
    static const char comp[4] = { 'x', 'y', 'z', 'w' };
    int n = 0;
    buf[n++] = '.';
    for (int c = 0; c < 4; c++)
        if (m & (8u >> c))
            buf[n++] = comp[c];
    buf[n] = 0;
    return buf;
}

enum { MAC_NOP, MAC_MOV, MAC_MUL, MAC_ADD, MAC_MAD, MAC_DP3, MAC_DPH, MAC_DP4, MAC_DST, MAC_MIN, MAC_MAX, MAC_SLT,
       MAC_SGE, MAC_ARL };
enum { ILU_NOP, ILU_MOV, ILU_RCP, ILU_RCC, ILU_RSQ, ILU_EXP, ILU_LOG, ILU_LIT };

/* Operand n of an instruction as an MSL float4 expression. */
static void operand(char *out, size_t cap, const Decoded *x, int n, const char *konst)
{
    static const char comp[4] = { 'x', 'y', 'z', 'w' };
    char base[64], sw[8] = "";
    switch (x->kind[n]) {
    case 1:
        if (x->reg[n] < 12)
            snprintf(base, sizeof base, "r[%u]", x->reg[n]);
        else if (x->reg[n] == 12)
            snprintf(base, sizeof base, "o[0]");
        else
            snprintf(base, sizeof base, "float4(0.0)");
        break;
    case 2:
        snprintf(base, sizeof base, "v[%u]", x->in_reg);
        break;
    case 3:
        if (x->rel)
            snprintf(base, sizeof base, "%s[clamp(%u + a0, 0, 191)]", konst, x->cnum);
        else
            snprintf(base, sizeof base, "%s[%u]", konst, x->cnum > 191 ? 191 : x->cnum);
        break;
    default:
        snprintf(base, sizeof base, "float4(0.0)");
        break;
    }
    if (x->swz[n] != 0x1B) {
        sw[0] = '.';
        for (int c = 0; c < 4; c++)
            sw[1 + c] = comp[(x->swz[n] >> (6 - 2 * c)) & 3];
        sw[5] = 0;
    }
    snprintf(out, cap, "%s%s%s%s", x->neg[n] ? "-(" : "", base, sw, x->neg[n] ? ")" : "");
}

/* Where a temp destination number lands: r0..r11, oPos for 12, nowhere above. */
static int temp_target(unsigned d, char *out, size_t cap)
{
    if (d < 12)
        snprintf(out, cap, "r[%u]", d);
    else if (d == 12)
        snprintf(out, cap, "o[0]");
    else
        return 0;
    return 1;
}

static void emit_instruction(XlText *t, const Decoded *x, const char *konst)
{
    char a[96], b[96], c[96], m[6], dest[32];
    operand(a, sizeof a, x, 0, konst);
    operand(b, sizeof b, x, 1, konst);
    operand(c, sizeof c, x, 2, konst);
    add(t, "    {\n        float4 A = %s, B = %s, C = %s;\n", a, b, c);
    add(t, "        float4 mres = float4(0.0), ires = float4(0.0);\n");
    switch (x->mac) {
    case MAC_MOV: add(t, "        mres = A;\n"); break;
    case MAC_MUL: add(t, "        mres = A * B;\n"); break;
    case MAC_ADD: add(t, "        mres = A + C;\n"); break;
    case MAC_MAD: add(t, "        mres = A * B + C;\n"); break;
    case MAC_DP3: add(t, "        mres = float4(dot(A.xyz, B.xyz));\n"); break;
    case MAC_DPH: add(t, "        mres = float4(dot(A.xyz, B.xyz) + B.w);\n"); break;
    case MAC_DP4: add(t, "        mres = float4(dot(A, B));\n"); break;
    case MAC_DST: add(t, "        mres = float4(1.0, A.y * B.y, A.z, B.w);\n"); break;
    case MAC_MIN: add(t, "        mres = min(A, B);\n"); break;
    case MAC_MAX: add(t, "        mres = max(A, B);\n"); break;
    case MAC_SLT: add(t, "        mres = select(float4(0.0), float4(1.0), A < B);\n"); break;
    case MAC_SGE: add(t, "        mres = select(float4(0.0), float4(1.0), A >= B);\n"); break;
    default: break;
    }
    switch (x->ilu) {
    case ILU_MOV: add(t, "        ires = C;\n"); break;
    case ILU_RCP: add(t, "        ires = float4(xl_rcp(C.x));\n"); break;
    case ILU_RCC: add(t, "        ires = float4(xl_rcc(C.x));\n"); break;
    case ILU_RSQ: add(t, "        ires = float4(xl_rcp(sqrt(abs(C.x))));\n"); break;
    case ILU_EXP: add(t, "        ires = float4(exp2(floor(C.x)), C.x - floor(C.x), exp2(C.x), 1.0);\n"); break;
    case ILU_LOG: add(t, "        ires = xl_log(C.x);\n"); break;
    case ILU_LIT: add(t, "        ires = xl_lit(C);\n"); break;
    default: break;
    }
    /* MAC first, then ILU: where both write one register, the ILU's components win */
    if (x->mac != MAC_NOP && x->mac != MAC_ARL && x->mac_mask && temp_target(x->dst, dest, sizeof dest))
        add(t, "        %s%s = mres%s;\n", dest, mask_text(x->mac_mask, m), m);
    if (x->ilu != ILU_NOP && x->ilu_mask) {
        int ok = x->mac != MAC_NOP ? (snprintf(dest, sizeof dest, "r[1]"), 1) : temp_target(x->dst, dest, sizeof dest);
        if (ok)
            add(t, "        %s%s = ires%s;\n", dest, mask_text(x->ilu_mask, m), m);
    }
    if (x->out_mask) {
        const char *val = x->out_ilu ? "ires" : "mres";
        mask_text(x->out_mask, m);
        if (x->out_is_reg) {
            unsigned r = x->out_addr;
            if (r == 0 || (r >= 3 && r <= 12))
                add(t, "        o[%u]%s = %s%s;\n", r, m, val, m);
        } else if (x->rel) {
            add(t, "        kw[clamp(%u + a0, 0, 191)]%s = %s%s;\n", x->out_addr, m, val, m);
        } else {
            add(t, "        kw[%u]%s = %s%s;\n", x->out_addr > 191 ? 191 : x->out_addr, m, val, m);
        }
    }
    if (x->mac == MAC_ARL)
        add(t, "        a0 = int(floor(A.x + 0.001));\n");
    add(t, "    }\n");
}

/* ======================================================================
 * Common MSL
 * ====================================================================== */

static void emit_common(XlText *t)
{
    add(t,
        "#include <metal_stdlib>\n"
        "using namespace metal;\n"
        "#ifndef XL_POS_INVARIANT\n"
        "#define XL_POS_INVARIANT\n"
        "#endif\n"
        "struct XlVertexParams { float4 xf[4]; float4 xf_off; float4 target; float4 pix; float4 opts; };\n"
        "struct XlPixelParams {\n"
        "    float4 k0[8]; float4 k1[8]; float4 kf0; float4 kf1; float4 fogc;\n"
        "    float4 coord[4]; float4 edge[4]; float4 test; float4 zrange;\n"
        "};\n"
        "struct XlVertexOut {\n"
        "    float4 clip [[position]] XL_POS_INVARIANT;\n"
        "    float4 col0 [[user(xl_col0)]]; float4 col1 [[user(xl_col1)]];\n"
        "    float4 tc0 [[user(xl_tc0)]]; float4 tc1 [[user(xl_tc1)]];\n"
        "    float4 tc2 [[user(xl_tc2)]]; float4 tc3 [[user(xl_tc3)]];\n"
        "    float fogv [[user(xl_fogv)]]; float2 zw [[user(xl_zw)]];\n"
        "    float psize [[point_size]];\n"
        "};\n"
        "struct XlPixelIn {\n"
        "    float4 col0 [[user(xl_col0)]]; float4 col1 [[user(xl_col1)]];\n"
        "    float4 tc0 [[user(xl_tc0)]]; float4 tc1 [[user(xl_tc1)]];\n"
        "    float4 tc2 [[user(xl_tc2)]]; float4 tc3 [[user(xl_tc3)]];\n"
        "    float fogv [[user(xl_fogv)]]; float2 zw [[user(xl_zw)]];\n"
        "};\n");
}

/* ======================================================================
 * Vertex side
 * ====================================================================== */

static uint32_t cold_nonce;

void xl_set_cold_nonce(uint32_t nonce) { cold_nonce = nonce & 0xFFFFFFu; }

static void emit_vertex_helpers(XlText *t)
{
    add(t,
        "struct XlAttrs {\n"
        "    float4 a0 [[attribute(0)]]; float4 a1 [[attribute(1)]]; float4 a2 [[attribute(2)]];\n"
        "    float4 a3 [[attribute(3)]]; float4 a4 [[attribute(4)]]; float4 a5 [[attribute(5)]];\n"
        "    float4 a6 [[attribute(6)]]; float4 a7 [[attribute(7)]]; float4 a8 [[attribute(8)]];\n"
        "    float4 a9 [[attribute(9)]]; float4 a10 [[attribute(10)]]; float4 a11 [[attribute(11)]];\n"
        "    float4 a12 [[attribute(12)]]; float4 a13 [[attribute(13)]]; float4 a14 [[attribute(14)]];\n"
        "    float4 a15 [[attribute(15)]];\n"
        "};\n"
        /* w near zero: 1e-6 (the sign is not kept) */
        "static float xl_wfix(float w) { return abs(w) < 1e-6 ? 1e-6 : w; }\n"
        "static void xl_screen_fixed(float4 p, constant XlVertexParams &P, thread float3 &s, thread float &w) {\n"
        "    float4 c = float4(dot(P.xf[0], p), dot(P.xf[1], p), dot(P.xf[2], p), dot(P.xf[3], p));\n"
        "    w = xl_wfix(c.w);\n"
        "    s = c.xyz / w + P.xf_off.xyz;\n"
        "    s.xy = s.xy * P.pix.xy;\n"
        "}\n"
        "static void xl_screen_pre(float4 p, thread float3 &s, thread float &w) {\n"
        "    w = xl_wfix(p.w > 0.0 ? 1.0 / p.w : 1.0);\n"
        "    s = p.xyz;\n"
        "}\n"
        "static void xl_screen_program(float4 q, constant XlVertexParams &P, thread float3 &s, thread float &w) {\n"
        "    w = xl_wfix(q.w);\n"
        "    s = float3(q.x * P.pix.x, q.y * P.pix.y, q.z);\n"
        "}\n"
        /* NV2A rasteriser precision (1/16 pixel, truncated), plus the edge shift that keeps
         * whole- and half-pixel edges on the first stored row/column of their title pixel */
        "static float xl_snap(float x, float half_px) {\n"
        "    float q = trunc(x * 16.0) / 16.0;\n"
        "    float g = x * 32.0, f2 = q * 2.0;\n"
        "    if (abs(g - rint(g)) <= 0.004 && abs(f2 - rint(f2)) <= 0.002) {\n"
        "        float off = q - ceil(q - 0.5);\n"
        "        float lo = 1.0 / 64.0 - half_px;\n"
        "        if (off > half_px) q += half_px - off;\n"
        "        else if (off < lo) q += lo - off;\n"
        "    }\n"
        "    return q;\n"
        "}\n"
        "static float4 xl_place(float3 s, float w, constant XlVertexParams &P) {\n"
        "    if (w > 0.0) { s.x = xl_snap(s.x, P.pix.z); s.y = xl_snap(s.y, P.pix.w); }\n"
        "    float4 c = float4((s.x * P.target.x - 1.0) * w, (1.0 - s.y * P.target.y) * w, s.z * P.target.z * w, w);\n"
        "    if (P.opts.x != 0.0 && w > 0.0) c.z = clamp(c.z, 0.0, w);\n"
        "    return c;\n"
        "}\n"
        "static void xl_finish(thread XlVertexOut &o, float3 s, float w, constant XlVertexParams &P) {\n"
        "    o.clip = xl_place(s, w, P);\n"
        /* window depth times w, and w: both linear in clip space, so clipping and perspective-
         * correct interpolation keep them right; their ratio per pixel is the window depth, linear
         * in screen space as the NV2A's (interpolating z / w itself weights the near corners) */
        "    o.zw = float2(s.z * P.target.z * w, w);\n"
        "    o.psize = 1.0;\n");
    if (cold_nonce)
        add(t, "    if (P.opts.w == %u.0) o.psize = 2.0;\n", cold_nonce);
    add(t,
        "}\n"
        "static float xl_rcp(float x) { return x == 0.0 ? 1.884467e19 : 1.0 / x; }\n"
        "static float xl_rcc(float x) {\n"
        "    float r = xl_rcp(x), m = clamp(abs(r), 5.42101e-20, 1.884467e19);\n"
        "    return r < 0.0 ? -m : m;\n"
        "}\n"
        "static float4 xl_log(float x) {\n"
        "    if (x == 0.0) return float4(-1.884467e19, 1.0, -1.884467e19, 1.0);\n"
        "    float m = abs(x), e = floor(log2(m));\n"
        "    return float4(e, m / exp2(e), log2(m), 1.0);\n"
        "}\n"
        "static float4 xl_lit(float4 c) {\n"
        "    float x = max(c.x, 0.0), y = max(c.y, 0.0), p = clamp(c.w, -127.996, 127.996);\n"
        "    return float4(1.0, x, (x > 0.0 && y > 0.0) ? pow(y, p) : 0.0, 1.0);\n"
        "}\n");
}

/* ======================================================================
 * Vertex side: fixed-function lighting, texgen and the texture matrix
 *
 * Lighting (the D3D8 model; the title folds the material colours into the light colours and
 * material emission + material ambient x global ambient into the scene ambient):
 *   colour = base + sum over lights of att x (light ambient x ambient source + light diffuse x diffuse source x
 *            max(0, n.L))
 * clamped to [0, 1]. A source is 1 (the material, folded in) or the vertex diffuse / specular colour as
 * SET_COLOR_MATERIAL picks. base = scene ambient; with the emission or the ambient from a vertex colour, + that
 * colour x SET_MATERIAL_EMISSION (0x03A8, where the title puts what the vertex colour is scaled by: 1, 1, 1 for an
 * emissive vertex colour); with both from vertex colours, emission + ambient x SET_MATERIAL_EMISSION. Alpha: the
 * diffuse source's (material alpha for the material). Eye position = MV x p; eye normal = the 0x0580 matrix x n
 * (the title stores the inverse model-view transposed: rows are the normal matrix's), normalised when
 * normalisation is on; a normal facing away is not turned. Spot lights are lit as local lights (no cone), and
 * there is no specular term: neither was seen in use.
 *
 * One shader for every state: it reads XlFixedState from XlFixedParams.state and branches. A text per state meant a
 * compile, and a stall, for each new mix of lights. The arithmetic of each branch is the per-state text's, term for
 * term: tests/test_mtl_translate.m compares the output bits with that text (tests/fixed_vertex_ref.h).
 * ====================================================================== */

static unsigned gen_code(uint32_t v)
{
    switch (v) {
    case 0x2400: return XL_GEN_EYE;
    case 0x2401: return XL_GEN_OBJECT;
    case 0x2402: return XL_GEN_SPHERE;
    case 0x8511: return XL_GEN_NORMAL;
    case 0x8512: return XL_GEN_REFLECT;
    default: return XL_GEN_PASS;
    }
}

static float reg_f(const uint32_t *regs, uint32_t method)
{
    float f;
    memcpy(&f, &regs[method / 4], 4);
    return f;
}

int xl_fixed_capture(const uint32_t *regs, unsigned stages, XlFixedState *out)
{
    memset(out, 0, sizeof *out);
    if (regs[0x0314 / 4])
        out->light = XL_FX_LIGHT | (regs[0x03A4 / 4] ? XL_FX_NORMALIZE : 0) | (regs[0x0298 / 4] & 0xFFu) << 8 |
                     (regs[0x03BC / 4] & 0xFFFFu) << 16;
    for (int t = 0; t < 4; t++) {
        uint32_t row3 = 0x06C0u + 64u * (uint32_t)t + 48u;
        if (!((stages >> t) & 1))
            continue;                    /* a stage the pixel side does not use: its coordinates do not matter */
        for (int c = 0; c < 4; c++)
            out->texgen[t >> 1] |= gen_code(regs[(0x03C0u + 16u * (uint32_t)t + 4u * (uint32_t)c) / 4])
                                   << (4 * (4 * (t & 1) + c));
        if (regs[(0x0420u + 4u * (uint32_t)t) / 4]) {
            out->matrix |= 1u << t;
            if (reg_f(regs, row3) != 0.0f || reg_f(regs, row3 + 4) != 0.0f || reg_f(regs, row3 + 8) != 0.0f ||
                reg_f(regs, row3 + 12) != 1.0f)
                out->matrix |= 0x10u << t;
        }
    }
    return out->light || out->texgen[0] || out->texgen[1] || out->matrix;
}

unsigned xl_fixed_texgen(const XlFixedState *fs, int t, int c)
{
    return (fs->texgen[t >> 1] >> (4 * (4 * (t & 1) + c))) & 0xF;
}

unsigned xl_fixed_projected(const XlFixedState *fs, const XlCombState *cs)
{
    unsigned m = 0;
    for (int t = 0; t < 4; t++) {
        unsigned mode = xl_stage_mode(cs, t);
        if ((mode == 1 || mode == 2) && (((fs->matrix >> (4 + t)) & 1) || xl_fixed_texgen(fs, t, 3) != XL_GEN_PASS))
            m |= 1u << t;
    }
    return m;
}

void xl_fixed_fill(const uint32_t *regs, const XlFixedState *fs, XlFixedParams *out)
{
    memset(out, 0, sizeof *out);
    if (!(fs->light | fs->texgen[0] | fs->texgen[1] | fs->matrix))
        return;                          /* no feature: the shader reads only the state */
    out->state[0] = fs->light;
    out->state[1] = fs->texgen[0];
    out->state[2] = fs->texgen[1];
    out->state[3] = fs->matrix;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            out->mv[i][j] = reg_f(regs, 0x0480u + 4u * (uint32_t)(4 * i + j));
            out->nm[i][j] = reg_f(regs, 0x0580u + 4u * (uint32_t)(4 * i + j));     /* stored transposed */
        }
    for (int k = 0; k < 3; k++)
        out->scene[k] = reg_f(regs, 0x0A10u + 4u * (uint32_t)k);
    out->scene[3] = reg_f(regs, 0x03B4);
    for (int k = 0; k < 3; k++)
        out->emission[k] = reg_f(regs, 0x03A8u + 4u * (uint32_t)k);
    for (int l = 0; l < 8; l++) {
        uint32_t b = 0x1000u + 0x80u * (uint32_t)l;
        XlLightParams *p = &out->light[l];
        for (int k = 0; k < 3; k++) {
            p->amb[k] = reg_f(regs, b + 0x00 + 4u * (uint32_t)k);
            p->dif[k] = reg_f(regs, b + 0x0C + 4u * (uint32_t)k);
            p->spec[k] = reg_f(regs, b + 0x18 + 4u * (uint32_t)k);
            p->dir[k] = reg_f(regs, b + 0x34 + 4u * (uint32_t)k);
            p->spot[k] = reg_f(regs, b + 0x40 + 4u * (uint32_t)k);
            p->pos[k] = reg_f(regs, b + 0x5C + 4u * (uint32_t)k);
            p->att[k] = reg_f(regs, b + 0x68 + 4u * (uint32_t)k);
        }
        p->pos[3] = reg_f(regs, b + 0x24);
        for (int k = 0; k < 4; k++)
            p->spot_dir[k] = reg_f(regs, b + 0x4C + 4u * (uint32_t)k);
    }
    for (int t = 0; t < 4; t++)
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++) {
                out->plane[4 * t + i][j] = reg_f(regs, 0x0840u + 64u * (uint32_t)t + 16u * (uint32_t)i + 4u * (uint32_t)j);
                out->tm[4 * t + i][j] = reg_f(regs, 0x06C0u + 64u * (uint32_t)t + 4u * (uint32_t)(4 * i + j));
            }
}

/* xl_fixed_vertex: the colour and the texture coordinates of a fixed-function vertex. */
static void emit_fixed_features(XlText *t)
{
    add(t,
        "struct XlLightParams { float4 amb, dif, spec, pos, dir, att, spot, spot_dir; };\n"
        "struct XlFixedParams {\n"
        "    float4 mv[4]; float4 nm[4]; float4 scene; float4 emission; XlLightParams light[8]; float4 plane[16];\n"
        "    float4 tm[16]; uint4 state;\n"
        "};\n"
        "static float3 xl_unit(float3 v) { float l = length(v); return l > 1e-20 ? v / l : v; }\n"
        /* a lighting source: 1 the vertex diffuse, 2 the vertex specular, else the material (folded into the light) */
        "static float3 xl_source(uint code, float4 dif, float4 spe) {\n"
        "    return code == 1 ? dif.rgb : code == 2 ? spe.rgb : float3(1.0);\n"
        "}\n"
        "static void xl_fixed_vertex(float4 p, float4 nrm, float4 dif, float4 spe, thread float4 &col, thread float4 *tc,\n"
        "                            constant XlFixedParams &F) {\n"
        "    uint light = F.state.x, matrix = F.state.w;\n"
        "    uint2 gen = F.state.yz;\n"
        "    if ((light | gen.x | gen.y | matrix) == 0) return;\n"
        "    float4 e = float4(dot(F.mv[0], p), dot(F.mv[1], p), dot(F.mv[2], p), dot(F.mv[3], p));\n"
        "    float3 n = float3(dot(F.nm[0].xyz, nrm.xyz), dot(F.nm[1].xyz, nrm.xyz), dot(F.nm[2].xyz, nrm.xyz));\n"
        "    if (light & 2) n = xl_unit(n);\n"
        "    if (light & 1) {\n"
        "        uint em = (light >> 8) & 3, am = (light >> 10) & 3, di = (light >> 12) & 3;\n"
        "        float3 as = xl_source(am, dif, spe), ds = xl_source(di, dif, spe);\n"
        "        float3 lc = F.scene.rgb;\n"
        "        if (em && am) lc = xl_source(em, dif, spe) + as * F.emission.rgb;\n"
        "        else if (em || am) lc = F.scene.rgb + xl_source(em | am, dif, spe) * F.emission.rgb;\n"
        "        float3 ep = e.w != 0.0 ? e.xyz / e.w : e.xyz;\n"
        "        uint l = 0;\n"
        "        for (uint m = light >> 16; m; m >>= 2, l++) {   // 2 bits a light: 0 off, 1 infinite, 2 local, 3 spot (as local)\n"
        "            if ((m & 3) == 0) continue;\n"
        "            float3 L = F.light[l].dir.xyz;\n"
        "            float att = 1.0;\n"
        "            if ((m & 3) != 1) {\n"
        "                float3 v = F.light[l].pos.xyz - ep;\n"
        "                float d = length(v);\n"
        "                L = d > 1e-8 ? v / d : v;\n"
        "                float k = F.light[l].att.x + F.light[l].att.y * d + F.light[l].att.z * d * d;\n"
        "                att = k > 1e-8 ? 1.0 / k : 1.0;\n"
        "                if (F.light[l].pos.w > 0.0 && d > F.light[l].pos.w) att = 0.0;\n"
        "            }\n"
        "            lc += att * (F.light[l].amb.rgb * as + F.light[l].dif.rgb * ds * max(dot(n, L), 0.0));\n"
        "        }\n"
        "        col = saturate(float4(lc, di == 1 ? dif.a : di == 2 ? spe.a : F.scene.a));\n"
        "    }\n"
        "    if ((gen.x | gen.y | matrix) == 0) return;\n"
        "    float3 nu = xl_unit(n);\n"
        "    float3 u = xl_unit(e.xyz);\n"
        "    float3 rf = u - 2.0 * dot(nu, u) * nu;\n"
        "    float sm = 2.0 * sqrt(rf.x * rf.x + rf.y * rf.y + (rf.z + 1.0) * (rf.z + 1.0));\n"
        "    float2 sph = sm > 0.0 ? rf.xy / sm + 0.5 : float2(0.5);\n"
        "    for (uint s = 0; s < 4; s++) {\n"
        "        uint g = (gen[s >> 1] >> (16 * (s & 1))) & 0xFFFF;   // 4 bits a component\n"
        "        float4 q = tc[s];\n"
        "        for (uint c = 0; g; g >>= 4, c++) {\n"
        "            switch (g & 15) {\n"
        "            case %d: q[c] = dot(F.plane[4 * s + c], e); break;\n"
        "            case %d: q[c] = dot(F.plane[4 * s + c], p); break;\n"
        "            case %d: if (c < 2) q[c] = sph[c]; break;\n"
        "            case %d: q[c] = c < 3 ? nu[c] : 1.0; break;\n"
        "            case %d: q[c] = c < 3 ? rf[c] : 1.0; break;\n"
        "            }\n"
        "        }\n"
        "        if ((matrix >> s) & 1)\n"
        "            q = float4(dot(F.tm[4 * s], q), dot(F.tm[4 * s + 1], q), dot(F.tm[4 * s + 2], q), dot(F.tm[4 * s + 3], q));\n"
        "        tc[s] = q;\n"
        "    }\n"
        "}\n", XL_GEN_EYE, XL_GEN_OBJECT, XL_GEN_SPHERE, XL_GEN_NORMAL, XL_GEN_REFLECT);
}

/* ======================================================================
 * Vertex side: the fog unit (XL_VAR_FOG)
 *
 * The fog coordinate d is oFog.x for a vertex program; for the fixed-function and pre-transformed paths it comes
 * from SET_FOG_GEN_MODE: 1 radial (length of the eye position), 2 planar (SET_FOG_PLANE . eye), 3 its absolute
 * value, 6 attribute 5 (fog) x, anything else attribute 4 (specular) w. The eye position is model-view 0 x the
 * position for a fixed-function batch, the position itself for a pre-transformed one. A non-finite d is 0. The
 * factor (per vertex, interpolated; the combiners' FOG alpha reads it):
 *   linear  bias + d scale - 1
 *   exp     bias + 2^(d scale 16) - 1.5
 *   exp2    bias + 2^(-d^2 scale^2 32) - 1.5
 * on |d| for the ABS modes, clamped to [0, 1]. SET_FOG_PARAMS 0 is the bias, 1 the scale.
 * ====================================================================== */

void xl_fog_fill(const uint32_t *regs, XlFogParams *out)
{
    uint32_t mode = regs[0x029C / 4];
    memset(out, 0, sizeof *out);
    out->k[0] = mode == 0x800 || mode == 0x802 ? 2.0f : mode == 0x801 || mode == 0x803 ? 3.0f : 1.0f;
    out->k[1] = mode >= 0x802 && mode <= 0x804 ? 1.0f : 0.0f;
    out->k[2] = reg_f(regs, 0x09C0);
    out->k[3] = reg_f(regs, 0x09C4);
    out->gen[0] = (float)regs[0x02A0 / 4];
    for (int i = 0; i < 4; i++) {
        out->plane[i] = reg_f(regs, 0x09D0u + 4u * (uint32_t)i);
        for (int j = 0; j < 4; j++)
            out->mv[i][j] = reg_f(regs, 0x0480u + 4u * (uint32_t)(4 * i + j));
    }
}

static void emit_fog_helpers(XlText *t)
{
    add(t,
        "struct XlFogParams { float4 k; float4 gen; float4 plane; float4 mv[4]; };\n"
        "static float xl_fog(float d, constant XlFogParams &G) {\n"
        "    if (!isfinite(d)) d = 0.0;\n"
        "    if (G.k.y != 0.0) d = abs(d);\n"
        "    float f;\n"
        "    if (G.k.x == 2.0) f = G.k.z + exp2(d * G.k.w * 16.0) - 1.5;\n"
        "    else if (G.k.x == 3.0) f = G.k.z + exp2(-d * d * G.k.w * G.k.w * 32.0) - 1.5;\n"
        "    else f = G.k.z + d * G.k.w - 1.0;\n"
        "    return saturate(f);\n"
        "}\n"
        "static float xl_fog_coord(float4 p, float4 spec, float4 fogc, bool eye_xf, constant XlFogParams &G) {\n"
        "    float4 e = eye_xf ? float4(dot(G.mv[0], p), dot(G.mv[1], p), dot(G.mv[2], p), dot(G.mv[3], p)) : p;\n"
        "    int g = int(G.gen.x);\n"
        "    if (g == 1) return length(e.xyz);\n"
        "    if (g == 2 || g == 3) { float d = dot(G.plane.xyz, e.xyz) + G.plane.w; return g == 3 ? abs(d) : d; }\n"
        "    if (g == 6) return fogc.x;\n"
        "    return spec.w;\n"
        "}\n");
}

/* The fixed-function / pre-transformed fog line (o.fogv), and the extra vertex argument. */
static const char *fixed_fog_line(unsigned var)
{
    return (var & XL_VAR_FOG) ? "    o.fogv = xl_fog(xl_fog_coord(in.a0, in.a4, in.a5, P.target.w == 1.0, G), G);\n"
                              : "    o.fogv = 0.0;\n";
}

static const char *fog_arg(unsigned var)
{
    return (var & XL_VAR_FOG) ? ",\n                             constant XlFogParams &G [[buffer(19)]]" : "";
}

int xl_emit_vertex(XlText *out, const uint32_t (*ins)[4], unsigned count)
{
    return xl_emit_vertex_var(out, ins, count, 0);
}

int xl_emit_vertex_var(XlText *out, const uint32_t (*ins)[4], unsigned count, unsigned var)
{
    emit_common(out);
    emit_vertex_helpers(out);
    if (var & XL_VAR_FOG)
        emit_fog_helpers(out);
    if (!count) {
        emit_fixed_features(out);
        add(out,
            "vertex XlVertexOut xl_vertex(XlAttrs in [[stage_in]], constant XlVertexParams &P [[buffer(16)]],\n"
            "                             constant XlFixedParams &F [[buffer(18)]]%s) {\n"
            "    XlVertexOut o;\n"
            "    float3 s; float w;\n"
            "    if (P.target.w == 1.0) xl_screen_fixed(in.a0, P, s, w);\n"
            "    else xl_screen_pre(in.a0, s, w);\n"
            "    o.col0 = saturate(in.a3); o.col1 = saturate(in.a4);\n"
            "    float4 tc[4] = { in.a9, in.a10, in.a11, in.a12 };\n"
            "    if (P.target.w == 1.0) xl_fixed_vertex(in.a0, in.a2, in.a3, in.a4, o.col0, tc, F);\n"
            "    o.tc0 = tc[0]; o.tc1 = tc[1]; o.tc2 = tc[2]; o.tc3 = tc[3];\n"
            "%s"
            "    xl_finish(o, s, w, P);\n"
            "    return o;\n"
            "}\n", fog_arg(var), fixed_fog_line(var));
        return !out->oom;
    }
    {
        Decoded x;
        int has_const_store = 0;
        unsigned n = 0;
        for (unsigned i = 0; i < count; i++) {
            decode(ins[i], &x);
            n++;
            if (x.out_mask && !x.out_is_reg)
                has_const_store = 1;
            if (x.last)
                break;
        }
        add(out, "static void xl_program(thread const float4 *v, constant float4 *K, thread float4 *o) {\n");
        add(out, "    float4 r[12];\n    for (int i = 0; i < 12; i++) r[i] = float4(0.0);\n");
        add(out, "    for (int i = 0; i < 13; i++) o[i] = float4(0.0, 0.0, 0.0, 1.0);\n");
        add(out, "    o[0] = float4(0.0); o[5] = float4(0.0); o[6] = float4(0.0);\n");
        add(out, "    int a0 = 0;\n");
        if (has_const_store)
            add(out, "    float4 kw[192];\n    for (int i = 0; i < 192; i++) kw[i] = K[i];\n");
        for (unsigned i = 0; i < n; i++) {
            decode(ins[i], &x);
            emit_instruction(out, &x, has_const_store ? "kw" : "K");
        }
        add(out, "    (void)a0;\n}\n");
    }
    add(out,
        "vertex XlVertexOut xl_vertex(XlAttrs in [[stage_in]], constant XlVertexParams &P [[buffer(16)]],\n"
        "                             constant float4 *K [[buffer(17)]], uint inst [[instance_id]]%s) {\n"
        "    float4 v[16] = { in.a0, in.a1, in.a2, in.a3, in.a4, in.a5, in.a6, in.a7,\n"
        "                     in.a8, in.a9, in.a10, in.a11, in.a12, in.a13, in.a14, in.a15 };\n"
        "    float4 o[13];\n"
        "    xl_program(v, K + inst * 192u, o);\n"
        "    XlVertexOut r;\n"
        "    float3 s; float w;\n"
        "    xl_screen_program(o[0], P, s, w);\n"
        "    r.col0 = saturate(o[3]); r.col1 = saturate(o[4]);\n"
        "    r.tc0 = o[9]; r.tc1 = o[10]; r.tc2 = o[11]; r.tc3 = o[12];\n"
        "%s"
        "    xl_finish(r, s, w, P);\n"
        "    return r;\n"
        "}\n", fog_arg(var), (var & XL_VAR_FOG) ? "    r.fogv = xl_fog(o[5].x, G);\n" : "    r.fogv = o[5].x;\n");
    return !out->oom;
}

/* ======================================================================
 * Pixel side: combiners
 * ====================================================================== */

/* Combiner register n as an MSL float4, for general stage `stage` (or the final combiner
 * when stage < 0). */
static const char *comb_reg(unsigned n, int stage, int unique_c0, int unique_c1, char *buf, size_t cap)
{
    switch (n) {
    case 1:
        if (stage < 0)
            return "P.kf0";
        snprintf(buf, cap, "P.k0[%d]", unique_c0 ? stage : 0);
        return buf;
    case 2:
        if (stage < 0)
            return "P.kf1";
        snprintf(buf, cap, "P.k1[%d]", unique_c1 ? stage : 0);
        return buf;
    case 3: return "xfog";
    case 4: return "xv0";
    case 5: return "xv1";
    case 8: return "xt0";
    case 9: return "xt1";
    case 10: return "xt2";
    case 11: return "xt3";
    case 12: return "xr0";
    case 13: return "xr1";
    case 14: return stage < 0 ? "xsum" : "float4(0.0)";
    case 15: return stage < 0 ? "xprod" : "float4(0.0)";
    default: return "float4(0.0)";
    }
}

/* A register a general stage may write; NULL if the number is not writable. */
static const char *comb_dest(unsigned n)
{
    switch (n) {
    case 4: return "xv0";
    case 5: return "xv1";
    case 8: return "xt0";
    case 9: return "xt1";
    case 10: return "xt2";
    case 11: return "xt3";
    case 12: return "xr0";
    case 13: return "xr1";
    default: return NULL;
    }
}

/* Scale / bias code (OCW bits 17..15) around expression e, then clamp to [-1, 1] unless every reader saturates. */
static void scaled(char *out, size_t cap, const char *e, unsigned code, int clamped)
{
    const char *fmt;
    switch (code) {
    case 1: fmt = "%s(%s) - 0.5%s"; break;
    case 2: fmt = "%s(%s) * 2.0%s"; break;
    case 3: fmt = "%s((%s) - 0.5) * 2.0%s"; break;
    case 4: fmt = "%s(%s) * 4.0%s"; break;
    case 6: fmt = "%s(%s) * 0.5%s"; break;
    default: fmt = "%s%s%s"; break;
    }
    snprintf(out, cap, fmt, clamped ? "clamp(" : "", e, clamped ? ", -1.0, 1.0)" : "");
}

/* clamped 0: for the last stage. Only the final combiner reads what it writes, and that saturates every register it reads:
 * saturate(clamp(x, -1, 1)) is saturate(x), NaN included. */
static void emit_general_stage(XlText *t, const XlCombState *cs, int s, int clamped)
{
    uint32_t ci = cs->w[XL_CS_COLOR_IN(s)], co = cs->w[XL_CS_COLOR_OUT(s)];
    uint32_t ai = cs->w[XL_CS_ALPHA_IN(s)], ao_w = cs->w[XL_CS_ALPHA_OUT(s)];
    uint32_t ctl = cs->w[XL_CS_CONTROL];
    int uc0 = (ctl >> 12) & 1, uc1 = (ctl >> 16) & 1;
    static const char *names = "abcd";
    char buf[64], e1[160], e2[160];

    add(t, "    {   // general stage %d\n", s);
    /* every input first */
    for (int k = 0; k < 4; k++) {
        unsigned byte = (ci >> (24 - 8 * k)) & 0xFF;
        const char *r = comb_reg(byte & 0xF, s, uc0, uc1, buf, sizeof buf);
        add(t, "        float3 c%c = xl_map(%s, %u);\n", names[k],
            (byte >> 4) & 1 ? (snprintf(e1, sizeof e1, "float3(%s.a)", r), e1) : (snprintf(e1, sizeof e1, "%s.rgb", r), e1),
            byte >> 5);
    }
    for (int k = 0; k < 4; k++) {
        unsigned byte = (ai >> (24 - 8 * k)) & 0xFF;
        const char *r = comb_reg(byte & 0xF, s, uc0, uc1, buf, sizeof buf);
        add(t, "        float a%c = xl_map(%s.%c, %u);\n", names[k], r, (byte >> 4) & 1 ? 'a' : 'b', byte >> 5);
    }
    if ((ctl >> 8) & 1)
        add(t, "        bool pick_cd = xr0.a >= 0.5;\n");
    else
        add(t, "        bool pick_cd = (int(rint(xr0.a * 255.0)) & 1) != 0;\n");
    /* RGB portion */
    add(t, "        float3 cab = %s;\n", (co >> 13) & 1 ? "float3(dot(ca, cb))" : "ca * cb");
    add(t, "        float3 ccd = %s;\n", (co >> 12) & 1 ? "float3(dot(cc, cd))" : "cc * cd");
    add(t, "        float3 csum = %s;\n", (co >> 14) & 1 ? "pick_cd ? ccd : cab" : "cab + ccd");
    scaled(e1, sizeof e1, "cab", (co >> 15) & 7, clamped);
    add(t, "        cab = %s;\n", e1);
    scaled(e1, sizeof e1, "ccd", (co >> 15) & 7, clamped);
    add(t, "        ccd = %s;\n", e1);
    scaled(e1, sizeof e1, "csum", (co >> 15) & 7, clamped);
    add(t, "        csum = %s;\n", e1);
    /* alpha portion */
    add(t, "        float aab = aa * ab, acd = ac * ad;\n");
    add(t, "        float asum = %s;\n", (ao_w >> 14) & 1 ? "pick_cd ? acd : aab" : "aab + acd");
    scaled(e1, sizeof e1, "aab", (ao_w >> 15) & 7, clamped);
    scaled(e2, sizeof e2, "acd", (ao_w >> 15) & 7, clamped);
    add(t, "        aab = %s; acd = %s;\n", e1, e2);
    scaled(e1, sizeof e1, "asum", (ao_w >> 15) & 7, clamped);
    add(t, "        asum = %s;\n", e1);
    add(t, "        (void)pick_cd; (void)csum; (void)asum;\n");
    /* writes: AB, then CD, then SUM (a later write to the same register wins) */
    {
        const char *d;
        if ((d = comb_dest((co >> 4) & 0xF)))
            add(t, "        %s.rgb = cab;\n", d);
        if ((d = comb_dest(co & 0xF)))
            add(t, "        %s.rgb = ccd;\n", d);
        if ((d = comb_dest((co >> 8) & 0xF)))
            add(t, "        %s.rgb = csum;\n", d);
        if ((d = comb_dest((ao_w >> 4) & 0xF)))
            add(t, "        %s.a = aab;\n", d);
        if ((d = comb_dest(ao_w & 0xF)))
            add(t, "        %s.a = acd;\n", d);
        if ((d = comb_dest((ao_w >> 8) & 0xF)))
            add(t, "        %s.a = asum;\n", d);
        /* blue to alpha replaces what the alpha portion wrote there */
        if (((co >> 19) & 1) && (d = comb_dest((co >> 4) & 0xF)))
            add(t, "        %s.a = cab.b;\n", d);
        if (((co >> 18) & 1) && (d = comb_dest(co & 0xF)))
            add(t, "        %s.a = ccd.b;\n", d);
    }
    add(t, "    }\n");
}

/* One final-combiner input: clamp to [0, 1], then complement when inverted. */
static void fin_operand(XlText *t, const char *name, unsigned byte, int scalar)
{
    char buf[64];
    const char *r = comb_reg(byte & 0xF, -1, 0, 0, buf, sizeof buf);
    int aflag = (byte >> 4) & 1, inv = (byte >> 5) & 1;
    if (scalar)
        add(t, "        float %s = saturate(%s.%c);\n", name, r, aflag ? 'a' : 'b');
    else if (aflag)
        add(t, "        float3 %s = saturate(float3(%s.a));\n", name, r);
    else
        add(t, "        float3 %s = saturate(%s.rgb);\n", name, r);
    if (inv)
        add(t, "        %s = 1.0 - %s;\n", name, name);
}

static void emit_final(XlText *t, const XlCombState *cs)
{
    uint32_t f0 = cs->w[XL_CS_FINAL0], f1 = cs->w[XL_CS_FINAL1];
    add(t, "    {   // final combiner\n");
    add(t, "        float3 sv1 = saturate(xv1.rgb), sr0 = saturate(xr0.rgb);\n");
    if ((f1 >> 6) & 1)
        add(t, "        sv1 = 1.0 - sv1;\n");
    if ((f1 >> 5) & 1)
        add(t, "        sr0 = 1.0 - sr0;\n");
    add(t, "        float4 xsum = float4(%s, 0.0);\n", (f1 >> 7) & 1 ? "saturate(sv1 + sr0)" : "sv1 + sr0");
    add(t, "        float4 xprod = float4(0.0);\n");
    fin_operand(t, "fe", (f1 >> 24) & 0xFF, 0);
    fin_operand(t, "ff", (f1 >> 16) & 0xFF, 0);
    add(t, "        xprod = float4(fe * ff, 0.0);\n");
    fin_operand(t, "fa", (f0 >> 24) & 0xFF, 0);
    fin_operand(t, "fb", (f0 >> 16) & 0xFF, 0);
    fin_operand(t, "fc", (f0 >> 8) & 0xFF, 0);
    fin_operand(t, "fd", f0 & 0xFF, 0);
    fin_operand(t, "fg", (f1 >> 8) & 0xFF, 1);
    add(t, "        return saturate(float4(fa * fb + (1.0 - fa) * fc + fd, fg));\n");
    add(t, "    }\n");
}

static void emit_combine(XlText *t, const XlCombState *cs, int plain)
{
    unsigned stages = cs->w[XL_CS_CONTROL] & 0xFF;
    if (stages > 8)
        stages = 8;
    add(t,
        "template <typename T> static T xl_map(T x, int m) {\n"
        "    switch (m) {\n"
        "    case 0: return max(x, T(0.0));\n"
        "    case 1: return 1.0 - min(max(x, T(0.0)), T(1.0));\n"
        "    case 2: return 2.0 * max(x, T(0.0)) - 1.0;\n"
        "    case 3: return 1.0 - 2.0 * max(x, T(0.0));\n"
        "    case 4: return max(x, T(0.0)) - 0.5;\n"
        "    case 5: return 0.5 - max(x, T(0.0));\n"
        "    case 6: return x;\n"
        "    default: return -x;\n"
        "    }\n"
        "}\n");
    add(t, "static float4 xl_combine(thread const float4 *t, float4 v0, float4 v1, float fogv, "
           "constant XlPixelParams &P) {\n");
    add(t, "    float4 xt0 = t[0], xt1 = t[1], xt2 = t[2], xt3 = t[3];\n");
    add(t, "    float4 xv0 = v0, xv1 = v1;\n");
    add(t, "    float4 xfog = float4(P.fogc.rgb, saturate(fogv));\n");
    add(t, "    float4 xr0 = float4(0.0, 0.0, 0.0, xt0.a), xr1 = float4(0.0);\n");
    for (unsigned s = 0; s < stages; s++)
        emit_general_stage(t, cs, (int)s, plain || s + 1 < stages);
    emit_final(t, cs);
    add(t, "}\n");
}

static void emit_alpha_test(XlText *t, int atest_round)
{
    add(t,
        "static bool xl_alpha_pass(float a, constant XlPixelParams &P) {\n"
        "    float v = %s;\n"
        "    float ref = P.test.y;\n"
        "    switch (int(P.test.x)) {\n"
        "    case 0x200: return false;\n"
        "    case 0x201: return v < ref;\n"
        "    case 0x202: return v == ref;\n"
        "    case 0x203: return v <= ref;\n"
        "    case 0x204: return v > ref;\n"
        "    case 0x205: return v != ref;\n"
        "    case 0x206: return v >= ref;\n"
        "    default: return true;\n"
        "    }\n"
        "}\n",
        atest_round ? "rint(a * 255.0)" : "a * 255.0");
}

/* ======================================================================
 * Pixel side: texture stages and the entry point
 * ====================================================================== */

/* The stage whose result a dependent mode on stage t reads. */
static int dependent_source(const XlCombState *cs, int t)
{
    unsigned v;
    if (t == 1)
        return 0;
    v = t == 2 ? (cs->w[XL_CS_STAGE_INPUT] >> 16) & 0xF : (cs->w[XL_CS_STAGE_INPUT] >> 20) & 0xF;
    return v < (unsigned)t ? (int)v : t - 1;
}

unsigned xl_alpha_func(const uint32_t *regs)
{
    return regs[0x300 / 4] ? regs[0x33C / 4] : 0x207u;
}

int xl_clip_cull(const uint32_t *regs)
{
    return ((regs[0x1D78 / 4] >> 4) & 0xF) == 0 && reg_f(regs, 0x398) > reg_f(regs, 0x394);
}

unsigned xl_discard_var(const uint32_t *regs, uint32_t zmax)
{
    unsigned fn = xl_alpha_func(regs);           /* a value that is no function passes, as in xl_alpha_pass */
    unsigned var = fn >= 0x200 && fn < 0x207 ? XL_VAR_DISCARD : 0;
    if (zmax && xl_clip_cull(regs))
        var |= reg_f(regs, 0x394) == 0.0f && reg_f(regs, 0x398) == (float)zmax ? XL_VAR_CLIP_FULL : XL_VAR_DISCARD;
    return var;
}

unsigned xl_border_var(const uint32_t *regs, const XlCombState *cs)
{
    for (int t = 0; t < 4; t++) {
        uint32_t address = regs[(0x1B08u + 0x40u * (uint32_t)t) / 4];
        if (xl_stage_kind(cs, t) == XL_SAMPLE_2D && ((address & 0xF) == 4 || ((address >> 8) & 0xF) == 4))
            return XL_VAR_BORDER;
    }
    return 0;
}

int xl_emit_pixel(XlText *out, const XlCombState *cs, int atest_round)
{
    return xl_emit_pixel_var(out, cs, atest_round, 0);
}

/* XL_VAR_WDEPTH: the fragment writes its depth, w / zmax (w interpolated perspective-correct: the true w of the
 * pixel; P.zrange.z = 1 / zmax), clamped to [0, 1]. */
int xl_emit_pixel_var(XlText *out, const XlCombState *cs, int atest_round, unsigned var)
{
    int wdepth = (var & XL_VAR_WDEPTH) != 0, plain = (var & XL_VAR_PLAIN) != 0;
    int discard = plain || (var & XL_VAR_DISCARD), clip_full = !plain && (var & XL_VAR_CLIP_FULL);
    unsigned projected = (var >> XL_VAR_PROJECTED_SHIFT) & 0xF;
    unsigned q_one = plain ? 0 : (var >> XL_VAR_Q_ONE_SHIFT) & 0xF;
    emit_common(out);
    if (plain || (var & XL_VAR_BORDER))
        add(out,
        /* a 2D sample with the NV2A's border addressing: outside [0, 1] on a border axis
         * gives the stage's border colour */
        "static float4 xl_sample2(texture2d<float> tx, sampler sm, float2 uv, float4 cf, float4 edge) {\n"
        "    float4 c = tx.sample(sm, uv);\n"
        "    bool off = (cf.z != 0.0 && (uv.x < 0.0 || uv.x > 1.0)) || (cf.w != 0.0 && (uv.y < 0.0 || uv.y > 1.0));\n"
        "    return off ? edge : c;\n"
        "}\n");
    else
        add(out,
        "static float4 xl_sample2(texture2d<float> tx, sampler sm, float2 uv, float4, float4) {\n"
        "    return tx.sample(sm, uv);\n"
        "}\n");
    emit_combine(out, cs, plain);
    if (discard)
        emit_alpha_test(out, atest_round);
    if (clip_full)
        /* z / w < 0 or > 1 without the division, which costs more than the rest of a simple shader: for w > 0 the rounded
         * quotient is above 1 exactly when z > w, and below 0 when z < 0 unless it is under 2^-126, which the GPU makes 0 */
        add(out, "static bool xl_clip_full(float2 zw) {\n"
                 "    return zw.y > 0.0 && ((zw.x < 0.0 && zw.x <= zw.y * -0x1p-126) || zw.x > zw.y);\n"
                 "}\n");
    if (wdepth)
        add(out, "struct XlPixelOut { float4 c [[color(0)]]; float d [[depth(any)]]; };\n");
    if (xl_uses_bump(cs))
        add(out, "struct XlBumpParams { float4 mat[4]; float4 lum[4]; float4 conv[4]; };\n"
                 /* an unsigned-read byte (0..1) as the bump unit reads it: two's complement, max(v / 127, -1) */
                 "static float xl_s8(float x) { float v = x * 255.0; v = v >= 127.5 ? v - 256.0 : v; "
                 "return max(v / 127.0, -1.0); }\n");
    add(out, "fragment %s xl_pixel(XlPixelIn in [[stage_in]], constant XlPixelParams &P [[buffer(0)]]",
        wdepth ? "XlPixelOut" : "float4");
    if (xl_uses_bump(cs))
        add(out, ",\n        constant XlBumpParams &B [[buffer(1)]]");
    for (int t = 0; t < 4; t++) {
        int kind = xl_stage_kind(cs, t);
        if (kind == XL_SAMPLE_NONE)
            continue;
        add(out, ",\n        %s xtex%d [[texture(%d)]], sampler xsmp%d [[sampler(%d)]]",
            kind == XL_SAMPLE_CUBE ? "texturecube<float>" : "texture2d<float>", t, t, t, t);
    }
    add(out, ") {\n");
    add(out, "    float4 tc[4] = { in.tc0, in.tc1, in.tc2, in.tc3 };\n");
    add(out, "    float4 st[4] = { float4(0.0), float4(0.0), float4(0.0), float4(0.0) };\n");
    for (int t = 0; t < 4; t++) {
        unsigned m = xl_stage_mode(cs, t);
        /* PROJECT2D (1) and PROJECT3D (2) divide by q; a PROJECT3D stage samples its texture as 2D (s/q, t/q):
         * volume textures are not emulated */
        if ((m == 1 || m == 2) && ((projected >> t) & 1))
            add(out,
                "    { float2 uv = tc[%d].w > 0.0 ? tc[%d].xy / tc[%d].w : float2(-1.0);   // q <= 0: behind the projector\n"
                "      st[%d] = xl_sample2(xtex%d, xsmp%d, uv * P.coord[%d].xy, P.coord[%d], P.edge[%d]); }\n",
                t, t, t, t, t, t, t, t, t);
        else if ((m == 1 || m == 2) && !((q_one >> t) & 1))
            add(out,
                "    { float2 uv = abs(tc[%d].w) > 1e-8 ? tc[%d].xy / tc[%d].w : tc[%d].xy;\n"
                "      st[%d] = xl_sample2(xtex%d, xsmp%d, uv * P.coord[%d].xy, P.coord[%d], P.edge[%d]); }\n",
                t, t, t, t, t, t, t, t, t, t);
        else if (xl_stage_bump(cs, t)) {
            /* the source stage's (du, dv) = its blue and green, signed when the texture's channels are (decoded so),
             * turned by the stage's 2x2 matrix and added to the stage's coordinates; _LUMINANCE scales the result's
             * colour by the source's red (luminance) * scale + offset, clamped to [0, 1] */
            int src = dependent_source(cs, t);
            add(out,
                "    { float4 s = st[%d];\n"
                "      float2 e = float2(B.conv[%d].x != 0.0 ? xl_s8(s.b) : s.b, B.conv[%d].y != 0.0 ? xl_s8(s.g) : s.g);\n"
                "      float2 d = float2(B.mat[%d].x * e.x + B.mat[%d].z * e.y, B.mat[%d].y * e.x + B.mat[%d].w * e.y);\n"
                "      st[%d] = xl_sample2(xtex%d, xsmp%d, (tc[%d].xy + d) * P.coord[%d].xy, P.coord[%d], P.edge[%d]);\n",
                src, t, t, t, t, t, t, t, t, t, t, t, t, t);
            if (m == 7)
                add(out, "      float l = B.conv[%d].z != 0.0 && s.r < 0.0 ? (s.r * 127.0 + 256.0) / 255.0 : "
                         "(B.conv[%d].z != 0.0 ? s.r * 127.0 / 255.0 : s.r);\n"
                         "      st[%d].rgb *= saturate(l * B.lum[%d].x + B.lum[%d].y);\n", t, t, t, t, t);
            add(out, "    }\n");
        }
        else if (m == 1 || m == 2 || plain_2d_mode(m))
            add(out, "    st[%d] = xl_sample2(xtex%d, xsmp%d, tc[%d].xy * P.coord[%d].xy, P.coord[%d], P.edge[%d]);\n",
                t, t, t, t, t, t, t);
        else if (m == 3)
            add(out, "    st[%d] = xtex%d.sample(xsmp%d, tc[%d].xyz);\n", t, t, t, t);
        else if (m == 4)
            add(out, "    st[%d] = saturate(tc[%d]);\n", t, t);
        else if (m == 5)
            add(out, "    if (any(tc[%d] < 0.0)) discard_fragment();\n", t);
        else if ((m == 15 || m == 16) && t > 0) {
            int src = dependent_source(cs, t);
            add(out, "    st[%d] = xl_sample2(xtex%d, xsmp%d, %s, P.coord[%d], P.edge[%d]);\n", t, t, t,
                m == 15 ? (src == 0 ? "st[0].ar" : src == 1 ? "st[1].ar" : "st[2].ar")
                        : (src == 0 ? "st[0].gb" : src == 1 ? "st[1].gb" : "st[2].gb"),
                t, t);
        }
    }
    add(out,
        "    float4 c = xl_combine(st, in.col0, in.col1, in.fogv, P);\n");
    if (clip_full)
        add(out, "    if (xl_clip_full(in.zw)) discard_fragment();\n");
    else if (discard)
        add(out,
        "    if (P.test.z != 0.0 && in.zw.y > 0.0) {\n"
        "        float z = in.zw.x / in.zw.y;\n"
        "        if (z < P.zrange.x || z > P.zrange.y) discard_fragment();\n"
        "    }\n");
    if (discard)
        add(out, "    if (!xl_alpha_pass(c.a, P)) discard_fragment();\n");
    if (cold_nonce)
        add(out, "    if (P.test.w == %u.0) c = float4(0.0);\n", cold_nonce);     /* no discard: the variant decides that */
    add(out,
        "%s"
        "}\n", wdepth ? "    XlPixelOut r;\n    r.c = c;\n    r.d = saturate(in.zw.y * P.zrange.z);\n    return r;\n"
                       : "    return c;\n");
    return !out->oom;
}
