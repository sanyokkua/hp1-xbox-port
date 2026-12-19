// SPDX-License-Identifier: MIT
/*
 * nv2a_2d.c -- NV062 2D surfaces and NV09F image blits (see nv2a_2d.h).
 */
#include "nv2a_2d.h"

#include <string.h>

void nv2a_2d_reset(Nv2a2d *s)
{
    memset(s, 0, sizeof *s);
    s->surf_subch = s->blit_subch = -1;
}

uint32_t nv2a_2d_bpp(uint32_t format)
{
    switch (format) {
    case 0x1: return 1;                                  /* Y8 */
    case 0x2: case 0x3: case 0x4: case 0x5: return 2;   /* X1R5G5B5 (two), R5G6B5, Y16 */
    case 0x6: case 0x7: case 0xA: case 0xB: return 4;   /* X8R8G8B8 (two), A8R8G8B8, Y32 */
    default: return 0;
    }
}

int nv2a_2d_method(Nv2a2d *s, uint32_t subch, uint32_t method, uint32_t param, Nv2aCopyRect *out)
{
    if (subch == 0 || subch > 7)
        return 0;
    if (method == 0x0000) {                              /* SET_OBJECT */
        if (s->handle[subch] == param)
            return 1;                                    /* the same object again: what was learnt stands */
        s->handle[subch] = param;
        if ((int)subch == s->surf_subch)
            s->surf_subch = s->blit_subch = -1;          /* rebound: learn again */
        if ((int)subch == s->blit_subch)
            s->blit_subch = -1;
        return 1;
    }
    if (method == 0x019C) {                              /* blit: SET_CONTEXT_SURFACES */
        for (int k = 1; k < 8; k++)
            if (k != (int)subch && s->handle[k] && s->handle[k] == param) {
                s->surf_subch = k;
                s->blit_subch = (int)subch;
                return 1;
            }
        return 0;
    }
    if ((int)subch == s->surf_subch) {
        switch (method) {
        case 0x0300: s->format = param; return 1;
        case 0x0304: s->pitch = param; return 1;
        case 0x0308: s->src_offset = param; return 1;
        case 0x030C: s->dst_offset = param; return 1;
        default: return 0;
        }
    }
    if ((int)subch == s->blit_subch) {
        switch (method) {
        case 0x0300: s->point_in = param; return 1;
        case 0x0304: s->point_out = param; return 1;
        case 0x0308:                                     /* SIZE: the copy */
            memset(out, 0, sizeof *out);
            out->src_va = s->src_offset;
            out->dst_va = s->dst_offset;
            out->src_pitch = s->pitch & 0xFFFF;
            out->dst_pitch = s->pitch >> 16;
            out->format = s->format;
            out->bpp = nv2a_2d_bpp(s->format);
            out->sx = s->point_in & 0xFFFF;
            out->sy = s->point_in >> 16;
            out->dx = s->point_out & 0xFFFF;
            out->dy = s->point_out >> 16;
            out->w = param & 0xFFFF;
            out->h = param >> 16;
            return out->bpp && out->w && out->h ? 2 : 1;
        default: return 0;
        }
    }
    return 0;
}

void nv2a_2d_copy_bytes(uint8_t *dst_base, const uint8_t *src_base, const Nv2aCopyRect *c)
{
    size_t row = (size_t)c->w * c->bpp;
    /* bottom-up when the destination rows follow the source rows in memory, so an overlapping copy reads each
     * row before it is overwritten */
    int up = dst_base + (size_t)c->dy * c->dst_pitch > src_base + (size_t)c->sy * c->src_pitch;
    for (uint32_t k = 0; k < c->h; k++) {
        uint32_t y = up ? c->h - 1 - k : k;
        memmove(dst_base + (size_t)(c->dy + y) * c->dst_pitch + (size_t)c->dx * c->bpp,
                src_base + (size_t)(c->sy + y) * c->src_pitch + (size_t)c->sx * c->bpp, row);
    }
}
