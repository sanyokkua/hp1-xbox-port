// SPDX-License-Identifier: MIT
/*
 * NV2A transform programs: decode, CPU interpreter, culling slice. See nv2a_vsh.h.
 *
 * Arithmetic is float32, one rounding per multiply and per add (no fused
 * multiply-add), so the culling slice and the interpreter give bit-equal
 * positions for the same inputs.
 *
 * Op rules (the interpreter and the culling evaluator share them; the real
 * NV2A's rounding of RCP/RCC and its RSQ(0) are not verified):
 *   division by zero in RCP, RCC, RSQ gives NV2A_VSH_BIG; RCC clamps |1/x| to
 *   [NV2A_VSH_SMALL, NV2A_VSH_BIG] keeping the sign; LOG(0) = (-BIG, 1, -BIG, 1);
 *   LIT clamps the power to +-127.996; ARL a0 = floor(x + 0.001).
 */
#include "nv2a_vsh.h"

#include <math.h>
#include <string.h>

#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

static uint32_t field(uint32_t w, int lo, int n)
{
    return (w >> lo) & ((1u << n) - 1u);
}

static void set_src(Nv2aVshSrc *s, uint32_t mux, uint32_t temp, uint32_t neg, uint32_t swz)
{
    int k;
    s->mux = (uint8_t)mux;
    s->temp = (uint8_t)temp;
    s->neg = (uint8_t)neg;
    for (k = 0; k < 4; k++)
        s->sw[k] = (uint8_t)((swz >> (6 - 2 * k)) & 3u);
}

void nv2a_vsh_decode(const uint32_t w[4], Nv2aVshIns *o)
{
    o->ilu = (uint8_t)field(w[1], 25, 3);
    o->mac = (uint8_t)field(w[1], 21, 4);
    o->cindex = (uint8_t)field(w[1], 13, 8);
    o->input = (uint8_t)field(w[1], 9, 4);
    set_src(&o->s[0], field(w[2], 26, 2), field(w[2], 28, 4), field(w[1], 8, 1), field(w[1], 0, 8));
    set_src(&o->s[1], field(w[2], 11, 2), field(w[2], 13, 4), field(w[2], 25, 1), field(w[2], 17, 8));
    set_src(&o->s[2], field(w[3], 28, 2), (field(w[2], 0, 2) << 2) | field(w[3], 30, 2),
            field(w[2], 10, 1), field(w[2], 2, 8));
    o->mac_mask = (uint8_t)field(w[3], 24, 4);
    o->dest = (uint8_t)field(w[3], 20, 4);
    o->ilu_mask = (uint8_t)field(w[3], 16, 4);
    o->out_mask = (uint8_t)field(w[3], 12, 4);
    o->out_file = (uint8_t)field(w[3], 11, 1);
    o->out_addr = (uint8_t)field(w[3], 3, 8);
    o->out_ilu = (uint8_t)field(w[3], 2, 1);
    o->rel = (uint8_t)field(w[3], 1, 1);
    o->final = (uint8_t)field(w[3], 0, 1);
}

/* ---- execution ---- */

static const float k_zero[4];

static void read_src(const Nv2aVshIns *in, int k, const Nv2aVshRegs *R, const float (*v)[4],
                     const float (*c)[4], float out[4])
{
    const Nv2aVshSrc *s = &in->s[k];
    const float *b = k_zero;
    int i;

    if (s->mux == 1 && s->temp < NV2A_VSH_TEMPS) {
        b = R->r[s->temp];
    } else if (s->mux == 2) {
        b = v[in->input];
    } else if (s->mux == 3) {
        int idx = (int)in->cindex + (in->rel ? R->a0 : 0);
        if (idx >= 0 && idx < NV2A_VSH_CONSTS)
            b = c[idx];
    }
    for (i = 0; i < 4; i++)
        out[i] = s->neg ? -b[s->sw[i]] : b[s->sw[i]];
}

