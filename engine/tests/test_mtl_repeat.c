/*
 * test_mtl_repeat.c -- unit tests of the repeated-layer matcher (mtl_repeat.c): hand-built register states.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nv2a_metal/mtl_renderer.h"
#include "nv2a_metal/mtl_repeat.h"

static int s_fail, s_checks;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        s_checks++;                                                                  \
        if (!(cond)) {                                                               \
            s_fail++;                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                            \
    } while (0)

/* combiner input bytes: register | 0x10 alpha | mapping << 5 */
#define IN(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
#define R_DIFFUSE 0x04u
#define R_T0 0x08u
#define R_T1 0x09u
#define R_T2 0x0Au
#define R_R0 0x0Cu
#define ALPHA 0x10u
#define ONE 0x20u                       /* zero, unsigned invert: 1 */
/* output: sum to r0, AB / CD discarded, x2 */
#define OUT_SUM_R0_X2 (0x0Cu << 8 | 2u << 15)

typedef struct {
    uint32_t regs[0x2000 / 4];
    float attrs[70 * 16 * 4];
    uint8_t vtx[70 * 32];               /* stored vertices: 8 floats (position xyz, pad, uv0, uv1) */
    Nv2aRawBatch b;
    XlCombState cs;
} Case;

/* The measured shape: stage 0 = tex0 x diffuse x 2, stage 1 = tex1 x r0 x 2, both stages the same 2D texture, tex1's
 * coordinates the same array as tex0's. */
static void base_case(Case *c)
{
    memset(c, 0, sizeof *c);
    c->cs.w[XL_CS_STAGES] = 1u | 1u << 5;                 /* stages 0 and 1: 2D projective-free (mode 1) */
    c->cs.w[XL_CS_CONTROL] = 2;
    c->cs.w[XL_CS_COLOR_IN(0)] = IN(R_T0, R_DIFFUSE, 0, 0);
    c->cs.w[XL_CS_COLOR_OUT(0)] = OUT_SUM_R0_X2;
    c->cs.w[XL_CS_ALPHA_IN(0)] = IN(R_T0 | ALPHA, R_DIFFUSE | ALPHA, 0, 0);
    c->cs.w[XL_CS_ALPHA_OUT(0)] = 0x0Cu << 8;
    c->cs.w[XL_CS_COLOR_IN(1)] = IN(R_T1, R_R0, 0, 0);
    c->cs.w[XL_CS_COLOR_OUT(1)] = OUT_SUM_R0_X2;
    c->cs.w[XL_CS_ALPHA_IN(1)] = IN(R_T1 | ALPHA, R_R0 | ALPHA, 0, 0);
    c->cs.w[XL_CS_ALPHA_OUT(1)] = 0x0Cu << 8;
    c->b.regs = c->regs;
    c->b.xform = 1;
    c->b.prim = 5;
    c->b.vertex_count = 3;
    c->b.tex_va[0] = c->b.tex_va[1] = 0x00123000u;
    c->b.attr_present = 1u | 1u << 9 | 1u << 10;
    c->b.attr_direct = c->b.attr_present;
    for (int a = 9; a <= 10; a++) {
        c->b.direct[a].ptr = c->vtx + 16;
        c->b.direct[a].type = 2;
        c->b.direct[a].size = 2;
        c->b.direct[a].stride = 32;
    }
    c->b.attrs = c->attrs;
    /* the same texture state on both stages: format, wrap, control, pitch, filter, size, palette, border */
    for (int t = 0; t < 2; t++) {
        uint32_t *st = &c->regs[(0x1B00u + 0x40u * (uint32_t)t) / 4];
        st[0] = 0x00123000u;
        st[1] = 0x00010629u;
        st[2] = 0x00030303u;
        st[3] = 0x40000000u;
        st[4] = 0x01000000u;
        st[5] = 0x02012000u;
        st[7] = 0x01000100u;
        st[8] = 0x00456000u;
        st[9] = 0xFF000000u;
    }
}

static void put_uv(Case *c, int vtx, int at, float u, float v)
{
    memcpy(c->vtx + vtx * 32 + at, &u, 4);
    memcpy(c->vtx + vtx * 32 + at + 4, &v, 4);
}

