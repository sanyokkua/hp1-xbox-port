/*
 * NV2A render back-end interface.
 *
 * The pushbuffer executor (nv2a_pb_exec.c) decodes what a title asks the GPU
 * to do. By default it carries that out itself, on the CPU, into guest memory.
 * A game project can instead register a back end -- a D3D11 renderer, say --
 * and the executor hands it the work in already-decoded form:
 *
 *   surface state + clears, triangles (transformed to surface pixels, with
 *   per-vertex colour and texel-space UVs), the texture each batch samples,
 *   and the flip that ends a frame.
 *
 * Everything is called on the NV2A poll thread, one call at a time, so a back
 * end may create its window and device lazily on the first call and pump its
 * window messages from flip().
 *
 * Two ways to receive geometry. A back end with only draw() gets triangle
 * lists: fixed-function, pre-transformed and vertex-program batches are all
 * transformed on the CPU first and arrive as surface pixels. A back end that
 * also sets draw_raw() gets every batch there instead, untouched by any CPU
 * transform, clipping or screen-space test: the gathered vertices, the
 * register file, the vertex program and its constants, and it does the rest.
 */
#ifndef NV2A_BACKEND_H
#define NV2A_BACKEND_H

#include <stdint.h>

/* The colour surface being drawn into, in real (anti-aliased) pixels.
 * aa_sx/aa_sy give the anti-aliasing factor, so width/aa_sx is the logical
 * size the title thinks it renders at (e.g. 640x480). */
typedef struct {
    uint32_t color_va;          /* guest address of pixel (0,0) */
    uint32_t width, height;     /* clip rectangle size, real pixels */
    uint32_t pitch;             /* bytes per row */
    uint32_t bytes_per_pixel;   /* 2 or 4 */
    uint32_t aa_sx, aa_sy;      /* 1 or 2 each */
    uint32_t clip_x, clip_y;    /* origin of the clip rectangle, real pixels */
} Nv2aSurface;

/* NV097_SET_COLOR_CLEAR_VALUE is in the colour surface's own format (SET_SURFACE_FORMAT bits 0-3: 1/2 X1R5G5B5,
 * 3 R5G6B5, the rest 32-bit); as A8R8G8B8, 16-bit formats opaque. FlatOut clears its R5G6B5 shadow target to
 * 0xFFFF (white); read as A8R8G8B8 that was 0x0000FFFF, cyan, and the ground under the shadow went teal. */
static inline uint32_t nv2a_clear_argb(uint32_t surface_color_format, uint32_t v)
{
    uint32_t r, g, b;
    switch (surface_color_format) {
    case 1: case 2:
        r = (v >> 10) & 0x1F; g = (v >> 5) & 0x1F; b = v & 0x1F;
        return 0xFF000000u | ((r << 3) | (r >> 2)) << 16 | ((g << 3) | (g >> 2)) << 8 | ((b << 3) | (b >> 2));
    case 3:
        r = (v >> 11) & 0x1F; g = (v >> 5) & 0x3F; b = v & 0x1F;
        return 0xFF000000u | ((r << 3) | (r >> 2)) << 16 | ((g << 2) | (g >> 4)) << 8 | ((b << 3) | (b >> 2));
    default:
        return v;
    }
}

/* A texture as the title programmed it. uv in Nv2aVertex are in texels. */
typedef struct {
    uint32_t offset;            /* guest address of texel (0,0) */
    uint32_t width, height;
    uint32_t pitch;             /* linear formats only */
    uint32_t color;             /* NV097 colour-format code */
    uint32_t addr_u, addr_v;    /* NV097 wrap mode per axis (1 wrap, 3 clamp) */
} Nv2aTexture;

typedef struct {
    float    x, y, z;           /* surface pixels; z as the title produced it */
    float    rhw;               /* 1/w, 1 for pre-transformed batches */
    uint32_t diffuse;           /* 0xAARRGGBB */
    float    u, v;              /* texels */
} Nv2aVertex;