static float dot3(const float a[4], const float b[4])
{
    float d = a[0] * b[0];
    d = d + a[1] * b[1];
    d = d + a[2] * b[2];
    return d;
}

static float rcp_rule(float x)
{
    return x == 0.0f ? NV2A_VSH_BIG : 1.0f / x;
}

static float rcc_rule(float x)
{
    float y = rcp_rule(x), m = fabsf(y);
    if (m < NV2A_VSH_SMALL) m = NV2A_VSH_SMALL;
    if (m > NV2A_VSH_BIG) m = NV2A_VSH_BIG;
    return y < 0.0f ? -m : m;
}

static void splat(float r[4], float x)
{
    r[0] = r[1] = r[2] = r[3] = x;
}

/* One instruction. `ilu_x` (optional) receives the ILU's scalar input. */
static void step(const Nv2aVshIns *in, Nv2aVshRegs *R, const float (*v)[4], float (*c)[4],
                 int *cwrote, float *ilu_x)
{
    float A[4], B[4], C[4], m[4] = { 0, 0, 0, 0 }, l[4] = { 0, 0, 0, 0 };
    int k;

    read_src(in, 0, R, v, (const float (*)[4])c, A);
    read_src(in, 1, R, v, (const float (*)[4])c, B);
    read_src(in, 2, R, v, (const float (*)[4])c, C);

    switch (in->mac) {
    case VSH_MOV: memcpy(m, A, sizeof m); break;
    case VSH_MUL: for (k = 0; k < 4; k++) m[k] = A[k] * B[k]; break;
    case VSH_ADD: for (k = 0; k < 4; k++) m[k] = A[k] + C[k]; break;
    case VSH_MAD:
        for (k = 0; k < 4; k++) {
            float t = A[k] * B[k];
            m[k] = t + C[k];
        }
        break;
    case VSH_DP3: splat(m, dot3(A, B)); break;
    case VSH_DPH: splat(m, dot3(A, B) + B[3]); break;
    case VSH_DP4: splat(m, dot3(A, B) + A[3] * B[3]); break;
    case VSH_DST: m[0] = 1.0f; m[1] = A[1] * B[1]; m[2] = A[2]; m[3] = B[3]; break;
    case VSH_MIN: for (k = 0; k < 4; k++) m[k] = A[k] < B[k] ? A[k] : B[k]; break;
    case VSH_MAX: for (k = 0; k < 4; k++) m[k] = A[k] > B[k] ? A[k] : B[k]; break;
    case VSH_SLT: for (k = 0; k < 4; k++) m[k] = A[k] < B[k] ? 1.0f : 0.0f; break;
    case VSH_SGE: for (k = 0; k < 4; k++) m[k] = A[k] >= B[k] ? 1.0f : 0.0f; break;
    case VSH_ARL: {
        float f = floorf(A[0] + 0.001f);
        R->a0 = f != f ? 0 : f < -1024.0f ? -1024 : f > 1024.0f ? 1024 : (int)f;
        break;
    }
    default: break;
    }

    if (ilu_x)
        *ilu_x = C[0];
    switch (in->ilu) {
    case VSH_IMOV: memcpy(l, C, sizeof l); break;
    case VSH_RCP: splat(l, rcp_rule(C[0])); break;
    case VSH_RCC: splat(l, rcc_rule(C[0])); break;
    case VSH_RSQ: {
        float a = fabsf(C[0]);
        splat(l, a == 0.0f ? NV2A_VSH_BIG : 1.0f / sqrtf(a));
        break;
    }
    case VSH_EXP: {
        float f = floorf(C[0]);
        l[0] = exp2f(f); l[1] = C[0] - f; l[2] = exp2f(C[0]); l[3] = 1.0f;
        break;
    }
    case VSH_LOG: {
        float a = fabsf(C[0]);
        if (a == 0.0f) {
            l[0] = -NV2A_VSH_BIG; l[1] = 1.0f; l[2] = -NV2A_VSH_BIG; l[3] = 1.0f;
        } else {
            float e = floorf(log2f(a));
            l[0] = e; l[1] = a / exp2f(e); l[2] = log2f(a); l[3] = 1.0f;
        }
        break;
    }
    case VSH_LIT: {
        float lx = C[0] > 0.0f ? C[0] : 0.0f, ly = C[1] > 0.0f ? C[1] : 0.0f;
        float p = C[3] < -127.996f ? -127.996f : C[3] > 127.996f ? 127.996f : C[3];
        l[0] = 1.0f; l[1] = lx;
        l[2] = (lx > 0.0f && ly > 0.0f) ? exp2f(p * log2f(ly)) : 0.0f;
        l[3] = 1.0f;
        break;
    }
    default: break;
    }

    if (in->mac && in->mac != VSH_ARL && in->dest < NV2A_VSH_TEMPS)
        for (k = 0; k < 4; k++)
            if (in->mac_mask & (8 >> k))
                R->r[in->dest][k] = m[k];
    if (in->ilu) {
        uint32_t t = in->mac ? 1u : in->dest;
        if (t < NV2A_VSH_TEMPS)
            for (k = 0; k < 4; k++)
                if (in->ilu_mask & (8 >> k))
                    R->r[t][k] = l[k];
    }
    if (in->out_mask && (in->out_ilu || in->mac != VSH_ARL)) {
        const float *src = in->out_ilu ? l : m;
        float *dst = NULL;
        if (in->out_file) {
            if (in->out_addr == 0)
                dst = R->r[NV2A_VSH_OPOS];
            else if (in->out_addr < NV2A_VSH_OUTPUTS)
                dst = R->o[in->out_addr];
        } else {
            int idx = (int)in->out_addr + (in->rel ? R->a0 : 0);
            if (idx >= 0 && idx < NV2A_VSH_CONSTS) {
                dst = c[idx];
                if (cwrote)
                    *cwrote = 1;
            }
        }
        if (dst)
            for (k = 0; k < 4; k++)
                if (in->out_mask & (8 >> k))
                    dst[k] = src[k];
    }
}

