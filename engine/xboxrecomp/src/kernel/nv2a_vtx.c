// SPDX-License-Identifier: MIT
/* Vertex helpers of the pushbuffer executor. See nv2a_vtx.h. */
#include "nv2a_vtx.h"

#include <math.h>
#include <string.h>

#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

static int16_t rd_s16(const uint8_t *p)
{
    int16_t v;
    memcpy(&v, p, 2);
    return v;
}

/* Sign-extend the low `bits` bits of v. */
static int32_t sext(uint32_t v, int bits)
{
    uint32_t m = 1u << (bits - 1);
    v &= (1u << bits) - 1u;
    return (int32_t)(v ^ m) - (int32_t)m;
}

int nv2a_attr_decode(uint32_t type, uint32_t size, const uint8_t *p, float out[4])
{
    uint32_t n = size < 4 ? size : 4, i;

    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    switch (type) {
    case NV2A_T_D3DCOLOR:                   /* dword 0xAARRGGBB: bytes B, G, R, A */
        out[0] = p[2] / 255.0f;
        out[1] = p[1] / 255.0f;
        out[2] = p[0] / 255.0f;
        out[3] = p[3] / 255.0f;
        return 1;
    case NV2A_T_F:
        for (i = 0; i < n; i++)
            memcpy(&out[i], p + 4 * i, 4);
        return 1;
    case NV2A_T_UB:
        for (i = 0; i < n; i++)
            out[i] = p[i] / 255.0f;
        return 1;
    case NV2A_T_S1:
        for (i = 0; i < n; i++) {
            float c = rd_s16(p + 2 * i) / 32767.0f;
            out[i] = c < -1.0f ? -1.0f : c;
        }
        return 1;
    case NV2A_T_S32K:
        for (i = 0; i < n; i++)
            out[i] = (float)rd_s16(p + 2 * i);
        return 1;
    case NV2A_T_CMP: {
        uint32_t w;
        memcpy(&w, p, 4);
        out[0] = (float)sext(w, 11) / 1023.0f;
        out[1] = (float)sext(w >> 11, 11) / 1023.0f;
        out[2] = (float)sext(w >> 22, 10) / 511.0f;
        return 1;
    }
    default:
        return 0;
    }
}

uint32_t nv2a_attr_inline_bytes(uint32_t type, uint32_t size)
{
    switch (type) {
    case NV2A_T_D3DCOLOR: return 4;
    case NV2A_T_UB:       return size;
    case NV2A_T_S1:
    case NV2A_T_S32K:     return 2 * size;
    case NV2A_T_CMP:      return 4;
    default:              return 4 * size;
    }
}

int nv2a_vertex_data(uint32_t method, uint32_t param, float cur[16][4])
{
    float f;
    uint32_t off, a;

    memcpy(&f, &param, 4);
    if (method >= 0x1880 && method < 0x1900) {            /* 2F: + attr * 8 */
        off = method - 0x1880;
        a = off / 8;
        cur[a][(off % 8) / 4] = f;
        cur[a][2] = 0.0f;
        cur[a][3] = 1.0f;
        return 1;
    }
    if (method >= 0x1900 && method < 0x1940) {            /* 2S: + attr * 4 */
        a = (method - 0x1900) / 4;
        cur[a][0] = (float)(int16_t)(param & 0xFFFF);
        cur[a][1] = (float)(int16_t)(param >> 16);
        cur[a][2] = 0.0f;
        cur[a][3] = 1.0f;
        return 1;
    }
    if (method >= 0x1940 && method < 0x1980) {            /* 4UB: + attr * 4 */
        a = (method - 0x1940) / 4;
        for (off = 0; off < 4; off++)
            cur[a][off] = ((param >> (8 * off)) & 0xFF) / 255.0f;
        return 1;
    }
    if (method >= 0x1980 && method < 0x1A00) {            /* 4S: + attr * 8 */
        off = method - 0x1980;
        a = off / 8;
        cur[a][2 * ((off % 8) / 4)] = (float)(int16_t)(param & 0xFFFF);
        cur[a][2 * ((off % 8) / 4) + 1] = (float)(int16_t)(param >> 16);
        return 1;
    }
    if (method >= 0x1A00 && method < 0x1B00) {            /* 4F: + attr * 16 */
        off = method - 0x1A00;
        cur[off / 16][(off % 16) / 4] = f;
        return 1;
    }
    return 0;
}