/* Render state as the title set it, in NV2A's own (OpenGL) enum values:
 * blend factors GL_ZERO/GL_ONE/0x300..0x308/0x8001..0x8004, equations
 * GL_FUNC_ADD 0x8006 etc., compare functions GL_NEVER 0x200 .. GL_ALWAYS 0x207.
 * color_mask uses NV2A's bytes: A 0x01000000, R 0x00010000, G 0x100, B 0x1. */
typedef struct {
    uint32_t blend_enable, blend_src, blend_dst, blend_eq, blend_color;
    uint32_t alpha_test_enable, alpha_func, alpha_ref;   /* ref 0..255 */
    uint32_t depth_test_enable, depth_func, depth_write;
    uint32_t color_mask;
    uint32_t cull_enable, cull_face, front_face;
    uint32_t zeta_va;                                    /* 0: no depth surface */
    float    depth_min, depth_max;                       /* SET_CLIP_MIN/MAX */
} Nv2aRenderState;

typedef struct {
    const Nv2aVertex  *vertices;    /* triangle list: count is a multiple of 3 */
    uint32_t           count;
    const Nv2aTexture *texture;     /* NULL: untextured */
    const Nv2aRenderState *state;
} Nv2aBatch;

/* Number of vertex attributes (NV097 has 16 slots). */
#define NV2A_RAW_ATTRS 16

/* One batch as the title submitted it (draw_raw). Pointers stay valid only for
 * the call; copy what must outlive it. The executor zero-fills the whole struct
 * before filling it, so it may be compared and copied as bytes. */
typedef struct {
    uint32_t prim;              /* SET_BEGIN_END: 1 points .. 10 polygon */
    uint32_t vertex_count;      /* gathered vertices: max index - min index + 1 */
    uint16_t attr_present;      /* bit a: attribute a has an array */
    /* vertex_count x 16 x float4, [vertex][attribute][component]. An absent
     * attribute holds its current value (SET_VERTEX_DATA*), except when
     * attr_direct is non-zero: then only present, not-direct ones are filled. */
    const float *attrs;
    const uint32_t *indices;    /* rebased: 0 = the lowest index of the batch */
    uint32_t index_count;
    const uint32_t *regs;       /* 0x2000 bytes: regs[m / 4] = last value of 3D method m */
    const uint32_t (*vp_program)[4];   /* transform program slots */
    uint32_t vp_slots;                 /* 136 */
    const float (*vp_consts)[4];       /* transform constants, hardware index */
    uint32_t vp_const_count;           /* 192 */
    Nv2aSurface surface;
    uint32_t color_va, zeta_va; /* resolved colour and depth addresses, 0: none */
    /* 0: pre-transformed (attribute 0 = surface position in real pixels,
     *    w = 1/rhw); 1: fixed function (composite, divide, viewport offset, in
     *    logical pixels); 2: vertex program (the XDK tail leaves oPos in logical
     *    screen space with w the clip w). */
    uint32_t xform;
    float composite[16];        /* clip[i] = sum_j composite[4i + j] * pos[j] */
    float vp_offset[4];         /* SET_VIEWPORT_OFFSET */
    float aa_sx, aa_sy;         /* logical -> real pixels */
    uint32_t vp_start;          /* first program slot */
    uint32_t vp_prog_gen, vp_const_gen;  /* content versions; equal = same; never 0 */
    uint32_t tex_va[4], pal_va[4];       /* per stage image and palette, 0: none */
    uint16_t attr_direct;       /* bit a: attribute a passed as stored (direct[a]) */
    struct {
        const uint8_t *ptr;     /* attribute a of gathered vertex 0; vertex i at ptr + i * stride */
        uint32_t type;          /* NV097 code: 0 D3DCOLOR (B,G,R,A bytes), 1 S1, 2 float, 4 UB, 5 S32K */
        uint32_t size, stride;
    } direct[NV2A_RAW_ATTRS];
    float attr_const[NV2A_RAW_ATTRS][4];  /* current values, by value */
    uint32_t attr_const_gen;    /* changes when any current value does; never 0 */
    /* Vertex-memory epoch: moves on every semaphore release, software-method
     * trap and inline batch. Two batches with equal epochs and equal stored
     * pointers read the same bytes. */
    uint32_t vtx_epoch;
} Nv2aRawBatch;