static void regs_init(Nv2aVshRegs *R)
{
    memset(R, 0, sizeof *R);
    R->o[NV2A_VSH_OD0][3] = 1.0f;
    R->o[NV2A_VSH_OT0][3] = 1.0f;
}

int nv2a_vsh_run(const uint32_t (*prog)[4], uint32_t start, const float (*in)[4],
                 float (*c)[4], Nv2aVshResult *out)
{
    Nv2aVshRegs R;
    uint32_t s;
    int cw = 0;
    const float *p;

    regs_init(&R);
    for (s = start; s < NV2A_VSH_SLOTS; s++) {
        Nv2aVshIns ins;
        nv2a_vsh_decode(prog[s], &ins);
        step(&ins, &R, in, c, &cw, NULL);
        if (ins.final)
            break;
    }
    memcpy(out->pos, R.r[NV2A_VSH_OPOS], sizeof out->pos);
    memcpy(out->d0, R.o[NV2A_VSH_OD0], sizeof out->d0);
    memcpy(out->t0, R.o[NV2A_VSH_OT0], sizeof out->t0);
    p = out->pos;
    out->usable = fabsf(p[3]) > 1e-6f && isfinite(p[0]) && isfinite(p[1]) && isfinite(p[3]);
    return cw;
}

/* ---- the oPos slice ----
 *
 * Liveness is a bit set: temp t component k is bit 4t + k (R12 = oPos), a0 is
 * bit 52. A program is decoded to FINAL; walking backwards from oPos.x, .y, .w,
 * an instruction is kept when one of its units writes a live component; its
 * writes are then killed and the components its needed units read become live.
 * The kept instructions are typed forwards (below). */

#define LIVE_A0 (1ull << 52)

/* A write mask has x in bit 3 and w in bit 0; liveness has x in the low bit. */
static const uint8_t k_mask_to_comps[16] = {
    0x0, 0x8, 0x4, 0xC, 0x2, 0xA, 0x6, 0xE, 0x1, 0x9, 0x5, 0xD, 0x3, 0xB, 0x7, 0xF
};

