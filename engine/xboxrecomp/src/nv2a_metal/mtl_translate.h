/*
 * mtl_translate.h -- NV2A shader state to Metal Shading Language.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * Two translations, each a complete MSL source text:
 *   - the transform side: an NV2A vertex program (or, with no program, the one shared
 *     shader for fixed-function and pre-transformed batches) to a vertex function
 *     "xl_vertex";
 *   - the pixel side: the texture stage modes, the general register combiners and the
 *     final combiner to a fragment function "xl_pixel".
 * Written from the NV2A semantics (register meanings, bit layouts, operation results),
 * not from another translator. Plain C, no Metal: the tests compile the text.
 *
 * Binding contract with the renderer (both sides include the same struct text):
 *   vertex   attribute a = [[attribute(a)]] from buffer a (a = 0..15);
 *            XlVertexParams at buffer 16; transform constants (192 float4 per instance)
 *            at buffer 17, instance i reads entries [192 i, 192 i + 191].
 *   fragment XlPixelParams at buffer 0; stage t: texture t, sampler t (2D, or cube for
 *            a cube-mode stage, see xl_stage_kind).
 */
#ifndef MTL_TRANSLATE_H
#define MTL_TRANSLATE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- the registers that select the pixel program ----
 * Grouped as the translator reads them: the texture stage set-up first, then the combiner's
 * global words, then each general combiner stage's four words together. */
enum {
    XL_CS_STAGES = 0,           /* SET_SHADER_STAGE_PROGRAM       (0x1E70) */
    XL_CS_STAGE_INPUT = 1,      /* SET_SHADER_OTHER_STAGE_INPUT   (0x1E78) */
    XL_CS_CONTROL = 2,          /* SET_COMBINER_CONTROL           (0x1E60) */
    XL_CS_FINAL0 = 3,           /* SET_COMBINER_SPECULAR_FOG_CW0  (0x0288) */
    XL_CS_FINAL1 = 4,           /* SET_COMBINER_SPECULAR_FOG_CW1  (0x028C) */
    XL_CS_GENERAL = 5,          /* stage s at XL_CS_GENERAL + 4 s: */
    XL_CS_COUNT = XL_CS_GENERAL + 4 * 8
};
#define XL_CS_COLOR_IN(s) (XL_CS_GENERAL + 4 * (s) + 0)    /* SET_COMBINER_COLOR_ICW[s] (0x0AC0) */
#define XL_CS_ALPHA_IN(s) (XL_CS_GENERAL + 4 * (s) + 1)    /* SET_COMBINER_ALPHA_ICW[s] (0x0260) */
#define XL_CS_COLOR_OUT(s) (XL_CS_GENERAL + 4 * (s) + 2)   /* SET_COMBINER_COLOR_OCW[s] (0x1E40) */
#define XL_CS_ALPHA_OUT(s) (XL_CS_GENERAL + 4 * (s) + 3)   /* SET_COMBINER_ALPHA_OCW[s] (0x0AA0) */
typedef struct {
    uint32_t w[XL_CS_COUNT];
} XlCombState;

/* Copy the 37 registers out of the method shadow (regs[method / 4]). */
void xl_comb_capture(const uint32_t *regs, XlCombState *out);

/* Texture stage t (0..3): its 5-bit mode, and how it samples. */
enum { XL_SAMPLE_NONE, XL_SAMPLE_2D, XL_SAMPLE_CUBE };
unsigned xl_stage_mode(const XlCombState *cs, int t);
int xl_stage_kind(const XlCombState *cs, int t);
/* Whether the pixel program can read stage t's result (combiner inputs, final inputs, or a
 * later stage with a dependent / bump / dot mode). A stage that is not read needs no texture. */
int xl_stage_read(const XlCombState *cs, int t);
/* Stage t (1..3) is a bump-environment stage (mode 6 BUMPENVMAP, 7 BUMPENVMAP_LUMINANCE): it samples its 2D texture
 * at its coordinates plus the source stage's (blue, green) turned by its bump matrix. Such a pixel program reads
 * XlBumpParams at fragment buffer 1 (xl_uses_bump). */