/* Back-end flags. RAW_DIRECT: draw_raw takes attributes as stored (direct[]);
 * RECOMP_GL_DIRECT=0 turns that off at run time. */
#define NV2A_BACKEND_RAW_DIRECT 0x1u

/* A 2D image copy (NV09F image blit between NV062 surfaces: D3D's CopyRects). Positions and sizes in pixels of
 * the surfaces' memory (real pixels: a 2x anti-aliased 640 surface is 1280 wide). */
typedef struct {
    uint32_t src_va, dst_va;    /* guest addresses of pixel (0, 0) */
    uint32_t src_pitch, dst_pitch;
    uint32_t format, bpp;       /* NV062 colour format, bytes per pixel */
    uint32_t sx, sy, dx, dy, w, h;
} Nv2aCopyRect;

typedef struct {
    /* flags: CLEAR_SURFACE bits (Z 0x1, stencil 0x2, colour 0xF0).
     * zstencil: SET_ZSTENCIL_CLEAR_VALUE (depth in the top 24 bits for Z24S8). */
    void (*clear)(const Nv2aSurface *s, const Nv2aRenderState *rs,
                  uint32_t flags, uint32_t argb, uint32_t zstencil);
    void (*draw)(const Nv2aSurface *s, const Nv2aBatch *b);
    void (*flip)(void);
    /* Optional. When set, every batch goes here instead of draw(). */
    void (*draw_raw)(const Nv2aRawBatch *b);
    uint32_t flags;             /* NV2A_BACKEND_* */
    /* Optional. A 2D copy whose source the back end holds (a surface it rendered: its pixels are not in guest
     * memory): 1 when it made the copy, 0 to let the executor copy the guest bytes. */
    int (*copy_rect)(const Nv2aCopyRect *c);
} Nv2aBackend;

/* Non-zero when the title was told the TV is 16:9 (kernel_xbox.c). */
int xbox_video_widescreen(void);
/* The picture's shape, width / height. The setting (the Picture row), as it is now: */
double xbox_video_aspect(void);
void xbox_video_set_aspect(double want);
/* and the shape of one frame (frame_shape.h). The game draws the current frame for this one: */
double xbox_video_frame_aspect(void);
/* The game ends a frame, at its Swap; next_fence: the number D3D gives its next fence (by_fence 0: not known). */
void xbox_video_frame_end(int by_fence, uint32_t next_fence);
/* Renderer: the flip of the Swap that wrote swap_fence, then the shape its frame was drawn for. */
void xbox_video_flip(uint32_t swap_fence);
double xbox_video_shown_aspect(void);

/* One byte per 64-byte block of the register file (128 bytes). The executor
 * sets a byte when a register in its block changes value; the back end reads
 * and clears them. */
uint8_t *nv2a_pb_reg_dirty(void);

/* Register (or, with NULL, remove) the back end. Call before the title starts
 * submitting work; the executor must also be enabled (RECOMP_PB_EXEC). */
void nv2a_backend_register(const Nv2aBackend *backend);

/* Decode a whole texture to 0xAARRGGBB, row-major, width*height entries.
 * Handles every format the executor can sample (swizzled, linear, DXT).
 * Returns 0 if the format is not supported. */
int nv2a_backend_decode_texture(const Nv2aTexture *tex, uint32_t *argb_out);

/* Where BACK_END_WRITE_SEMAPHORE_RELEASE (0x1D70) values land: the guest VA
 * of the semaphore the title reads GPU progress from (for XDK D3D, the
 * pointer at device+0x30). The executor writes each release there once it
 * has executed everything before it -- which is
 * what lets D3D's fence waits and ring-space checks see real progress.
 *
 * ponytail: the title supplies the address instead of the executor resolving
 * the semaphore context DMA object through RAMIN. */
void nv2a_pb_set_semaphore_target(uint32_t guest_va);

/* The last fence number released before the Swap of the flip being run (its FLIP_INCREMENT_WRITE): XDK D3D's Swap
 * writes one just before it. Taken there and not at FLIP_STALL, which D3D may hold back until the next frame sets its
 * render target. Executor thread, so also in the back end's flip(). */
uint32_t nv2a_pb_swap_fence(void);

#endif /* NV2A_BACKEND_H */