static uint64_t mask_bits(uint32_t reg, uint32_t mask)
{
    return reg < NV2A_VSH_TEMPS ? (uint64_t)k_mask_to_comps[mask & 15u] << (4u * reg) : 0;
}

static uint64_t mac_writes(const Nv2aVshIns *in)
{
    uint64_t w = 0;
    if (!in->mac || in->mac == VSH_ARL)
        return 0;
    w |= mask_bits(in->dest, in->mac_mask);
    if (in->out_mask && in->out_file && in->out_addr == 0 && !in->out_ilu)
        w |= mask_bits(NV2A_VSH_OPOS, in->out_mask);
    return w;
}

static uint64_t ilu_writes(const Nv2aVshIns *in)
{
    uint64_t w = 0;
    if (!in->ilu)
        return 0;
    w |= mask_bits(in->mac ? 1u : in->dest, in->ilu_mask);
    if (in->out_mask && in->out_file && in->out_addr == 0 && in->out_ilu)
        w |= mask_bits(NV2A_VSH_OPOS, in->out_mask);
    return w;
}

/* Components (bit k = component k) among the live written bits. */
static uint32_t comps_of(uint64_t bits)
{
    uint32_t c = 0;
    int b;
    for (b = 0; b < 52; b++)
        if (bits & (1ull << b))
            c |= 1u << (b & 3);
    return c;
}

static uint64_t src_reads(const Nv2aVshIns *in, int k, uint32_t comps)
{
    const Nv2aVshSrc *s = &in->s[k];
    uint64_t r = 0;
    int j;
    if (!comps)
        return 0;
    if (s->mux == 1 && s->temp < NV2A_VSH_TEMPS) {
        for (j = 0; j < 4; j++)
            if (comps & (1u << j))
                r |= 1ull << (4 * s->temp + s->sw[j]);
    } else if (s->mux == 3 && in->rel) {
        r |= LIVE_A0;
    }
    return r;
}

static uint64_t mac_reads(const Nv2aVshIns *in, uint32_t need)
{
    switch (in->mac) {
    case VSH_MOV: return src_reads(in, 0, need);
    case VSH_MUL: case VSH_MIN: case VSH_MAX: case VSH_SLT: case VSH_SGE:
        return src_reads(in, 0, need) | src_reads(in, 1, need);
    case VSH_ADD: return src_reads(in, 0, need) | src_reads(in, 2, need);
    case VSH_MAD: return src_reads(in, 0, need) | src_reads(in, 1, need) | src_reads(in, 2, need);
    case VSH_DP3: return need ? src_reads(in, 0, 7) | src_reads(in, 1, 7) : 0;
    case VSH_DPH: return need ? src_reads(in, 0, 7) | src_reads(in, 1, 15) : 0;
    case VSH_DP4: return need ? src_reads(in, 0, 15) | src_reads(in, 1, 15) : 0;
    case VSH_DST:
        return src_reads(in, 0, need & 6) | src_reads(in, 1, need & 10);
    case VSH_ARL: return src_reads(in, 0, need ? 1 : 0);
    default: return 0;
    }
}

static uint64_t ilu_reads(const Nv2aVshIns *in, uint32_t need)
{
    if (!need)
        return 0;
    switch (in->ilu) {
    case VSH_IMOV: return src_reads(in, 2, need);
    case VSH_LIT: return src_reads(in, 2, 1 | 2 | 8);
    default: return src_reads(in, 2, 1);
    }
}

/* The type of a value over a batch, as a function of the position p: a
 * numerator that is constant (deg 0) or affine (deg 1) in p, optionally over
 * the denominator D of one kept RCP/RCC (D itself affine in p), or `any`.
 * All-zero is "constant", the state of every temp before the program runs. */
typedef Nv2aVshType VType;

static const VType VT_ANY = { 1, 0, 0, 0 };
static const VType VT_AFFINE = { 0, 1, 0, 0 };