int nv2a_attr_box(uint32_t type, uint32_t size, uint32_t stride, const uint8_t *base,
                  uint32_t n, float lo[3], float hi[3])
{
    uint32_t i, k, comps = size < 3 ? size : 3;

    if (!n || !size)
        return 0;
    if (type == NV2A_T_F) {
        if (size > 4)
            return 0;
        for (k = 0; k < 3; k++) {
            lo[k] = INFINITY;
            hi[k] = -INFINITY;
        }
        for (i = 0; i < n; i++) {
            const uint8_t *p = base + (size_t)i * stride;
            float v[4] = { 0, 0, 0, 1 };
            switch (size) {                  /* constant sizes: inlined loads, not a memcpy call per vertex */
            case 1: memcpy(v, p, 4); break;
            case 2: memcpy(v, p, 8); break;
            case 3: memcpy(v, p, 12); break;
            default: memcpy(v, p, 16); break;
            }
            if (size == 4 && v[3] != 1.0f)
                return 0;
            for (k = 0; k < comps; k++) {
                if (v[k] != v[k])
                    return 0;
                if (v[k] < lo[k]) lo[k] = v[k];
                if (v[k] > hi[k]) hi[k] = v[k];
            }
        }
    } else if (type == NV2A_T_S1 || type == NV2A_T_S32K) {
        int32_t mn[3] = { 32767, 32767, 32767 }, mx[3] = { -32768, -32768, -32768 };
        if (size > 3)
            return 0;
        for (i = 0; i < n; i++) {
            const uint8_t *p = base + (size_t)i * stride;
            for (k = 0; k < comps; k++) {
                int32_t v = rd_s16(p + 2 * k);
                if (v < mn[k]) mn[k] = v;
                if (v > mx[k]) mx[k] = v;
            }
        }
        for (k = 0; k < comps; k++) {
            if (type == NV2A_T_S1) {
                float a = mn[k] / 32767.0f, b = mx[k] / 32767.0f;
                lo[k] = a < -1.0f ? -1.0f : a;
                hi[k] = b < -1.0f ? -1.0f : b;
            } else {
                lo[k] = (float)mn[k];
                hi[k] = (float)mx[k];
            }
        }
    } else {
        return 0;
    }
    for (k = comps; k < 3; k++)
        lo[k] = hi[k] = 0.0f;
    for (k = 0; k < 3; k++)
        if (!isfinite(lo[k]) || !isfinite(hi[k]))
            return 0;
    return 1;
}

void nv2a_ff_clip(const float m[16], const float p[3], float clip[4])
{
    int i;
    for (i = 0; i < 4; i++) {
        float s = m[4 * i] * p[0];
        s = s + m[4 * i + 1] * p[1];
        s = s + m[4 * i + 2] * p[2];
        clip[i] = s + m[4 * i + 3];
    }
}

int nv2a_ff_screen(const float m[16], const float vp_off[4], float sx, float sy,
                   const float p[3], float *x, float *y)
{
    float c[4], px, py;
    nv2a_ff_clip(m, p, c);
    if (!(c[3] > 1e-6f))
        return 0;
    px = (c[0] / c[3] + vp_off[0]) * sx;
    py = (c[1] / c[3] + vp_off[1]) * sy;
    if (!isfinite(px) || !isfinite(py))
        return 0;
    *x = px;
    *y = py;
    return 1;
}

int nv2a_box_offscreen(float min_x, float max_x, float min_y, float max_y,
                       uint32_t clip_x, uint32_t clip_y, uint32_t clip_w, uint32_t clip_h)
{
    float x0 = (float)clip_x, y0 = (float)clip_y;
    float x1 = (float)clip_x + (float)clip_w, y1 = (float)clip_y + (float)clip_h;
    return max_x < x0 - 2.0f || min_x > x1 + 2.0f || max_y < y0 - 2.0f || min_y > y1 + 2.0f;
}

static int near_inside(const Nv2aVertex *v)
{
    return v->rhw > 0.0f && 1.0f / v->rhw >= NV2A_NEAR_W;
}

static uint32_t lerp_argb(uint32_t a, uint32_t b, float t)
{
    uint32_t r = 0;
    int s;
    for (s = 0; s < 32; s += 8) {
        float ca = (float)((a >> s) & 0xFF), cb = (float)((b >> s) & 0xFF);
        float v = ca + (cb - ca) * t + 0.5f;
        uint32_t c = v <= 0.0f ? 0u : v >= 255.0f ? 255u : (uint32_t)v;
        r |= c << s;
    }
    return r;
}

/* The point on edge a-b where w = near. x*w, y*w, z*w, w are linear in clip
 * space, so the cut is made there and divided again by near. */
static void cut(const Nv2aVertex *a, const Nv2aVertex *b, Nv2aVertex *o)
{
    float wa = 1.0f / a->rhw, wb = 1.0f / b->rhw;
    float t = (wa - NV2A_NEAR_W) / (wa - wb);
    const float pa[3] = { a->x * wa, a->y * wa, a->z * wa };
    const float pb[3] = { b->x * wb, b->y * wb, b->z * wb };

    o->x = (pa[0] + (pb[0] - pa[0]) * t) / NV2A_NEAR_W;
    o->y = (pa[1] + (pb[1] - pa[1]) * t) / NV2A_NEAR_W;
    o->z = (pa[2] + (pb[2] - pa[2]) * t) / NV2A_NEAR_W;
    o->rhw = 1.0f / NV2A_NEAR_W;
    o->u = a->u + (b->u - a->u) * t;
    o->v = a->v + (b->v - a->v) * t;
    o->diffuse = lerp_argb(a->diffuse, b->diffuse, t);
}

int nv2a_clip_near(const Nv2aVertex in[3], Nv2aVertex out[4])
{
    int inside[3], n = 0, i, cnt;

    for (i = 0; i < 3; i++)
        inside[i] = near_inside(&in[i]);
    cnt = inside[0] + inside[1] + inside[2];
    if (cnt == 3) {
        memcpy(out, in, 3 * sizeof *in);
        return 3;
    }
    if (cnt == 0)
        return 0;
    for (i = 0; i < 3; i++) {
        const Nv2aVertex *a = &in[i], *b = &in[(i + 1) % 3];
        int ia = inside[i], ib = inside[(i + 1) % 3];
        if (ia)
            out[n++] = *a;
        if (ia != ib)
            cut(a, b, &out[n++]);
    }
    return n;
}
