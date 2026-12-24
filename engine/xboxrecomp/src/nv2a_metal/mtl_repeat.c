/*
 * mtl_repeat.c -- a later combiner stage that repeats stage 0's texture layer (see mtl_repeat.h).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * Combiner words as the NV2A holds them: an input word has A in bits 31..24, B, C, D below; each byte is the
 * register (bits 3..0), 0x10 = its alpha (else rgb, or blue in the alpha portion), mapping in bits 7..5. An output
 * word has the CD destination in bits 3..0, AB in 7..4, the sum in 11..8, CD dot (12), AB dot (13), mux (14) and the
 * scale / bias code in bits 17..15 (2 = x2).
 */
#include "mtl_repeat.h"

#include "mtl_renderer.h"
#include "mtl_util.h"

#include <stdatomic.h>

#define REG_ZERO 0x0u
#define REG_DIFFUSE 0x4u
#define REG_TEX0 0x8u
#define REG_R0 0xCu
#define IN_ALPHA 0x10u
#define IN_ONE 0x20u                /* zero, unsigned invert: 1 */
#define MODE_2D 1u                  /* SET_SHADER_STAGE_PROGRAM: plain 2D texture */
#define OUT_SCALE_SHIFT 15
#define OUT_SCALE_MASK (7u << OUT_SCALE_SHIFT)
#define OUT_SCALE_X2 2u

static unsigned in_byte(uint32_t w, int k)  /* k: 0 A, 1 B, 2 C, 3 D */
{
    return (w >> (24 - 8 * k)) & 0xFFu;
}

/* An input that reads 0: the zero register under a mapping that keeps 0 (unsigned identity, signed identity, signed
 * negate); any other mapping of zero gives 1, -1 or -0.5. */
static int input_zero(unsigned byte)
{
    unsigned map = byte >> 5;
    return (byte & 0xFu) == REG_ZERO && (map == 0 || map == 6 || map == 7);
}

/* A x B with exactly {a, b} as A and B (either order), C and D zero. */
static int product_of(uint32_t w, unsigned a, unsigned b)
{
    unsigned A = in_byte(w, 0), B = in_byte(w, 1);
    return ((A == a && B == b) || (A == b && B == a)) && input_zero(in_byte(w, 2)) && input_zero(in_byte(w, 3));
}

/* Stage s reads stage 0's coordinates: both from the same stored vertex array (address, type, size, stride). */
static int same_coords(const Nv2aRawBatch *b, int s)
{
    uint16_t both = (uint16_t)(1u << 9 | 1u << (9 + s));
    return (b->attr_present & both) == both && (b->attr_direct & both) == both && b->direct[9].ptr &&
           b->direct[9].ptr == b->direct[9 + s].ptr && b->direct[9].type == b->direct[9 + s].type &&
           b->direct[9].size == b->direct[9 + s].size && b->direct[9].stride == b->direct[9 + s].stride;
}

/* Stage s samples exactly what stage 0 samples: the image and palette addresses, and the stage's texture words
 * (offset, format, wrap, control (enable, LOD clamps), pitch, filter (LOD bias), size, palette, border colour). */
static int same_texture(const Nv2aRawBatch *b, int s)
{
    static const int words[] = { 0, 1, 2, 3, 4, 5, 7, 8, 9 };
    const uint32_t *st0 = &b->regs[0x1B00u / 4], *sts = &b->regs[(0x1B00u + 0x40u * (uint32_t)s) / 4];
    uint32_t color = (st0[1] >> 8) & 0xFFu;
    int linear = mu_tex_is_linear(color), indexed = color == 0x0Bu;
    if (b->tex_va[s] != b->tex_va[0] || (indexed && b->pal_va[s] != b->pal_va[0]))
        return 0;
    for (unsigned i = 0; i < sizeof words / sizeof words[0]; i++) {
        /* Pitch (4) and size (7) are read for linear images only, the palette (8) for 8-bit indexed ones only: in
         * another image's state they are leftovers of the stage's former image. */
        if (((words[i] == 4 || words[i] == 7) && !linear) || (words[i] == 8 && !indexed))
            continue;
        if (st0[words[i]] != sts[words[i]])
            return 0;
    }
    return 1;
}

/* Stage 0 is exactly tex0.rgb x diffuse.rgb (either order, C and D zero), the sum to r0 alone, no dot product, no
 * mux, scale x1 or x2. */