static int vt_const(VType t) { return !t.any && !t.deg && !t.has_den; }
static int vt_affine(VType t) { return !t.any && t.deg == 1 && !t.has_den; }

static VType vt_over(uint32_t den)
{
    VType t = { 0, 0, 1, (uint8_t)den };
    return t;
}

/* a + b: bring both over the shared denominator first. */
static VType vt_add(VType a, VType b)
{
    VType r = { 0, 0, 0, 0 };
    unsigned da = a.deg, db = b.deg;

    if (a.any || b.any || (a.has_den && b.has_den && a.den != b.den))
        return VT_ANY;
    if (a.has_den != b.has_den) {        /* x + n/D = (x*D + n)/D */
        if (a.has_den) db++; else da++;
        r.has_den = 1;
        r.den = a.has_den ? a.den : b.den;
    } else if (a.has_den) {
        r.has_den = 1;
        r.den = a.den;
    }
    r.deg = (uint8_t)(da > db ? da : db);
    return r.deg > 1 ? VT_ANY : r;
}

/* a * b: degrees add; a second denominator is never linear-fractional. */
static VType vt_mul(VType a, VType b)
{
    VType r = { 0, 0, 0, 0 };

    if (a.any || b.any || (a.has_den && b.has_den))
        return VT_ANY;
    r.deg = (uint8_t)(a.deg + b.deg);
    r.has_den = (uint8_t)(a.has_den | b.has_den);
    r.den = a.has_den ? a.den : b.den;
    return r.deg > 1 ? VT_ANY : r;
}

static VType vt_const_or_any(int is_const)
{
    VType k = { 0, 0, 0, 0 };
    return is_const ? k : VT_ANY;
}

typedef struct {
    VType r[NV2A_VSH_TEMPS][4];
    int a0_const;
} Types;

static void src_types(const Nv2aVshIns *in, int k, const Types *T, VType out[4])
{
    const Nv2aVshSrc *s = &in->s[k];
    int j;
    for (j = 0; j < 4; j++) {
        if (s->mux == 1)
            out[j] = s->temp < NV2A_VSH_TEMPS ? T->r[s->temp][s->sw[j]] : vt_const_or_any(1);
        else if (s->mux == 2)
            out[j] = in->input == 0 ? VT_AFFINE : VT_ANY;
        else
            out[j] = vt_const_or_any(s->mux != 3 || !in->rel || T->a0_const);
    }
}