static void test_match(void)
{
    Case c;
    base_case(&c);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 1);
    /* B, A order */
    c.cs.w[XL_CS_COLOR_IN(1)] = IN(R_R0, R_T1, 0, 0);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 1);
    /* not transformed: no */
    c.b.xform = 0;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    c.b.xform = 2;                       /* a vertex program: its coordinates are its own (A2) */
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
}

/* A1: stage 0 itself must write a product with texture 0 into r0. */
static void test_stage0_writes_tex0(void)
{
    static const uint32_t bad_in[] = {
        IN(R_DIFFUSE, ONE, 0, 0),            /* no texture 0 */
        IN(R_T0 | ALPHA, R_DIFFUSE, 0, 0),   /* texture 0's alpha */
        IN(R_T0, 0x05u, 0, 0),               /* specular, not diffuse */
        IN(R_T0, R_DIFFUSE, R_DIFFUSE, 0),   /* C not zero */
        IN(0, 0, R_T0, R_DIFFUSE),           /* in C x D */
        IN(R_T0 | 0x40u, R_DIFFUSE, 0, 0),   /* a mapping */
    };
    static const uint32_t bad_out[] = {
        0x0Du << 8 | 2u << 15,               /* sum to r1 */
        OUT_SUM_R0_X2 | 1u << 13,            /* dot product */
        OUT_SUM_R0_X2 | 1u << 14,            /* mux */
        0x0Cu << 8 | 4u << 15,               /* x4 */
        0x0Cu << 8 | 1u << 15,               /* bias */
        0x0Cu << 4,                          /* A x B to r0, no sum */
    };
    Case c;
    for (unsigned i = 0; i < sizeof bad_in / sizeof bad_in[0]; i++) {
        base_case(&c);
        c.cs.w[XL_CS_COLOR_IN(0)] = bad_in[i];
        CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    }
    for (unsigned i = 0; i < sizeof bad_out / sizeof bad_out[0]; i++) {
        base_case(&c);
        c.cs.w[XL_CS_COLOR_OUT(0)] = bad_out[i];
        CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    }
    base_case(&c);                       /* diffuse x texture 0 (B, A order) */
    c.cs.w[XL_CS_COLOR_IN(0)] = IN(R_DIFFUSE, R_T0, 0, 0);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 1);
    base_case(&c);                       /* scale x1 */
    c.cs.w[XL_CS_COLOR_OUT(0)] = 0x0Cu << 8;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 1);
}

static void test_texture_state(void)
{
    static const int words[] = { 1, 2, 3, 5, 9 };
    Case c;
    for (unsigned i = 0; i < sizeof words / sizeof words[0]; i++) {
        base_case(&c);
        c.regs[(0x1B40u + 4u * (uint32_t)words[i]) / 4] ^= 0x10u;
        CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    }
    base_case(&c);                       /* another palette */
    c.regs[0x1B04u / 4] = c.regs[0x1B44u / 4] = 0x00010B29u;   /* 8-bit indexed: the palette is read */
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 1);
    c.b.pal_va[1] = 0x00777000u;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    /* A swizzled or DXT image reads no pitch, no image size and no palette: a leftover of the stage's former image
     * there (HP3, the cut after the fight: stage 0 kept a 640-pitch surface's words) does not make it another
     * texture. */
    for (unsigned k = 0; k < 2; k++) {
        static const uint32_t fmt[] = { 0x03510E29u, 0x00010629u };
        base_case(&c);
        c.regs[0x1B04u / 4] = c.regs[0x1B44u / 4] = fmt[k];
        c.regs[0x1B10u / 4] = 0x0A000000u;
        c.regs[0x1B1Cu / 4] = 0x028001E0u;
        c.regs[0x1B20u / 4] = 0x0280F000u;
        c.b.pal_va[0] = 0x0280F000u;
        CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 1);
    }
    for (int w = 4; w <= 8; w++) {       /* a linear image reads pitch and size, an indexed one its palette word */
        if (w == 5 || w == 6)
            continue;
        base_case(&c);
        c.regs[0x1B04u / 4] = c.regs[0x1B44u / 4] = w == 8 ? 0x00010B29u : 0x00011229u;
        CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 1);
        c.regs[(0x1B40u + 4u * (uint32_t)w) / 4] ^= 0x100u;
        CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    }
    base_case(&c);                       /* the bump words (unused by a 2D stage) do not matter */
    c.regs[(0x1B40u + 0x28u) / 4] = 0x3F800000u;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 1);
}