static int stage0_exact(const XlCombState *cs)
{
    uint32_t co = cs->w[XL_CS_COLOR_OUT(0)];
    unsigned scale = (co & OUT_SCALE_MASK) >> OUT_SCALE_SHIFT;
    return product_of(cs->w[XL_CS_COLOR_IN(0)], REG_TEX0, REG_DIFFUSE) && ((co >> 8) & 0xFu) == REG_R0 &&
           !((co >> 4) & 0xFu) && !(co & 0xFu) && !((co >> 12) & 7u) && (scale == 0 || scale == OUT_SCALE_X2);
}

/* Texgen and the texture matrix are off on stage t. */
static int coords_plain(const Nv2aRawBatch *b, int t)
{
    XlFixedState fx;
    xl_fixed_capture(b->regs, 1u << t, &fx);
    if (fx.matrix & (1u << t))
        return 0;
    for (int c = 0; c < 4; c++)
        if (xl_fixed_texgen(&fx, t, c) != XL_GEN_PASS)
            return 0;
    return 1;
}

static int stage_repeats(const XlCombState *cs, const Nv2aRawBatch *b, int s)
{
    uint32_t co = cs->w[XL_CS_COLOR_OUT(s)];
    if (xl_stage_mode(cs, s) != MODE_2D || !same_texture(b, s))
        return 0;
    if (!product_of(cs->w[XL_CS_COLOR_IN(s)], REG_TEX0 + (unsigned)s, REG_R0))
        return 0;
    if (((co >> 8) & 0xFu) != REG_R0 || ((co >> 4) & 0xFu) || (co & 0xFu) || ((co >> 12) & 7u) ||
        ((co & OUT_SCALE_MASK) >> OUT_SCALE_SHIFT) != OUT_SCALE_X2)
        return 0;
    return coords_plain(b, s) && same_coords(b, s);
}

/* One of an output word's three destinations (C x D, A x B, the sum) is r0. */
static int writes_r0(uint32_t out)
{
    return (out & 0xFu) == REG_R0 || ((out >> 4) & 0xFu) == REG_R0 || ((out >> 8) & 0xFu) == REG_R0;
}

int mr_repeat_layer_find(const XlCombState *cs, const Nv2aRawBatch *b, int quad_clamped)
{
    unsigned stages = cs->w[XL_CS_CONTROL] & 0xFFu;
    if (quad_clamped || b->xform != 1 || !b->regs || stages < 2 || !b->tex_va[0] ||
        xl_stage_mode(cs, 0) != MODE_2D || !stage0_exact(cs) || !coords_plain(b, 0))
        return 0;
    for (int s = 1; s <= 3 && (unsigned)s < stages; s++) {
        if (stage_repeats(cs, b, s))
            return s;
        if (writes_r0(cs->w[XL_CS_COLOR_OUT(s)]) || writes_r0(cs->w[XL_CS_ALPHA_OUT(s)]))
            return 0;                   /* r0 is no longer stage 0's layer */
    }
    return 0;
}

void mr_repeat_layer_apply(XlCombState *cs, int s)
{
    uint32_t r0_one = (uint32_t)REG_R0 << 24 | (uint32_t)IN_ONE << 16, ao = cs->w[XL_CS_ALPHA_OUT(s)];
    unsigned ascale = (ao & OUT_SCALE_MASK) >> OUT_SCALE_SHIFT;
    cs->w[XL_CS_COLOR_IN(s)] = r0_one;
    cs->w[XL_CS_COLOR_OUT(s)] &= ~OUT_SCALE_MASK;
    /* alpha: only tex_s.a x r0.a summed into r0 alone, no mux, x1 or x2; anything else stays as it is */
    if (product_of(cs->w[XL_CS_ALPHA_IN(s)], (REG_TEX0 + (unsigned)s) | IN_ALPHA, REG_R0 | IN_ALPHA) &&
        ((ao >> 8) & 0xFu) == REG_R0 && !((ao >> 4) & 0xFu) && !(ao & 0xFu) && !((ao >> 12) & 7u) &&
        (ascale == 0 || ascale == OUT_SCALE_X2)) {
        cs->w[XL_CS_ALPHA_IN(s)] = r0_one | (uint32_t)IN_ALPHA << 24;
        cs->w[XL_CS_ALPHA_OUT(s)] = ao & ~OUT_SCALE_MASK;
    }
}

int mr_switch_frame(int *on, int game_value, int env_allowed)
{
    int now = game_value != 0 && env_allowed;
    int changed = now != *on;
    *on = now;
    return changed;
}

static atomic_int g_requested;          /* nv2a_mtl_set_repeat_layer_fix */

void nv2a_mtl_set_repeat_layer_fix(int on)
{
    atomic_store(&g_requested, on != 0);
}

int mr_repeat_layer_requested(void)
{
    return atomic_load(&g_requested);
}