static void type_step(const Nv2aVshIns *in, int kept_index, Types *T)
{
    VType A[4], B[4], C[4], m[4], l[4], d;
    int k;

    memset(m, 0, sizeof m);
    memset(l, 0, sizeof l);
    src_types(in, 0, T, A);
    src_types(in, 1, T, B);
    src_types(in, 2, T, C);
    switch (in->mac) {
    case VSH_MOV: memcpy(m, A, sizeof m); break;
    case VSH_MUL: for (k = 0; k < 4; k++) m[k] = vt_mul(A[k], B[k]); break;
    case VSH_ADD: for (k = 0; k < 4; k++) m[k] = vt_add(A[k], C[k]); break;
    case VSH_MAD: for (k = 0; k < 4; k++) m[k] = vt_add(vt_mul(A[k], B[k]), C[k]); break;
    case VSH_DP3: case VSH_DPH: case VSH_DP4:
        d = vt_add(vt_add(vt_mul(A[0], B[0]), vt_mul(A[1], B[1])), vt_mul(A[2], B[2]));
        if (in->mac == VSH_DPH) d = vt_add(d, B[3]);
        if (in->mac == VSH_DP4) d = vt_add(d, vt_mul(A[3], B[3]));
        m[0] = m[1] = m[2] = m[3] = d;
        break;
    case VSH_DST: m[1] = vt_mul(A[1], B[1]); m[2] = A[2]; m[3] = B[3]; break;
    case VSH_MIN: case VSH_MAX: case VSH_SLT: case VSH_SGE:
        for (k = 0; k < 4; k++) m[k] = vt_const_or_any(vt_const(A[k]) && vt_const(B[k]));
        break;
    case VSH_ARL: T->a0_const = vt_const(A[0]); break;
    default: break;
    }
    if (in->ilu == VSH_IMOV) {
        memcpy(l, C, sizeof l);
    } else if (in->ilu) {
        if (in->ilu == VSH_RCP || in->ilu == VSH_RCC)
            d = vt_const(C[0]) ? C[0] : vt_affine(C[0]) ? vt_over((uint32_t)kept_index) : VT_ANY;
        else if (in->ilu == VSH_LIT)
            d = vt_const_or_any(vt_const(C[0]) && vt_const(C[1]) && vt_const(C[3]));
        else
            d = vt_const_or_any(vt_const(C[0]));
        l[0] = l[1] = l[2] = l[3] = d;
    }
    if (in->mac && in->mac != VSH_ARL && in->dest < NV2A_VSH_TEMPS)
        for (k = 0; k < 4; k++)
            if (in->mac_mask & (8 >> k))
                T->r[in->dest][k] = m[k];
    if (in->ilu) {
        uint32_t t = in->mac ? 1u : in->dest;
        if (t < NV2A_VSH_TEMPS)
            for (k = 0; k < 4; k++)
                if (in->ilu_mask & (8 >> k))
                    T->r[t][k] = l[k];
    }
    if (in->out_mask && in->out_file && in->out_addr == 0 && (in->out_ilu || in->mac != VSH_ARL))
        for (k = 0; k < 4; k++)
            if (in->out_mask & (8 >> k))
                T->r[NV2A_VSH_OPOS][k] = in->out_ilu ? l[k] : m[k];
}

static int is_ident_xy(const Nv2aVshSrc *s)
{
    return !s->neg && s->sw[0] == 0 && s->sw[1] == 1;
}

static int is_ident(const Nv2aVshSrc *s)
{
    return is_ident_xy(s) && s->sw[2] == 2 && s->sw[3] == 3;
}

static int one_bit(uint64_t b)
{
    return b && !(b & (b - 1));
}

static int bit_index(uint64_t b)
{
    int i = 0;
    while (!(b & 1)) { b >>= 1; i++; }
    return i;
}

/* oPos.xy written (z allowed, w not), nothing else. */
static int writes_opos_xy(const Nv2aVshIns *in)
{
    uint64_t w = mac_writes(in) | ilu_writes(in);
    uint64_t opos = mask_bits(NV2A_VSH_OPOS, 15);
    return (w & ~opos) == 0 && (w & mask_bits(NV2A_VSH_OPOS, 8 | 4)) == mask_bits(NV2A_VSH_OPOS, 8 | 4)
        && !(w & mask_bits(NV2A_VSH_OPOS, 1)) && (!in->out_mask || in->out_file);
}