static void test_not_match(void)
{
    Case c;

    base_case(&c);                       /* another image */
    c.b.tex_va[1] = 0x00124000u;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* another texture program type */
    c.cs.w[XL_CS_STAGES] = 1u | 2u << 5;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* stage 0 not textured */
    c.cs.w[XL_CS_STAGES] = 0u | 1u << 5;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* one combiner stage */
    c.cs.w[XL_CS_CONTROL] = 1;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* an input not r0 */
    c.cs.w[XL_CS_COLOR_IN(1)] = IN(R_T1, R_DIFFUSE, 0, 0);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* tex1's alpha, not its colour */
    c.cs.w[XL_CS_COLOR_IN(1)] = IN(R_T1 | ALPHA, R_R0, 0, 0);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* a mapping on an input */
    c.cs.w[XL_CS_COLOR_IN(1)] = IN(R_T1 | 0x40u, R_R0, 0, 0);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* C not zero */
    c.cs.w[XL_CS_COLOR_IN(1)] = IN(R_T1, R_R0, R_DIFFUSE, 0);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* D one (zero register, inverted) */
    c.cs.w[XL_CS_COLOR_IN(1)] = IN(R_T1, R_R0, 0, ONE);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* sum to r1 */
    c.cs.w[XL_CS_COLOR_OUT(1)] = 0x0Du << 8 | 2u << 15;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* AB kept */
    c.cs.w[XL_CS_COLOR_OUT(1)] = OUT_SUM_R0_X2 | 0x0Du << 4;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* CD kept */
    c.cs.w[XL_CS_COLOR_OUT(1)] = OUT_SUM_R0_X2 | 0x0Du;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* dot product, mux */
    c.cs.w[XL_CS_COLOR_OUT(1)] = OUT_SUM_R0_X2 | 1u << 13;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    c.cs.w[XL_CS_COLOR_OUT(1)] = OUT_SUM_R0_X2 | 1u << 12;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    c.cs.w[XL_CS_COLOR_OUT(1)] = OUT_SUM_R0_X2 | 1u << 14;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* scale x1, x4 */
    c.cs.w[XL_CS_COLOR_OUT(1)] = 0x0Cu << 8;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    c.cs.w[XL_CS_COLOR_OUT(1)] = 0x0Cu << 8 | 4u << 15;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* texture matrix on stage 1 */
    c.regs[(0x0420 + 4) / 4] = 1;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    for (int comp = 0; comp < 4; comp++) {   /* texgen on any component of stage 1 */
        base_case(&c);
        c.regs[(0x03C0 + 16 + 4 * comp) / 4] = 0x2400;       /* GL_EYE_LINEAR */
        CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    }
}

static void test_coords(void)
{
    Case c;

    base_case(&c);                       /* another array with the same values: no (only the same array matches) */
    c.b.direct[10].ptr = c.vtx + 24;
    for (int i = 0; i < 3; i++) {
        put_uv(&c, i, 16, 0.25f * i, 0.5f);
        put_uv(&c, i, 24, 0.25f * i, 0.5f);
    }
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* same address, another type / size / stride: no */
    c.b.direct[10].type = 1;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    base_case(&c);
    c.b.direct[10].size = 3;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    base_case(&c);
    c.b.direct[10].stride = 16;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* both absent: no */
    c.b.attr_present &= (uint16_t)~(1u << 9 | 1u << 10);
    c.b.attr_direct &= (uint16_t)~(1u << 9 | 1u << 10);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    base_case(&c);                       /* one absent: no */
    c.b.attr_present &= (uint16_t)~(1u << 10);
    c.b.attr_direct &= (uint16_t)~(1u << 10);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* gathered (not stored) arrays: no */
    c.b.attr_direct = 0;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    base_case(&c);                       /* no address */
    c.b.direct[9].ptr = c.b.direct[10].ptr = NULL;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    base_case(&c);                       /* texture matrix or texgen on stage 0 too: no */
    c.regs[0x0420 / 4] = 1;
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    for (int comp = 0; comp < 4; comp++) {
        base_case(&c);
        c.regs[(0x03C0 + 4 * comp) / 4] = 0x2400;
        CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    }
}