int xl_stage_bump(const XlCombState *cs, int t);
int xl_uses_bump(const XlCombState *cs);

/* ---- vertex programs ---- */
/* Instructions from slot `first` up to and including the first FINAL one (or the end). */
unsigned xl_prog_length(const uint32_t (*slots)[4], unsigned first, unsigned nslots);
/* Identity of a program's instructions (never 0). */
uint64_t xl_prog_key(const uint32_t (*ins)[4], unsigned count);

/* ---- generated text ---- */
typedef struct {
    char *buf;
    size_t len, cap;
    int oom;
} XlText;
void xl_text_release(XlText *t);

/* count 0: the one fixed-function / pre-transformed vertex shader; it reads XlFixedParams at vertex buffer 18. 1 = done. */
int xl_emit_vertex(XlText *out, const uint32_t (*ins)[4], unsigned count);
/* atest_round: compare the alpha test on the rounded 8-bit value (0: unrounded). */
int xl_emit_pixel(XlText *out, const XlCombState *cs, int atest_round);

/* ---- fixed-function vertex features: lighting, texture-coordinate generation, texture matrix ----
 * Set only for fixed-function batches (not pre-transformed, not a vertex program). The shader reads the state as
 * uniforms (XlFixedParams.state), so it is no part of a program's identity. */
enum { XL_GEN_PASS, XL_GEN_EYE, XL_GEN_OBJECT, XL_GEN_SPHERE, XL_GEN_NORMAL, XL_GEN_REFLECT };
#define XL_FX_LIGHT 0x1u                /* light word: SET_LIGHTING_ENABLE */
#define XL_FX_NORMALIZE 0x2u            /*   SET_NORMALIZATION_ENABLE */
/*   bits 8-15 SET_COLOR_MATERIAL (2 bits a source: emission, ambient, diffuse, specular; 0 material,
 *   1 vertex diffuse, 2 vertex specular), bits 16-31 SET_LIGHT_ENABLE_MASK (2 bits a light: 0 off,
 *   1 infinite, 2 local, 3 spot) */
typedef struct {
    uint32_t light;
    uint32_t texgen[2];         /* XL_GEN_* in 4 bits for stage t, component c (S T R Q) at bit 4 (4 t + c) */
    uint32_t matrix;            /* bit t: SET_TEXTURE_MATRIX_ENABLE of stage t; bit 4 + t: its last row is not
                                 * (0, 0, 0, 1) (it makes q) */
} XlFixedState;

/* From the method shadow (regs[method / 4]) for the stages in `stages` (bit t: the pixel side uses stage t; the
 * others' texgen and matrix are left out); 0 when no feature is on (the state is then all zero). */
int xl_fixed_capture(const uint32_t *regs, unsigned stages, XlFixedState *out);
unsigned xl_fixed_texgen(const XlFixedState *fs, int t, int c);
/* Projective stages (mode 1 or 2) whose q comes from texture-coordinate generation or a texture matrix that makes q:
 * the mask of XL_VAR_PROJECTED. */
unsigned xl_fixed_projected(const XlFixedState *fs, const XlCombState *cs);

typedef struct {
    float amb[4], dif[4], spec[4];  /* rgb (material folded in by the title) */
    float pos[4];                   /* local position xyz, range (0: none) */
    float dir[4];                   /* infinite direction xyz, towards the light */
    float att[4];                   /* constant, linear, quadratic */
    float spot[4];                  /* spot falloff (3) */
    float spot_dir[4];              /* spot direction (4) */
} XlLightParams;