static void find_fast_form(Nv2aVshSlice *sl)
{
    const Nv2aVshIns *I = sl->ins;
    uint32_t rows[4] = { 0, 0, 0, 0 }, seen = 0, t, comp;
    int i;

    sl->fast = 0;
    if (sl->n != 6)
        return;
    for (i = 0; i < 3; i++) {
        uint64_t w = mac_writes(&I[i]) | ilu_writes(&I[i]);
        int b;
        if (I[i].mac != VSH_DP4 || I[i].ilu || I[i].s[0].mux != 2 || I[i].input != 0
            || !is_ident(&I[i].s[0]) || I[i].s[1].mux != 3 || I[i].rel || !is_ident(&I[i].s[1])
            || !one_bit(w) || (I[i].out_mask && !I[i].out_file))
            return;
        b = bit_index(w);
        if (b / 4 != NV2A_VSH_OPOS || b % 4 == 2 || (seen & (1u << (b % 4))))
            return;
        seen |= 1u << (b % 4);
        rows[b % 4] = I[i].cindex;
    }
    /* reciprocal of oPos.w into one temp component */
    if (I[3].mac || (I[3].ilu != VSH_RCP && I[3].ilu != VSH_RCC) || I[3].s[2].mux != 1
        || I[3].s[2].temp != NV2A_VSH_OPOS || I[3].s[2].sw[0] != 3 || I[3].s[2].neg
        || I[3].out_mask || !one_bit(I[3].ilu_mask) || I[3].dest >= NV2A_VSH_OPOS)
        return;
    t = I[3].dest;
    comp = (uint32_t)(3 - bit_index(I[3].ilu_mask));
    /* oPos.xy *= c[scale].xy */
    if (I[4].mac != VSH_MUL || I[4].ilu || I[4].s[0].mux != 1 || I[4].s[0].temp != NV2A_VSH_OPOS
        || !is_ident_xy(&I[4].s[0]) || I[4].s[1].mux != 3 || I[4].rel || !is_ident_xy(&I[4].s[1])
        || !writes_opos_xy(&I[4]))
        return;
    /* oPos.xy = oPos.xy * r + c[offset].xy */
    if (I[5].mac != VSH_MAD || I[5].ilu || I[5].s[0].mux != 1 || I[5].s[0].temp != NV2A_VSH_OPOS
        || !is_ident_xy(&I[5].s[0]) || I[5].s[1].mux != 1 || I[5].s[1].temp != t || I[5].s[1].neg
        || I[5].s[1].sw[0] != comp || I[5].s[1].sw[1] != comp || I[5].s[2].mux != 3 || I[5].rel
        || !is_ident_xy(&I[5].s[2]) || !writes_opos_xy(&I[5]))
        return;
    /* The fast evaluator indexes c[] directly; the checked one reads an index past the file as zero. */
    if (rows[0] >= NV2A_VSH_CONSTS || rows[1] >= NV2A_VSH_CONSTS || rows[3] >= NV2A_VSH_CONSTS
        || I[4].cindex >= NV2A_VSH_CONSTS || I[5].cindex >= NV2A_VSH_CONSTS)
        return;
    sl->fast = 1;
    sl->fast_rcc = I[3].ilu == VSH_RCC;
    sl->c_x = rows[0];
    sl->c_y = rows[1];
    sl->c_w = rows[3];
    sl->c_scale = I[4].cindex;
    sl->c_off = I[5].cindex;
}

void nv2a_vsh_slice(const uint32_t (*prog)[4], uint32_t start, Nv2aVshSlice *out)
{
    Nv2aVshIns all[NV2A_VSH_SLOTS];
    uint8_t keep[NV2A_VSH_SLOTS];
    uint32_t n = 0, s, i;
    int found_final = 0;
    uint64_t live;
    Types T;

    memset(out, 0, sizeof *out);
    out->den = -1;
    out->tx = out->ty = out->tw = VT_ANY;
    for (s = start; s < NV2A_VSH_SLOTS; s++) {
        nv2a_vsh_decode(prog[s], &all[n]);
        if (all[n].out_mask && !all[n].out_file) {
            out->why = "writes constants";
            return;
        }
        if (all[n++].final) {
            found_final = 1;
            break;
        }
    }
    if (!found_final) {
        out->why = "no FINAL";
        return;
    }

    live = mask_bits(NV2A_VSH_OPOS, 8 | 4 | 1);
    for (i = n; i-- > 0; ) {
        const Nv2aVshIns *in = &all[i];
        uint64_t mw = mac_writes(in), iw = ilu_writes(in);
        uint32_t mneed = comps_of(mw & live), ineed = comps_of(iw & live);
        int a0need = in->mac == VSH_ARL && (live & LIVE_A0);

        keep[i] = (uint8_t)(mneed || ineed || a0need);
        if (!keep[i])
            continue;
        live &= ~(mw | iw);
        if (in->mac == VSH_ARL)
            live &= ~LIVE_A0;
        live |= mac_reads(in, a0need ? 1 : mneed) | ilu_reads(in, ineed);
    }

    for (i = 0; i < n; i++) {
        if (!keep[i])
            continue;
        if (out->n >= NV2A_VSH_SLICE_MAX) {
            out->why = "slice too long";
            out->n = 0;
            return;
        }
        out->ins[out->n++] = all[i];
    }

    memset(&T, 0, sizeof T);           /* every temp starts as constant 0 */
    T.a0_const = 1;
    for (i = 0; i < out->n; i++)
        type_step(&out->ins[i], (int)i, &T);
    out->tx = T.r[NV2A_VSH_OPOS][0];
    out->ty = T.r[NV2A_VSH_OPOS][1];
    out->tw = T.r[NV2A_VSH_OPOS][3];
    /* w must be affine (no denominator); x and y may share one denominator */
    if (out->tw.any || out->tw.has_den || out->tx.any || out->ty.any
        || (out->tx.has_den && out->ty.has_den && out->tx.den != out->ty.den)) {
        out->why = "oPos type";
        return;
    }
    out->den = out->tx.has_den ? out->tx.den : out->ty.has_den ? out->ty.den : -1;
    out->eligible = 1;
    out->why = "";
    find_fast_form(out);
}

