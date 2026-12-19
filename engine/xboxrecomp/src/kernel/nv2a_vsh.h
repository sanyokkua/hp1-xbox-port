// SPDX-License-Identifier: MIT
/*
 * NV2A transform (vertex) programs: decode, a CPU interpreter, and the
 * analysis that lets the executor bound a batch's screen box without running
 * the program per vertex (off-screen culling).
 *
 * Pure code: no executor state. The program slots and constants are passed in.
 *
 * Instruction words (word 0 unused), field = (word, lowest bit, width):
 *   ILU op 1,25,3   MAC op 1,21,4   constant 1,13,8   input 1,9,4
 *   A: negate 1,8,1  swizzle 1,0,8  temp 2,28,4  mux 2,26,2
 *   B: negate 2,25,1 swizzle 2,17,8 temp 2,13,4  mux 2,11,2
 *   C: negate 2,10,1 swizzle 2,2,8  temp 2,0,2 (high) + 3,30,2 (low)  mux 3,28,2
 *   MAC temp mask 3,24,4  temp dest 3,20,4  ILU temp mask 3,16,4
 *   output mask 3,12,4  to output file 3,11,1  output address 3,3,8
 *   output from ILU 3,2,1  a0-relative constant 3,1,1  final 3,0,1
 * Mux 0 zero, 1 temp, 2 input, 3 constant. Swizzle: 2 bits per component, x in
 * the highest pair. Masks: x 8, y 4, z 2, w 1.
 */
#ifndef NV2A_VSH_H
#define NV2A_VSH_H

#include <stdint.h>

#define NV2A_VSH_SLOTS   136
#define NV2A_VSH_CONSTS  192
#define NV2A_VSH_TEMPS   13          /* R0..R11, R12 = oPos */
#define NV2A_VSH_OUTPUTS 13
#define NV2A_VSH_OPOS    12
#define NV2A_VSH_OD0     3           /* output slot of diffuse colour */
#define NV2A_VSH_OT0     9           /* output slot of texcoord 0 */
#define NV2A_VSH_BIG     1.884467e19f   /* stand-in for infinity */
#define NV2A_VSH_SMALL   5.42101e-20f   /* RCC lower clamp */

enum { VSH_MAC_NOP, VSH_MOV, VSH_MUL, VSH_ADD, VSH_MAD, VSH_DP3, VSH_DPH, VSH_DP4,
       VSH_DST, VSH_MIN, VSH_MAX, VSH_SLT, VSH_SGE, VSH_ARL };
enum { VSH_ILU_NOP, VSH_IMOV, VSH_RCP, VSH_RCC, VSH_RSQ, VSH_EXP, VSH_LOG, VSH_LIT };

typedef struct {
    uint8_t mux, temp, neg;
    uint8_t sw[4];                  /* source component per x, y, z, w (0..3) */
} Nv2aVshSrc;

typedef struct {
    uint8_t ilu, mac, cindex, input;
    Nv2aVshSrc s[3];                /* A, B, C */
    uint8_t mac_mask, dest, ilu_mask;
    uint8_t out_mask, out_file, out_addr, out_ilu, rel, final;
} Nv2aVshIns;

void nv2a_vsh_decode(const uint32_t w[4], Nv2aVshIns *out);

/* One vertex through the program. */
typedef struct {
    float r[NV2A_VSH_TEMPS][4];     /* r[12] = oPos */
    float o[NV2A_VSH_OUTPUTS][4];
    int a0;
} Nv2aVshRegs;

typedef struct {
    float pos[4], d0[4], t0[4];
    int usable;                     /* |w| > 1e-6, x, y, w finite */
} Nv2aVshResult;

/* Run from `start` to slot 135 or the first FINAL. `in` = 16 input vectors.
 * The program may write constants: they land in `c`, and the return value is
 * non-zero when it did. */
int nv2a_vsh_run(const uint32_t (*prog)[4], uint32_t start, const float (*in)[4],
                 float (*c)[4], Nv2aVshResult *out);

/* ---- culling: the oPos slice of a program ---- */

#define NV2A_VSH_SLICE_MAX 64

/* What a value is as a function of the position: any = not provable; else a
 * numerator of degree deg (0 constant, 1 affine), over the denominator of kept
 * RCP/RCC number den when has_den. */
typedef struct {
    uint8_t any, deg, has_den, den;
} Nv2aVshType;

typedef struct {
    int eligible;
    const char *why;                /* reason when not eligible */
    uint32_t n;                     /* kept instructions */
    Nv2aVshIns ins[NV2A_VSH_SLICE_MAX];
    int den;                        /* kept index of the RCP/RCC that divides, -1 none */
    Nv2aVshType tx, ty, tw;         /* oPos types, for traces */
    /* XDK fast form: constants of the rows for x, y, w, the scale and offset */
    int fast, fast_rcc;
    uint32_t c_x, c_y, c_w, c_scale, c_off;
} Nv2aVshSlice;

/* Analyse the program at `start`. */
void nv2a_vsh_slice(const uint32_t (*prog)[4], uint32_t start, Nv2aVshSlice *out);

/* Evaluate the slice at position p (v0 = p.xyz, 1). Returns 1 with screen
 * x, y (logical pixels, before anti-aliasing scale) and the denominator's value
 * (1 if none); 0 when the corner is behind the eye (w <= 1e-6) or not finite. */
int nv2a_vsh_slice_eval(const Nv2aVshSlice *sl, const float (*c)[4], const float p[3],
                        float *x, float *y, float *den);

/* Hash of the program from `start` to FINAL (words 1..3), XOR start. */
uint64_t nv2a_vsh_hash(const uint32_t (*prog)[4], uint32_t start);

/* SET_VIEWPORT_SCALE (0x0AF0..0x0AFC) and SET_VIEWPORT_OFFSET (0x0A20..0x0A2C)
 * write the transform context: constant slot 58 (scale) and 59 (offset), the
 * slots a program-mode vertex shader reads to place its output on the surface.
 * A title whose D3D sets the viewport with these methods, not with a constant
 * upload, otherwise draws every vertex with a zero scale (FlatOut's menu).
 * The slot for `method`, or -1; its component is (method & 0xF) / 4. */
static inline int nv2a_xfctx_viewport_slot(uint32_t method)
{
    if (method >= 0x0AF0 && method <= 0x0AFC)
        return 58;
    if (method >= 0x0A20 && method <= 0x0A2C)
        return 59;
    return -1;
}

#endif /* NV2A_VSH_H */