/* A3: plain 2D stages only; not under the quad-clamp override. */
static void test_plain_2d_only(void)
{
    static const unsigned modes[] = { 2, 6, 7, 8, 17 };
    Case c;
    for (unsigned i = 0; i < sizeof modes / sizeof modes[0]; i++) {
        base_case(&c);
        c.cs.w[XL_CS_STAGES] = modes[i] | modes[i] << 5;
        CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    }
    base_case(&c);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 1) == 0);
}

/* A5: the game's setter, read by the renderer's per-frame latch. */
static void test_setter(void)
{
    CHECK(mr_repeat_layer_requested() == 0);
    nv2a_mtl_set_repeat_layer_fix(1);
    CHECK(mr_repeat_layer_requested() == 1);
    nv2a_mtl_set_repeat_layer_fix(7);
    CHECK(mr_repeat_layer_requested() == 1);
    nv2a_mtl_set_repeat_layer_fix(0);
    CHECK(mr_repeat_layer_requested() == 0);
}

/* Stage 1 is something else and writes r1; stage 2 repeats tex0. */
static void later_case(Case *p)
{
    base_case(p);
    p->cs.w[XL_CS_CONTROL] = 3;
    p->cs.w[XL_CS_STAGES] = 1u | 1u << 5 | 1u << 10;
    p->cs.w[XL_CS_COLOR_IN(1)] = IN(R_R0, R_DIFFUSE, 0, 0);
    p->cs.w[XL_CS_COLOR_OUT(1)] = 0x0Du << 8;
    p->cs.w[XL_CS_ALPHA_OUT(1)] = 0x0Du << 8;
    p->cs.w[XL_CS_COLOR_IN(2)] = IN(R_T2, R_R0, 0, 0);
    p->cs.w[XL_CS_COLOR_OUT(2)] = OUT_SUM_R0_X2;
    p->b.tex_va[1] = 0x00200000u;
    p->b.tex_va[2] = p->b.tex_va[0];
    p->b.attr_present |= 1u << 11;
    p->b.attr_direct |= 1u << 11;
    p->b.direct[11] = p->b.direct[9];
    memcpy(&p->regs[0x1B80 / 4], &p->regs[0x1B00 / 4], 0x40);
    p->regs[0x1B40 / 4] = 0x00200000u;
}

static void test_later_stage(void)
{
    static const uint32_t to_r0[] = { 0x0Cu << 8, 0x0Cu << 4, 0x0Cu };    /* the sum, A x B, C x D */
    Case c;
    later_case(&c);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 2);
    c.cs.w[XL_CS_CONTROL] = 2;           /* stage 2 not run */
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);

    /* stage 1 writes r0, colour or alpha: stage 2 multiplies something else than stage 0's layer */
    for (unsigned i = 0; i < sizeof to_r0 / sizeof to_r0[0]; i++) {
        later_case(&c);
        c.cs.w[XL_CS_COLOR_OUT(1)] = to_r0[i];
        CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
        later_case(&c);
        c.cs.w[XL_CS_ALPHA_OUT(1)] = to_r0[i];
        CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
    }
}