typedef struct {
    float mv[4][4];             /* model-view 0, rows */
    float nm[4][4];             /* eye-normal matrix rows (xyz): the 0x0580 matrix as stored (inverse MV, transposed) */
    float scene[4];             /* scene ambient rgb, material alpha */
    float emission[4];          /* SET_MATERIAL_EMISSION rgb: what an emissive / ambient vertex colour is scaled by */
    XlLightParams light[8];
    float plane[16][4];         /* texgen plane of stage t, component c at 4 t + c */
    float tm[16][4];            /* texture matrix of stage t, row i at 4 t + i */
    uint32_t state[4];          /* XlFixedState: light, texgen[0], texgen[1], matrix */
} XlFixedParams;
/* An all-zero state (always for a pre-transformed batch): all zero. */
void xl_fixed_fill(const uint32_t *regs, const XlFixedState *fs, XlFixedParams *out);

/* ---- shader variants: NV2A state outside the program and combiner words that changes the text ----
 * 0 is the plain shader, text for text. */
#define XL_VAR_FOG 0x1u         /* SET_FOG_ENABLE: the vertex side turns the fog coordinate into the fog factor;
                                 * reads XlFogParams at vertex buffer 19 */
#define XL_VAR_WDEPTH 0x2u      /* SET_CONTROL0 bit 16 (Z_PERSPECTIVE): the W-buffer; the pixel side writes depth
                                 * w / zmax (XlPixelParams.zrange[2] = 1 / zmax) */
#define XL_VAR_DISCARD 0x4u     /* the draw's alpha test or clip-range cull can drop a pixel (xl_discard_var): this text
                                 * holds the two tests. Pixel side only */
#define XL_VAR_CLIP_FULL 0x8u   /* the clip range is the whole depth range, 0 to 1: its cull compares z with w instead of
                                 * dividing. Alone: no alpha test. Without this bit and XL_VAR_DISCARD nothing drops a
                                 * pixel, and the GPU may skip covered ones. Pixel side only */
/* Bits 4..7, stage t at bit 4 + t: a projective stage whose q is generated (xl_fixed_projected). A fragment with
 * q <= 0 lies behind the projector and samples just outside the texture's (0, 0) corner. Pixel side only. */
#define XL_VAR_PROJECTED_SHIFT 4
#define XL_VAR_PROJECTED(mask) ((unsigned)(mask) << XL_VAR_PROJECTED_SHIFT)
#define XL_VAR_BORDER 0x100u    /* a stage that samples a 2D texture has border addressing on u or v (xl_border_var): only this
                                 * text tests the coordinates against the border. Pixel side only */
/* Bits 10..13, stage t at bit 10 + t: a projective stage whose q is 1 at every vertex (xl_q_one_var), so at every pixel:
 * its coordinates are not divided. Pixel side only. */
#define XL_VAR_Q_ONE_SHIFT 10
#define XL_VAR_Q_ONE(mask) ((unsigned)(mask) << XL_VAR_Q_ONE_SHIFT)
/* Developer comparison (RECOMP_MTL_PLAIN_PIXEL=1): the one text for every draw, which tests at run time what the other
 * bits decide beforehand and repeats every clamp. The picture is the same. Pixel side only; the bits above that choose
 * a pixel text (all but WDEPTH and PROJECTED) do not count with it. */
#define XL_VAR_PLAIN 0x200u
/* SET_ALPHA_FUNC (0x200..0x207), ALWAYS (0x207) with the test off. */
unsigned xl_alpha_func(const uint32_t *regs);
/* The clip-range cull is on: SET_ZMIN_MAX_CONTROL says CULL and SET_CLIP_MIN < SET_CLIP_MAX. */
int xl_clip_cull(const uint32_t *regs);
/* The pixel tests the draw needs: XL_VAR_DISCARD (alpha test, any clip range), XL_VAR_CLIP_FULL (the clip range is all of
 * 0..zmax), both, or 0. zmax: the largest value of the depth buffer; 0: the cull does not apply (switched off, or a
 * W-buffer draw, whose depth does not compare). */