static int den_ok(float d, int rcc)
{
    float a = fabsf(d);
    /* RCC's clamp would bend 1/d away from a linear-fractional function. */
    return a > 1e-12f && (!rcc || a <= 1e18f);
}

static float dot4(const float p[4], const float c[4])
{
    float d = p[0] * c[0];
    d = d + p[1] * c[1];
    d = d + p[2] * c[2];
    d = d + p[3] * c[3];
    return d;
}

int nv2a_vsh_slice_eval(const Nv2aVshSlice *sl, const float (*c)[4], const float p[3],
                        float *x, float *y, float *den)
{
    float in[16][4];
    float px, py, pw, d = 1.0f;

    if (sl->fast) {
        float p4[4] = { p[0], p[1], p[2], 1.0f }, r, t;
        pw = dot4(p4, c[sl->c_w]);
        if (!(pw > 1e-6f) || !isfinite(pw) || !den_ok(pw, sl->fast_rcc))
            return 0;
        r = sl->fast_rcc ? rcc_rule(pw) : rcp_rule(pw);
        t = dot4(p4, c[sl->c_x]) * c[sl->c_scale][0];
        t = t * r;
        px = t + c[sl->c_off][0];
        t = dot4(p4, c[sl->c_y]) * c[sl->c_scale][1];
        t = t * r;
        py = t + c[sl->c_off][1];
        d = pw;
    } else {
        Nv2aVshRegs R;
        uint32_t i;
        memset(in, 0, sizeof in);
        in[0][0] = p[0]; in[0][1] = p[1]; in[0][2] = p[2]; in[0][3] = 1.0f;
        regs_init(&R);
        for (i = 0; i < sl->n; i++)
            step(&sl->ins[i], &R, (const float (*)[4])in, (float (*)[4])c, NULL,
                 (int)i == sl->den ? &d : NULL);
        px = R.r[NV2A_VSH_OPOS][0];
        py = R.r[NV2A_VSH_OPOS][1];
        pw = R.r[NV2A_VSH_OPOS][3];
        if (!(pw > 1e-6f) || !isfinite(pw))
            return 0;
        if (sl->den >= 0 && !den_ok(d, sl->ins[sl->den].ilu == VSH_RCC))
            return 0;
    }
    if (!isfinite(px) || !isfinite(py))
        return 0;
    *x = px;
    *y = py;
    *den = d;
    return 1;
}

uint64_t nv2a_vsh_hash(const uint32_t (*prog)[4], uint32_t start)
{
    uint64_t h = 1469598103934665603ull;
    uint32_t s;
    int w, b;
    for (s = start; s < NV2A_VSH_SLOTS; s++) {
        for (w = 1; w < 4; w++)
            for (b = 0; b < 4; b++) {
                h ^= (prog[s][w] >> (8 * b)) & 0xFFu;
                h *= 1099511628211ull;
            }
        if (prog[s][3] & 1u)
            break;
    }
    return h ^ start;
}