static void test_apply(void)
{
    Case c;
    XlCombState before;

    base_case(&c);
    before = c.cs;
    mr_repeat_layer_apply(&c.cs, 1);
    CHECK(c.cs.w[XL_CS_COLOR_IN(1)] == IN(R_R0, ONE, 0, 0));
    CHECK(c.cs.w[XL_CS_COLOR_OUT(1)] == 0x0Cu << 8);      /* destination kept, no x2 */
    CHECK(c.cs.w[XL_CS_ALPHA_IN(1)] == IN(R_R0 | ALPHA, ONE, 0, 0));
    CHECK(c.cs.w[XL_CS_ALPHA_OUT(1)] == before.w[XL_CS_ALPHA_OUT(1)]);
    for (int i = 0; i < XL_CS_COUNT; i++)                  /* nothing else moved */
        if (i != XL_CS_COLOR_IN(1) && i != XL_CS_COLOR_OUT(1) && i != XL_CS_ALPHA_IN(1))
            CHECK(c.cs.w[i] == before.w[i]);

    base_case(&c);                       /* alpha x2 to r0: rewritten, scale cleared */
    c.cs.w[XL_CS_ALPHA_OUT(1)] = 0x0Cu << 8 | 2u << 15;
    mr_repeat_layer_apply(&c.cs, 1);
    CHECK(c.cs.w[XL_CS_ALPHA_IN(1)] == IN(R_R0 | ALPHA, ONE, 0, 0));
    CHECK(c.cs.w[XL_CS_ALPHA_OUT(1)] == 0x0Cu << 8);
    {
        static const uint32_t keep_out[] = {
            0x0Cu << 8 | 4u << 15,             /* x4 */
            0x0Cu << 8 | 1u << 15,             /* bias */
            0x0Cu << 8 | 1u << 14,             /* mux */
            0x0Du << 8,                        /* sum to r1 */
            0x0Cu << 8 | 0x0Du << 4,           /* AB kept too */
            0x0Cu << 4,                        /* AB to r0, no sum */
        };
        for (unsigned i = 0; i < sizeof keep_out / sizeof keep_out[0]; i++) {
            base_case(&c);
            c.cs.w[XL_CS_ALPHA_OUT(1)] = keep_out[i];
            before = c.cs;
            mr_repeat_layer_apply(&c.cs, 1);
            CHECK(c.cs.w[XL_CS_ALPHA_IN(1)] == before.w[XL_CS_ALPHA_IN(1)]);
            CHECK(c.cs.w[XL_CS_ALPHA_OUT(1)] == before.w[XL_CS_ALPHA_OUT(1)]);
        }
    }

    base_case(&c);                       /* alpha in the other order */
    c.cs.w[XL_CS_ALPHA_IN(1)] = IN(R_R0 | ALPHA, R_T1 | ALPHA, 0, 0);
    mr_repeat_layer_apply(&c.cs, 1);
    CHECK(c.cs.w[XL_CS_ALPHA_IN(1)] == IN(R_R0 | ALPHA, ONE, 0, 0));

    base_case(&c);                       /* any other alpha: left as it is */
    c.cs.w[XL_CS_ALPHA_IN(1)] = IN(R_T1 | ALPHA, R_DIFFUSE | ALPHA, 0, 0);
    before = c.cs;
    mr_repeat_layer_apply(&c.cs, 1);
    CHECK(c.cs.w[XL_CS_ALPHA_IN(1)] == before.w[XL_CS_ALPHA_IN(1)]);
    base_case(&c);                       /* tex1's blue, not its alpha: left */
    c.cs.w[XL_CS_ALPHA_IN(1)] = IN(R_T1, R_R0 | ALPHA, 0, 0);
    before = c.cs;
    mr_repeat_layer_apply(&c.cs, 1);
    CHECK(c.cs.w[XL_CS_ALPHA_IN(1)] == before.w[XL_CS_ALPHA_IN(1)]);

    base_case(&c);                       /* the rewritten state no longer matches (it is its own program key) */
    mr_repeat_layer_apply(&c.cs, 1);
    CHECK(mr_repeat_layer_find(&c.cs, &c.b, 0) == 0);
}

/* A5: the switch is latched once per frame; a change is reported so a held batch can be let go. */
static void test_switch_latch(void)
{
    int on = 0;
    CHECK(mr_switch_frame(&on, 0, 1) == 0 && on == 0);   /* off, stays off */
    CHECK(mr_switch_frame(&on, 1, 1) == 1 && on == 1);   /* the game turned it on: changed */
    CHECK(mr_switch_frame(&on, 1, 1) == 0 && on == 1);
    CHECK(mr_switch_frame(&on, 5, 1) == 0 && on == 1);   /* any non-zero value is on */
    CHECK(mr_switch_frame(&on, 1, 0) == 1 && on == 0);   /* RECOMP_REPEAT_LAYER=0 wins */
    CHECK(mr_switch_frame(&on, 0, 1) == 0 && on == 0);
}

int main(void)
{
    test_match();
    test_not_match();
    test_stage0_writes_tex0();
    test_texture_state();
    test_coords();
    test_later_stage();
    test_apply();
    test_switch_latch();
    test_plain_2d_only();
    test_setter();
    if (s_fail) {
        fprintf(stderr, "test_mtl_repeat: %d of %d checks failed\n", s_fail, s_checks);
        return 1;
    }
    printf("test_mtl_repeat: %d checks passed\n", s_checks);
    return 0;
}