unsigned xl_discard_var(const uint32_t *regs, uint32_t zmax);
/* XL_VAR_BORDER when a stage of cs that samples a 2D texture has border addressing (SET_TEXTURE_ADDRESS U or V = 4). */
unsigned xl_border_var(const uint32_t *regs, const XlCombState *cs);
/* The texture-coordinate outputs (bit t: oTt) whose w no instruction of the program writes: it keeps its start value, 1. */
unsigned xl_prog_q_one(const uint32_t (*ins)[4], unsigned count);
/* XL_VAR_Q_ONE for the projective stages (mode 1 or 2) among them. */
unsigned xl_q_one_var(unsigned q_one, const XlCombState *cs);
int xl_emit_vertex_var(XlText *out, const uint32_t (*ins)[4], unsigned count, unsigned var);
int xl_emit_pixel_var(XlText *out, const XlCombState *cs, int atest_round, unsigned var);

typedef struct {
    float k[4];                 /* kind (1 linear, 2 exp, 3 exp2), 1 = on |d|, bias, scale (SET_FOG_MODE, _PARAMS) */
    float gen[4];               /* SET_FOG_GEN_MODE, 0, 0, 0 */
    float plane[4];             /* SET_FOG_PLANE */
    float mv[4][4];             /* model-view 0, rows (the eye position of a fixed-function vertex) */
} XlFogParams;
void xl_fog_fill(const uint32_t *regs, XlFogParams *out);

/* Developer measurement of a first session: a number other than 0 (below 2^24) goes into every shader's code, in a test
 * of a parameter that is always 0, so that no compiled shader of an earlier run fits. The picture does not change.
 * Before the first shader; 0 (the start value) changes no text. */
void xl_set_cold_nonce(uint32_t nonce);

/* ---- per-draw values (layout shared with the MSL structs of the same names) ---- */
enum { XL_PATH_PRETRANSFORMED = 0, XL_PATH_FIXED = 1, XL_PATH_PROGRAM = 2 };
typedef struct {
    float xf[4][4];             /* fixed-function composite matrix, rows */
    float xf_off[4];            /* viewport offset */
    float target[4];            /* 2 / title width, 2 / title height, 1 / zmax, path (XL_PATH_*) */
    float pix[4];               /* AA x, AA y, snap half-pixel x, snap half-pixel y (title px) */
    float opts[4];              /* [0] 1 = clamp z per vertex (else the pass clamps per pixel) */
} XlVertexParams;

typedef struct {
    float k0[8][4];             /* SET_COMBINER_FACTOR0 per stage, rgba 0..1 */
    float k1[8][4];             /* SET_COMBINER_FACTOR1 per stage */
    float kf0[4], kf1[4];       /* SET_SPECULAR_FOG_FACTOR0 / 1 */
    float fogc[4];              /* fog colour rgba */
    float coord[4][4];          /* per stage: coordinate scale x, y; border on u, on v (0/1) */
    float edge[4][4];           /* per stage: border colour rgba */
    float test[4];              /* alpha function (0x200..0x207), alpha reference 0..255, clip-range cull on, 0 */
    float zrange[4];            /* clip-range cull bounds (z / zmax): low, high; 1 / zmax for XL_VAR_WDEPTH, 0 */
} XlPixelParams;

/* Fragment buffer 1 of a pixel program with a bump-environment stage (xl_uses_bump). */
typedef struct {
    float mat[4][4];            /* per stage: the bump matrix m00, m01, m10, m11 (u' = u + m00 du + m10 dv,
                                 * v' = v + m01 du + m11 dv) */
    float lum[4][4];            /* per stage: SET_TEXTURE_SET_BUMP_ENV_SCALE, _OFFSET, 0, 0 */
    float conv[4][4];           /* per stage, of its source: blue / green held unsigned (read as two's complement),
                                 * red held signed (read as unsigned luminance), 0 */
} XlBumpParams;
void xl_bump_fill(const uint32_t *regs, const XlCombState *cs, const unsigned signed_read[4], XlBumpParams *out);

#ifdef __cplusplus
}
#endif
#endif
