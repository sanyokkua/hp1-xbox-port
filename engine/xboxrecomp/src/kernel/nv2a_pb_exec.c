/**
 * Execute the parts of the title's pushbuffer that produce visible pixels.
 *
 * The title builds NV2A commands in guest RAM and advances DMA_PUT; without
 * something consuming them the framebuffer stays whatever it was, which is how
 * a fully booted title renders a black screen. This walks the same command
 * stream nv2a_pb_scan.c surveys and carries out the subset that decides what is
 * on screen: which surface is being drawn into, and clearing it.
 *
 * It also rasterises geometry, but only the part that can be drawn honestly:
 * batches whose attribute 0 is already in screen space, flat-shaded, straight
 * into the same guest framebuffer the clear writes. Titles draw their UI, HUD
 * and 2D overlays that way, so it is the first geometry to appear. Batches that
 * need a vertex program executed are counted and skipped rather than drawn
 * somewhere wrong -- see raster_batch(). Texturing, depth and vertex programs
 * are still a renderer, not a command decoder; the upgrade path is the D3D11
 * translator in src/nv2a/nv2a_pgraph_d3d11.c.
 *
 * Everything this does not handle is counted and ranked by
 * nv2a_pb_exec_report(), so what remains is a list rather than a guess.
 *
 * Enabled with RECOMP_PB_EXEC. RECOMP_RASTER_TEST draws one known triangle
 * after every clear, which separates "the pixel path is broken" from "the title
 * has not given us any vertices". RECOMP_FB_DUMP=<prefix> writes the surface to
 * <prefix>NNN.bmp, so the result can be looked at without a display.
 */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "kernel.h"   /* XBOX_CONTIG_BASE / XBOX_CONTIG_SIZE */
#include "xbox_memory_layout.h"   /* xbox_Nv2aFrameCounterFlip */
#include "xbox_phys_tag.h"
/* The swizzle decoder the D3D8 layer already uses -- one implementation of
 * Morton order, not a second one that can disagree with it. */
#include "../d3d/d3d8_swizzle.h"
#include "nv2a_2d.h"
#include "nv2a_backend.h"
#include "nv2a_clear_latch.h"
#include "nv2a_vsh.h"
#include "nv2a_vtx.h"

extern ptrdiff_t xbox_GetMemoryOffset(void);
extern void xbox_FramebufferWindowSet(uint32_t fb_va, uint32_t pitch);
extern void xbox_FramebufferWindowStart(void);
extern void xbox_FramebufferWindowPresent(uint32_t fb_va, uint32_t pitch);
extern uint32_t g_xbox_image_lo, g_xbox_image_hi;
extern int xbox_log_quiet(void);
extern void xbox_set_irq_line(uint32_t vector, int level);

/* Switches. Each is read once per process, the "not set" answer included:
 * getenv walks the whole environment, and these tests sit on the method path,
 * which runs millions of times a second while a level loads -- on the thread
 * that also acknowledges the GPU. Unset or empty means the default; otherwise
 * a first character other than '0' means on. */
static int env_switch(const char *name, int dflt)
{
    const char *v = getenv(name);
    if (!v || !*v)
        return dflt;
    return *v != '0';
}

#define CACHED_SWITCH(fn, name, dflt)                    \
    static int fn(void)                                  \
    {                                                    \
        static int v = -1;                               \
        if (v < 0)                                       \
            v = env_switch(name, dflt);                  \
        return v;                                        \
    }
CACHED_SWITCH(sw_verbose, "RECOMP_PB_EXEC_VERBOSE", 0)
CACHED_SWITCH(sw_ffp_trace, "RECOMP_FFP_TRACE", 0)
CACHED_SWITCH(sw_vp, "RECOMP_VP", 1)
CACHED_SWITCH(sw_inline_ff, "RECOMP_INLINE_FF", 1)
CACHED_SWITCH(sw_cull, "RECOMP_CULL", 1)
CACHED_SWITCH(sw_cull_check, "RECOMP_CULL_CHECK", 0)
CACHED_SWITCH(sw_cull_trace, "RECOMP_CULL_TRACE", 0)
CACHED_SWITCH(sw_draw_stats, "RECOMP_DRAW_STATS", 0)
CACHED_SWITCH(sw_gl_direct, "RECOMP_GL_DIRECT", 1)
CACHED_SWITCH(sw_skip_trace, "RECOMP_SKIP_TRACE", 0)
CACHED_SWITCH(sw_tex_stats, "RECOMP_TEX_STATS", 0)
CACHED_SWITCH(sw_pb_2d, "RECOMP_PB_2D", 0)
/* Would writing this surface land on the title's own image?
 *
 * NV097_SET_SURFACE_COLOR_OFFSET is an offset within the colour DMA object,
 * not a guest virtual address, and this executor has always used it as one.
 * That is harmless while the two happen to agree and catastrophic when they do
 * not: the Xbox Dashboard names surface 0x00088000 at 1280x960x4, so clearing
 * it wrote 4.9 MB of opaque black from 0x00088000 to 0x00538000 -- straight
 * over its own code, its D3D context at 0x000BBFC0 and the register-block
 * pointer at 0x000BE2C4. The symptom was a title that submitted one perfect
 * frame and then spun forever in a pushbuffer-full loop, three layers away,
 * with every D3D global reading 0xFF000000: the clear colour.
 *
 * So refuse, and say so. Getting the address right needs the DMA object base
 * this ignores (NV097_SET_CONTEXT_DMA_COLOR); until that exists, writing
 * nothing is strictly better than writing over the guest, and a title that
 * cannot draw is easier to debug than one that has been overwritten.
 */
static int surface_hits_image(uint32_t base, uint32_t bytes)
{
    if (!g_xbox_image_hi || !bytes)
        return 0;
    return base < g_xbox_image_hi && base + bytes > g_xbox_image_lo;
}

/* Where a DMA-object offset actually lives.
 *
 * NV097_SET_SURFACE_COLOR_OFFSET is an offset inside the colour DMA object,
 * and for a framebuffer that object covers physical memory -- so the offset
 * is a physical address, not a guest VA. Those are the same number in this
 * runtime, which is why treating it as a VA works until it does not: on
 * hardware the image is mapped at VA 0x00010000 from arbitrary physical
 * pages, so a framebuffer at physical 0x84000 does not overlap it. Here it
 * would.
 *
 * The title tells us which it is by where it allocated. Half-Life 2's
 * framebuffer comes from MmAllocateContiguousMemory, which this runtime
 * serves from the window at XBOX_CONTIG_BASE, so physical P is visible at
 * XBOX_CONTIG_BASE + P -- clear of the image, and the same bytes the title's
 * own writes and the framebuffer window reach.
 *
 * So: use the offset as a VA when that is credible, and fall back to the
 * physical mirror exactly when it is not. Titles whose surfaces already sit
 * in ordinary RAM (Wreckless renders to the tiled alias of physical
 * 0x01954000) keep the first path and are unaffected.
 */
static uint32_t dma_resolve(uint32_t offset)
{
    /* Ordinary RAM, as MmGetPhysicalAddress tags it (xbox_phys_tag.h). */
    if (xbox_phys_is_lowram(offset))
        return xbox_phys_lowram_va(offset);
    /* Did this runtime hand the offset out as contiguous memory? Then the
     * bytes live in the window, and that is not a guess: the arena is a bump
     * allocator from XBOX_CONTIG_BASE, so everything below its high-water
     * mark is memory some MmAllocateContiguousMemory call returned. The
     * title's own writes go through the window, so the executor's must too.
     *
     * Checking this BEFORE the image test is the whole point. The image test
     * only catches an offset that would land on the title's code, and whether
     * it does is an accident of where the image happens to end: Half-Life 2's
     * colour surface is physical 0x00A6C000, which clears the image by 700 KB.
     * So it looked like an ordinary VA, and the executor cleared 1.2 MB of
     * black straight through the guest heap -- which faulted the title three
     * frames later on a pointer that had been overwritten, while the real
     * framebuffer at 0x80A6C000 stayed untouched and the screen stayed black. */
    if (xbox_ContiguousIsPhysical(offset))
        return XBOX_CONTIG_BASE + offset;
    /* Below the image base there is only page zero and the fake TIB, never a
     * surface or texture: such an offset is contiguous memory handed out
     * before the arena moved above the image. */
    if (offset && offset < 0x10000u)
        return XBOX_CONTIG_BASE + offset;
    if (!surface_hits_image(offset, 1))
        return offset;
    if ((uint64_t)offset < XBOX_CONTIG_SIZE)
        return XBOX_CONTIG_BASE + offset;
    return offset;                         /* nothing better to offer */
}

static int surface_write_refused(uint32_t base, uint32_t bytes, const char *what)
{
    static int said;

    if (!surface_hits_image(base, bytes))
        return 0;
    if (!said) {
        said = 1;
        fprintf(stderr,
                "  [GPU] REFUSING to %s surface 0x%08X..0x%08X: that overlaps "
                "the loaded image (0x%08X..0x%08X).\n"
                "  [GPU]   SET_SURFACE_COLOR_OFFSET is a DMA-object offset, not "
                "a guest VA, and this executor treats it as one. Writing here "
                "would destroy the title's own code and globals.\n",
                what, base, base + bytes, g_xbox_image_lo, g_xbox_image_hi);
        fflush(stderr);
    }
    return 1;
}

/* NV097 methods this executor acts on. */
/* Blending. The pair this title programs, read from its own pushbuffer
 * rather than guessed: BLEND_ENABLE written 1168 times and left on,
 * SFACTOR 0x0302 (SRC_ALPHA) and DFACTOR 0x0303 (ONE_MINUS_SRC_ALPHA).
 * ALPHA_TEST_ENABLE is written 390 times and left at zero, so this is
 * blending and not an alpha test. */
#define NV097_SET_BLEND_ENABLE            0x0304
#define NV097_SET_BLEND_FUNC_SFACTOR      0x0344
#define NV097_SET_BLEND_FUNC_DFACTOR      0x0348
#define NV_BLEND_SRC_ALPHA                0x0302
#define NV_BLEND_ONE_MINUS_SRC_ALPHA      0x0303

#define NV097_SET_SURFACE_CLIP_HORIZONTAL 0x0200
#define NV097_SET_SURFACE_CLIP_VERTICAL   0x0204
#define NV097_SET_SURFACE_FORMAT          0x0208
#define NV097_SET_SURFACE_PITCH           0x020C
#define NV097_SET_SURFACE_COLOR_OFFSET    0x0210
#define NV097_SET_COLOR_CLEAR_VALUE       0x1D90
#define NV097_CLEAR_SURFACE               0x1D94
#define NV097_SET_VERTEX_DATA_ARRAY_OFFSET 0x1720   /* +i*4, 16 attributes */
#define NV097_SET_VERTEX_DATA_ARRAY_FORMAT 0x1760   /* +i*4 */
#define NV097_SET_BEGIN_END               0x17FC
#define NV097_SET_TEXTURE_OFFSET          0x1B00   /* +i*0x40 */
#define NV097_SET_TEXTURE_FORMAT          0x1B04
#define NV097_SET_TEXTURE_ADDRESS         0x1B08
#define NV097_SET_TEXTURE_CONTROL1        0x1B10
#define NV097_SET_TEXTURE_IMAGE_RECT      0x1B1C
/* The buffer flip. A title double-buffers by telling the GPU which buffer
 * the CRTC reads and which it draws into, advancing the write index and
 * then stalling until the flip has happened. Ignoring these means the
 * stall never clears: Half-Life 2's loader submits its initialisation,
 * asks for a flip, and waits for it in a loop that makes no kernel calls
 * and burns no dispatch, which reads as a hang with no cause.
 *
 * ponytail: the flip completes the moment it is asked for, because there is
 * no scanout to be in the middle of. That makes every frame land instantly
 * and a title that paces itself on the flip runs as fast as it can draw.
 * Pacing wants the vblank clock in the kernel, not a sleep in here. */
#define NV097_SET_FLIP_READ               0x0120
#define NV097_SET_FLIP_WRITE              0x0124
#define NV097_SET_FLIP_MODULO             0x0128
#define NV097_FLIP_INCREMENT_WRITE        0x012C
#define NV097_FLIP_STALL                  0x0130
#define NV097_ARRAY_ELEMENT16             0x1800
/* Draw a run of vertices straight out of the arrays, with no index list:
 * bits 0..23 are the first vertex, bits 24..31 the count minus one. It may
 * appear several times inside one BEGIN_END to draw a longer run. */
#define NV097_DRAW_ARRAYS                 0x1810
#define NV097_INLINE_ARRAY                0x1818
/* Immediate-mode vertices. SET_VERTEX3F/4F carry the position, and writing
 * its last component completes a vertex using whatever the SET_VERTEX_DATA*
 * registers currently hold for the other attributes. This is how Half-Life
 * 2's Xbox loader and the game's own 2D drawing submit every quad -- neither
 * uses INLINE_ARRAY -- so without these the executor saw SET_BEGIN_END pairs
 * with nothing attached and reported `draws 0` while a million and a half
 * textured quads a minute went past it. */
#define NV097_SET_VERTEX3F                0x1500   /* +0..0x08, 3 floats */
#define NV097_SET_VERTEX4F                0x1518   /* +0..0x0C, 4 floats */
#define NV097_SET_VERTEX_DATA2F_M         0x1880   /* + attr*8,  2 floats */
#define NV097_SET_VERTEX_DATA4F_M         0x1A00   /* + attr*16, 4 floats */
#define NV097_SET_VERTEX_DATA4UB          0x1940   /* + attr*4,  D3DCOLOR */
#define NV097_SET_VERTEX_DATA2S           0x1900   /* + attr*4,  2 shorts */
#define NV097_SET_VERTEX_DATA4S_M         0x1980   /* + attr*8,  4 shorts */

/* One immediate vertex, as this file packs it for the shared draw path:
 * position float4, diffuse D3DCOLOR, texcoord0 float2. */
#define IMM_VERTEX_DWORDS 7

#define NV097_CLEAR_COLOR_MASK            0xF0   /* R,G,B,A bits */

/* One vertex attribute stream, as the title describes it. Attribute 0 is
 * position; the rest are colours, texture coordinates and so on. */
typedef struct {
    uint32_t offset;      /* guest address of element 0 */
    uint32_t type;        /* NV097 data type nibble */
    uint32_t size;        /* components per element */
    uint32_t stride;      /* bytes between elements */
} VertexAttr;

#define NV_VERTEX_ATTRS 16
#define NV_MAX_INDICES  65536
#define NV_MAX_INLINE   65536           /* dwords of INLINE_ARRAY per batch */

/* Texture stage 0, decoded from what the title programmed.
 *
 * Only stage 0: it is the only one the dashboard configures, and a stage
 * nothing writes to is a stage nothing can be sampled from. The rest arrive
 * as unhandled methods and are counted as such, which is how the next title
 * that needs them will say so. */
typedef struct {
    uint32_t offset;                    /* guest address of texel (0,0)  */
    uint32_t width, height;             /* from IMAGE_RECT               */
    uint32_t pitch;                     /* bytes per row, from CONTROL1  */
    uint32_t color;                     /* NV097 colour-format code      */
    uint32_t addr_u, addr_v;            /* wrap mode per axis            */
    int      valid;
} Texture;

static struct {
    VertexAttr attr[NV_VERTEX_ATTRS];
    uint32_t   prim;                    /* SET_BEGIN_END parameter, 0 = ended */
    uint32_t   idx[NV_MAX_INDICES];   /* DRAW_ARRAYS starts are 24-bit */
    uint32_t   idx_count;
    /* INLINE_ARRAY payload: vertices written straight into the pushbuffer
     * instead of into a buffer the title points at. Same vertex format, a
     * different place to read them from. */
    uint32_t   inline_buf[NV_MAX_INLINE];
    uint32_t   inline_count;
    /* Current values of the immediate-mode attributes, and how many complete
     * vertices they have produced in this batch. */
    float      imm_pos[4];
    uint32_t   imm_diffuse;
    /* What an attribute reads when it has no array (SET_VERTEX_DATA*), and one
     * version number for all of them (0: not set up yet). */
    float      attr_const[NV_VERTEX_ATTRS][4];
    uint32_t   attr_const_gen;
    float      imm_tex[2];
    uint32_t   imm_count;
    int        inline_active;
    uint32_t   draws, verts, nonzero_draws;
    float      min_x, max_x, min_y, max_y;
    uint32_t color_offset, color_base, pitch, format;
    /* The surface the last batch actually drew into. A double-buffered title
     * has already pointed color_offset at the next buffer and cleared it by
     * the time the flip arrives, so dumping the current one dumps the frame
     * that has not been drawn yet -- which is how a correctly rendered
     * sequence came out as 12 black BMPs. */
    uint32_t drawn_offset;
    uint32_t drawn_pitch;
    int      flip_shown;                /* a flip has presented a drawn surface */
    uint64_t pixels;
    uint32_t pixel_max;   /* brightest value any pixel write carried */
    uint32_t clip_x, clip_w, clip_y, clip_h;
    uint32_t clear_color;
    uint32_t clears, unhandled_total;
    uint32_t flip_read, flip_write, flip_modulo, flips;
    uint32_t tris_drawn, tris_skipped_offscreen, batches_untransformed;
    /* Why a batch came out flat. "Untextured" has two causes that look
     * identical on screen and want opposite fixes: the batch carried no
     * texture coordinates, or it did and the stage was not usable. */
    uint32_t batches_textured, batches_no_uv, batches_no_tex;
    uint32_t blend_enable, blend_sfactor, blend_dfactor;
    Texture  tex;
    Nv2aRenderState rs;                 /* handed to a back end */
    uint32_t zstencil_clear;            /* SET_ZSTENCIL_CLEAR_VALUE */
    uint32_t clip_raw_h, clip_raw_v;    /* SET_SURFACE_CLIP_* as sent */
    float    aa_sx, aa_sy;              /* anti-aliasing scale of the surface */
    float    composite[16];
    float    vp_offset[4];              /* SET_VIEWPORT_OFFSET */
    uint32_t tmode;                /* SET_TRANSFORM_EXECUTION_MODE */
    int      composite_set;
    uint32_t batches_ffp;
} s_gpu;

/* Unhandled methods, ranked. The interesting output is not that something was
 * skipped but which things dominate, because that is the order to implement
 * them in. */
#define PB_EXEC_MAX_UNHANDLED 2048
typedef struct { uint32_t method, count, last_param; } PbUnhandled;
static PbUnhandled s_unhandled[PB_EXEC_MAX_UNHANDLED];
static int s_unhandled_count;

/* Every texture-stage register, as the title last set it.
 * Texturing is not implemented yet; knowing which formats and sizes a title
 * actually programs is what decides which ones are worth implementing. */
#define NV_TEX_FIRST 0x1B00
#define NV_TEX_LAST  0x1BFC
static uint32_t s_tex_reg[(NV_TEX_LAST - NV_TEX_FIRST) / 4 + 1];
static uint8_t  s_tex_set[(NV_TEX_LAST - NV_TEX_FIRST) / 4 + 1];

/* Formats whose dimensions come from the format word and whose coordinates
 * arrive normalised, rather than from a pitch and SET_TEXTURE_IMAGE_RECT with
 * coordinates in texels. Swizzled and block-compressed are both in this group,
 * and every place that used to test only for swizzled needs the pair. */
static int tex_size_from_format(uint32_t fmt)
{
    return d3d8_format_is_swizzled(fmt) || d3d8_format_dxt_block_bytes(fmt);
}

static void record_tex_reg(uint32_t method, uint32_t param)
{
    s_tex_reg[(method - NV_TEX_FIRST) / 4] = param;
    s_tex_set[(method - NV_TEX_FIRST) / 4] = 1;
    /* A pitch is a linear texture's property. A swizzled one has no rows and
     * so no pitch, and requiring one here refused every swizzled texture --
     * which is nearly all of them, since swizzled is the Xbox default. That
     * left the title's own textures unsampled and every textured quad drawn in
     * flat vertex colour. */
    s_gpu.tex.valid = s_gpu.tex.offset && s_gpu.tex.width && s_gpu.tex.height
                   && (tex_size_from_format(s_gpu.tex.color)
                       || s_gpu.tex.pitch);
}

/* Every distinct texture a batch was drawn with, and how many batches used it.
 *
 * The per-draw verbose print shows the first few draws of the first frame,
 * which is enough to see that texturing works at all and not enough to answer
 * "is a font page ever bound". This is the same shape as the unhandled-method
 * table below it: a small set, ranked, printed with the rest of the report. */
#define PB_EXEC_MAX_TEXTURES 64
typedef struct {
    uint32_t offset, color, width, height, batches;
} PbTexUse;
static PbTexUse s_tex_use[PB_EXEC_MAX_TEXTURES];
static int s_tex_use_count;

/* Defined below, next to the sampler it goes through. */
static void dump_texture_bmp(uint32_t seq);

/* Repeat dumps are numbered from well past the first-use sequence, so a
 * listing sorts them after the textures they came from and no first-use file
 * is ever overwritten by one. */
#define TEX_DUMP_SEQ_BASE 1000u
#define TEX_DUMP_SEQ_MAX  40u

static void note_texture_use(void)
{
    int i;

    if (!s_gpu.tex.valid)
        return;
    for (i = 0; i < s_tex_use_count; i++) {
        if (s_tex_use[i].offset == s_gpu.tex.offset
         && s_tex_use[i].color  == s_gpu.tex.color) {
            s_tex_use[i].batches++;
            /* Dump a surface that is redrawn, every Nth time it is bound.
             *
             * First use alone cannot tell a decode error that is wrong in
             * every frame from one that accumulates across them. A block
             * transform that is wrong is wrong on its own, in the keyframe
             * as much as anywhere; motion compensation that is wrong starts
             * from a clean keyframe and smears further with each predicted
             * frame after it. In a single frame the two look identical, and
             * in a sequence they look nothing alike -- so the sequence is
             * what has to be captured.
             *
             * It belongs on this side of the return: a video surface keeps
             * one address for the whole film, so after the first frame it is
             * only ever found here, and the first-use dump below never fires
             * for it again. RECOMP_TEX_DUMP_EVERY=<n> sets the interval, and
             * RECOMP_TEX_DUMP still names the files. */
            {
                static int every = -1;
                static unsigned binds, seq;
                if (every < 0) {
                    const char *e = getenv("RECOMP_TEX_DUMP_EVERY");
                    every = e ? atoi(e) : 0;
                }
                if (every > 0 && ++binds % (unsigned)every == 0
                    && seq < TEX_DUMP_SEQ_MAX)
                    dump_texture_bmp(TEX_DUMP_SEQ_BASE + seq++);
            }
            return;
        }
    }
    if (s_tex_use_count < PB_EXEC_MAX_TEXTURES) {
        s_tex_use[s_tex_use_count].offset  = s_gpu.tex.offset;
        s_tex_use[s_tex_use_count].color   = s_gpu.tex.color;
        s_tex_use[s_tex_use_count].width   = s_gpu.tex.width;
        s_tex_use[s_tex_use_count].height  = s_gpu.tex.height;
        s_tex_use[s_tex_use_count].batches = 1;
        s_tex_use_count++;
        dump_texture_bmp((uint32_t)s_tex_use_count - 1);
    }
}

/* The last value written to every 3D-class method, regs[method / 4]. The
 * Metal renderer reads its state from here rather than from decoded fields. */
static uint32_t s_reg[0x2000 / 4];
/* One byte per 64 bytes of s_reg, set when a register in the block changes;
 * the renderer reads and clears them. All start set. */
static uint8_t  s_regblk_dirty[sizeof s_reg / 64];
static int      s_regblk_ready;
/* Moves whenever vertex memory may have been reused (see Nv2aRawBatch). */
static uint32_t s_vmem_epoch;

uint8_t *nv2a_pb_reg_dirty(void)
{
    if (!s_regblk_ready) {
        memset(s_regblk_dirty, 1, sizeof s_regblk_dirty);
        s_regblk_ready = 1;
    }
    return s_regblk_dirty;
}

static void reg_store(uint32_t method, uint32_t param)
{
    uint32_t w = (method & 0x1FFC) / 4;
    if (s_reg[w] != param) {
        s_reg[w] = param;
        nv2a_pb_reg_dirty()[w >> 4] = 1;
    }
}

static float reg_f(uint32_t method) { float f; memcpy(&f, &s_reg[method / 4], 4); return f; }

static uint32_t s_sem_va;
/* Set by the game thread (the D3D fence hook), read by the executor thread: an atomic word. */
void nv2a_pb_set_semaphore_target(uint32_t guest_va) { __atomic_store_n(&s_sem_va, guest_va, __ATOMIC_RELEASE); }
/* Slot + 1 of each method in s_unhandled, so counting one is not a search. */
static uint16_t s_unhandled_slot[0x2000 / 4];

static void note_unhandled(uint32_t method, uint32_t param)
{
    uint16_t *slot = &s_unhandled_slot[(method & 0x1FFC) / 4];

    s_gpu.unhandled_total++;
    if (*slot) {
        s_unhandled[*slot - 1].count++;
        s_unhandled[*slot - 1].last_param = param;
        return;
    }
    if (s_unhandled_count < PB_EXEC_MAX_UNHANDLED) {
        s_unhandled[s_unhandled_count].method = method;
        s_unhandled[s_unhandled_count].count = 1;
        s_unhandled[s_unhandled_count].last_param = param;
        s_unhandled_count++;
        *slot = (uint16_t)s_unhandled_count;
    }
}

/* Read attribute `a` of vertex `index` as floats. Only the float and the
 * normalised-byte types appear in practice; anything else returns 0 so a
 * caller sees a degenerate vertex rather than reading past the array. */
static int fetch_attr(const VertexAttr *a, uint32_t index, float out[4])
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    const uint8_t *p;
    uint32_t i;

    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    if (!a->size || !a->stride)
        return 0;
    if (s_gpu.inline_active) {
        /* The batch arrived as INLINE_ARRAY, so `offset` is a byte offset into
         * the buffered payload rather than a guest address -- and 0 is a legal
         * one there, which is why the offset test is on the other side of this
         * branch. */
        size_t at = (size_t)a->offset + (size_t)index * a->stride;
        if (at + 4 > (size_t)s_gpu.inline_count * 4)
            return 0;
        p = (const uint8_t *)s_gpu.inline_buf + at;
    } else {
        if (!a->offset)
            return 0;
        p = mem + a->offset + (size_t)index * a->stride;
    }

    switch (a->type) {
    case 0:                                  /* D3DCOLOR */
        /* A DWORD 0xAARRGGBB, so little-endian bytes are B,G,R,A -- not the
         * component order of every other format here. Returned as R,G,B,A so
         * callers need not know which format the title chose. */
        out[0] = (float)p[2] / 255.0f;
        out[1] = (float)p[1] / 255.0f;
        out[2] = (float)p[0] / 255.0f;
        out[3] = (float)p[3] / 255.0f;
        return 1;
    case 2:                                  /* float */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = ((const float *)p)[i];
        return 1;
    case 4:                                  /* unsigned byte, normalised */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = (float)p[i] / 255.0f;
        return 1;
    case 1:                                  /* S1, S32K, packed normal */
    case 5:
    case 6:
        return nv2a_attr_decode(a->type, a->size, p, out);
    default:
        return 0;
    }
}

/* The clip rectangle in real pixels. SET_SURFACE_FORMAT bits 12-15 give the
 * anti-aliasing: 0 none, 1 two samples across, 2 two by two. The title sets
 * its clip and composite matrix for the logical surface, so a 2x2 surface's
 * clip is twice as wide and high, and positions are scaled up the same way. */
static void surface_apply_clip(void)
{
    uint32_t aa = (s_gpu.format >> 12) & 0xF;
    uint32_t sx = aa ? 2 : 1, sy = aa == 2 ? 2 : 1;

    s_gpu.aa_sx = (float)sx;
    s_gpu.aa_sy = (float)sy;

    s_gpu.clip_x = (s_gpu.clip_raw_h & 0xFFFF) * sx;
    s_gpu.clip_w = ((s_gpu.clip_raw_h >> 16) & 0xFFFF) * sx;
    s_gpu.clip_y = (s_gpu.clip_raw_v & 0xFFFF) * sy;
    s_gpu.clip_h = ((s_gpu.clip_raw_v >> 16) & 0xFFFF) * sy;
}

/* ── Transform program memory and the batch's transform ──────────────────
 *
 * SET_TRANSFORM_PROGRAM (0x0B00..0x0B7C) and SET_TRANSFORM_CONSTANT
 * (0x0B80..0x0BFC) carry 32 words per method run: word i goes to component
 * i % 4 of the slot (constant) being loaded, which moves on after component 3.
 * The LOAD methods set where loading starts, PROGRAM_START where execution
 * does. D3D's constant c0 is hardware constant 96.
 *
 * The generations say "same contents" to a back end (equal = identical, never
 * 0); the stamp moves on every change and once per batch, and keys the CPU
 * interpreter's per-vertex cache. */
#define NV097_SET_TRANSFORM_PROGRAM      0x0B00
#define NV097_SET_TRANSFORM_CONSTANT     0x0B80
#define NV097_SET_TRANSFORM_EXEC_MODE    0x1E94
#define NV097_SET_TRANSFORM_PROGRAM_LOAD 0x1E9C
#define NV097_SET_TRANSFORM_PROGRAM_START 0x1EA0
#define NV097_SET_TRANSFORM_CONSTANT_LOAD 0x1EA4

static struct {
    uint32_t prog[NV2A_VSH_SLOTS][4];
    float    cst[NV2A_VSH_CONSTS][4];
    uint32_t load, cload, start;
    uint32_t pgen, cgen, stamp;
} s_xfp = { .pgen = 1, .cgen = 1 };

static uint32_t gen_next(uint32_t g)
{
    return g + 1 ? g + 1 : 1;
}

static void xfp_const_word(uint32_t method, uint32_t param)
{
    uint32_t comp = ((method - NV097_SET_TRANSFORM_CONSTANT) / 4) & 3;
    if (s_xfp.cload < NV2A_VSH_CONSTS)
        memcpy(&s_xfp.cst[s_xfp.cload][comp], &param, 4);
    if (comp == 3)
        s_xfp.cload++;
}

/* The viewport methods write the transform context (nv2a_xfctx_viewport_slot). */
static int xfp_viewport_method(uint32_t method, uint32_t param)
{
    int slot = nv2a_xfctx_viewport_slot(method);
    if (slot < 0)
        return 0;
    memcpy(&s_xfp.cst[slot][(method & 0xF) / 4], &param, 4);
    s_xfp.cgen = gen_next(s_xfp.cgen);
    s_xfp.stamp++;
    return 1;
}

/* The program and constant methods. 1 if `method` was one of them. */
static int xfp_method(uint32_t method, uint32_t param)
{
    if (method >= NV097_SET_TRANSFORM_PROGRAM && method < NV097_SET_TRANSFORM_CONSTANT) {
        uint32_t comp = ((method - NV097_SET_TRANSFORM_PROGRAM) / 4) & 3;
        if (s_xfp.load < NV2A_VSH_SLOTS)
            s_xfp.prog[s_xfp.load][comp] = param;
        if (comp == 3)
            s_xfp.load++;
        s_xfp.pgen = gen_next(s_xfp.pgen);
    } else if (method >= NV097_SET_TRANSFORM_CONSTANT && method < NV097_SET_TRANSFORM_CONSTANT + 0x80) {
        xfp_const_word(method, param);
        s_xfp.cgen = gen_next(s_xfp.cgen);
    } else if (method == NV097_SET_TRANSFORM_PROGRAM_LOAD) {
        s_xfp.load = param;
        return 1;
    } else if (method == NV097_SET_TRANSFORM_PROGRAM_START) {
        s_xfp.start = param;
        s_xfp.pgen = gen_next(s_xfp.pgen);
    } else if (method == NV097_SET_TRANSFORM_CONSTANT_LOAD) {
        s_xfp.cload = param;
        return 1;
    } else {
        return 0;
    }
    s_xfp.stamp++;
    return 1;
}

/* Power-on current values of the 16 vertex attributes: slot 3 (diffuse) is
 * opaque white, every other slot (0, 0, 0, 1). Copied in by gpu_power_on(). */
#define CV_ZW { 0.0f, 0.0f, 0.0f, 1.0f }
#define CV_WHITE { 1.0f, 1.0f, 1.0f, 1.0f }
static const float k_current_value_reset[NV_VERTEX_ATTRS][4] = {
    CV_ZW, CV_ZW, CV_ZW, CV_WHITE, CV_ZW, CV_ZW, CV_ZW, CV_ZW,
    CV_ZW, CV_ZW, CV_ZW, CV_ZW, CV_ZW, CV_ZW, CV_ZW, CV_ZW,
};
#undef CV_ZW
#undef CV_WHITE

/* Does the batch run the vertex program? (RECOMP_VP=0: treat it as not
 * transformable.) */
static int uses_program(void)
{
    return (s_gpu.tmode & 3) == 2 && sw_vp();
}

/* Does the fixed-function unit transform it? Once a composite matrix exists and
 * the program is off, yes -- for immediate and INLINE_ARRAY vertices too:
 * D3D's pre-transformed vertices go through D3D's own pass-through program, so
 * in fixed-function mode the NV2A transforms everything it is given.
 * RECOMP_INLINE_FF=0 restores the older rule (inline vertices pre-transformed). */
static int uses_fixed_function(void)
{
    return s_gpu.composite_set && (s_gpu.tmode & 3) != 2
        && (sw_inline_ff() || !s_gpu.inline_active);
}

static uint32_t xform_kind(void)
{
    return uses_program() ? 2u : uses_fixed_function() ? 1u : 0u;
}

/* The CPU interpreter's results for the current batch, by vertex index. */
#define INTERP_SLOTS 65536u
typedef struct { uint32_t stamp; Nv2aVshResult r; } InterpSlot;
static InterpSlot *s_interp_cache;

static const Nv2aVshResult *interp_vertex(uint32_t index)
{
    static Nv2aVshResult spare;
    float in[NV_VERTEX_ATTRS][4];
    Nv2aVshResult *r = &spare;
    uint32_t a;

    if (index < INTERP_SLOTS) {
        if (!s_interp_cache)
            s_interp_cache = (InterpSlot *)calloc(INTERP_SLOTS, sizeof *s_interp_cache);
        if (s_interp_cache) {
            InterpSlot *e = &s_interp_cache[index];
            if (e->stamp == s_xfp.stamp + 1u)
                return &e->r;
            e->stamp = s_xfp.stamp + 1u;
            r = &e->r;
        }
    }
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (!fetch_attr(&s_gpu.attr[a], index, in[a]))
            memcpy(in[a], s_gpu.attr_const[a], sizeof in[a]);
    if (nv2a_vsh_run((const uint32_t (*)[4])s_xfp.prog, s_xfp.start, (const float (*)[4])in,
                     s_xfp.cst, r))
        s_xfp.cgen = gen_next(s_xfp.cgen);
    return r;
}

/* Where vertex `index` lands: x, y in real surface pixels, z, rhw. 0 when it
 * has no image (w = 0, or the position cannot be read). w < 0 is kept: the
 * near-plane clip deals with it. */
static void to_surface(float x, float y, float z, float w, float out[4])
{
    out[0] = x * s_gpu.aa_sx;
    out[1] = y * s_gpu.aa_sy;
    out[2] = z;
    out[3] = 1.0f / w;
}

static int vertex_position(uint32_t index, float out[4])
{
    const Nv2aVshResult *r;
    float in[4], clip[4];

    switch (xform_kind()) {
    case 2:                                 /* the program leaves screen x, y and clip w */
        r = interp_vertex(index);
        if (!r->usable)
            return 0;
        to_surface(r->pos[0], r->pos[1], r->pos[2], r->pos[3], out);
        return 1;
    case 1:                                 /* fixed function: project here */
        if (!fetch_attr(&s_gpu.attr[0], index, in))
            return 0;
        nv2a_ff_clip(s_gpu.composite, in, clip);
        if (fabsf(clip[3]) <= 1e-6f)
            return 0;
        to_surface(clip[0] / clip[3] + s_gpu.vp_offset[0], clip[1] / clip[3] + s_gpu.vp_offset[1],
                   clip[2] / clip[3] + s_gpu.vp_offset[2], clip[3], out);
        return 1;
    default:                                /* pre-transformed */
        if (!fetch_attr(&s_gpu.attr[0], index, in))
            return 0;
        memcpy(out, in, sizeof in);
        return 1;
    }
}

static uint32_t surface_bpp(void)
{
    /* The pitch and the clip width together give the pixel size, which is more
     * reliable than decoding the format field: the format's colour code is
     * only meaningful alongside a type the title also sets, while the pitch is
     * always exactly how many bytes a row occupies. */
    uint32_t b, f;
    if (!s_gpu.clip_w)
        return 0;
    b = s_gpu.pitch / s_gpu.clip_w;
    /* A clip narrower than the surface (a menu drawn in a 640-wide window of a 1280-wide surface: pitch 5120 over
     * 640 is 8): the pitch no longer tells the pixel size; the colour format (SET_SURFACE_FORMAT bits 0-3) does.
     * A clip as wide as the pitch keeps the pitch's answer. */
    switch (s_gpu.format & 0xF) {
    case 0x1: case 0x2: case 0x3: case 0xA: f = 2; break;   /* X1R5G5B5 (two), R5G6B5, G8B8 */
    case 0x4: case 0x5: case 0x6: case 0x7: case 0x8: f = 4; break;   /* X8R8G8B8 (two), X1A7R8G8B8 (two), A8R8G8B8 */
    case 0x9: f = 1; break;                                  /* B8 */
    default: f = 0; break;
    }
    if (f && b != f && s_gpu.clip_x + s_gpu.clip_w < s_gpu.pitch / f)
        return f;
    return b;
}


/* Write the current surface out as a 24-bit BMP.
 *
 * A framebuffer window needs someone watching it. A file does not, which makes
 * this the only way to check what a title actually rendered on a machine you
 * are not sitting at -- and the only way to put a picture in a bug report.
 *
 * ponytail: bottom-up 24bpp BMP, no palette, no compression. That is the one
 * format every viewer reads and it is 30 lines; PNG would need a dependency.
 */
static void dump_surface_bmp(void)
{
    const char *prefix = getenv("RECOMP_FB_DUMP");
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    uint32_t bpp = surface_bpp();
    static int seq;
    char path[512];
    uint32_t w = s_gpu.clip_w, h = s_gpu.clip_h, y, x;
    uint32_t row_bytes, pad, filesz;
    uint8_t hdr[54];
    FILE *f;

    if (!prefix || !w || !h || (bpp != 2 && bpp != 4) || !s_gpu.color_offset)
        return;

    row_bytes = w * 3;
    pad = (4 - (row_bytes & 3)) & 3;
    filesz = 54 + (row_bytes + pad) * h;

    snprintf(path, sizeof path, "%s%03d.bmp", prefix, seq++);
    f = fopen(path, "wb");
    if (!f)
        return;

    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &filesz, 4);
    hdr[10] = 54;
    hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    memcpy(hdr + 22, &h, 4);
    hdr[26] = 1;
    hdr[28] = 24;
    fwrite(hdr, 1, sizeof hdr, f);

    /* BMP rows run bottom-up. */
    for (y = h; y-- > 0; ) {
        const uint8_t *row = mem + dma_resolve(s_gpu.drawn_offset
                                                ? s_gpu.drawn_offset
                                                : s_gpu.color_offset)
                           + (size_t)(s_gpu.clip_y + y) * s_gpu.pitch;
        for (x = 0; x < w; x++) {
            uint8_t bgr[3];
            if (bpp == 4) {
                uint32_t v = ((const uint32_t *)row)[s_gpu.clip_x + x];
                bgr[0] = (uint8_t)(v);
                bgr[1] = (uint8_t)(v >> 8);
                bgr[2] = (uint8_t)(v >> 16);
            } else {
                uint16_t v = ((const uint16_t *)row)[s_gpu.clip_x + x];
                bgr[0] = (uint8_t)(( v        & 0x1F) << 3);
                bgr[1] = (uint8_t)(((v >>  5) & 0x3F) << 2);
                bgr[2] = (uint8_t)(((v >> 11) & 0x1F) << 3);
            }
            fwrite(bgr, 1, 3, f);
        }
        if (pad) {
            static const uint8_t zero[3] = {0, 0, 0};
            fwrite(zero, 1, pad, f);
        }
    }
    fclose(f);
    if (seq == 1)
        fprintf(stderr, "  [GPU] framebuffer dump: %s (%ux%u from 0x%08X %ubpp)\n",
                path, w, h, s_gpu.color_offset, bpp);
}

/* Defined below, next to the rest of the rasteriser; the clear path uses it
 * for RECOMP_RASTER_TEST. */
static void raster_triangle(const float a[2], const float b[2],
                            const float c[2], uint32_t argb,
                            const float uv[3][2]);

/* The registered back end, if any (nv2a_backend.h). */
static const Nv2aBackend *s_backend;

void nv2a_backend_register(const Nv2aBackend *backend)
{
    s_backend = backend;
}

static void current_surface(Nv2aSurface *out)
{
    out->color_va        = dma_resolve(s_gpu.color_offset);
    out->width           = s_gpu.clip_w;
    out->height          = s_gpu.clip_h;
    out->pitch           = s_gpu.pitch;
    out->bytes_per_pixel = surface_bpp();
    out->aa_sx           = s_gpu.aa_sx > 1.5f ? 2 : 1;
    out->aa_sy           = s_gpu.aa_sy > 1.5f ? 2 : 1;
    out->clip_x          = s_gpu.clip_x;
    out->clip_y          = s_gpu.clip_y;
}

static void clear_surface(uint32_t param)
{
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t bpp = surface_bpp();
    uint32_t y, x;

    /* A back end clears colour and/or depth/stencil itself (flags are the
     * CLEAR_SURFACE bits: Z 0x1, stencil 0x2, colour 0xF0). */
    if (s_backend && s_backend->clear) {
        Nv2aSurface surf;
        if (!s_gpu.color_offset || !s_gpu.pitch || !s_gpu.clip_h || bpp == 0)
            return;
        current_surface(&surf);
        /* the clear value is in the surface's own format; back ends take A8R8G8B8 */
        s_backend->clear(&surf, &s_gpu.rs, param, nv2a_clear_argb(s_gpu.format & 0xF, s_gpu.clear_color),
                         s_gpu.zstencil_clear);
        s_gpu.clears++;
        return;
    }
    if (!(param & NV097_CLEAR_COLOR_MASK))
        return;                            /* depth/stencil only */
    if (!s_gpu.color_offset || !s_gpu.pitch || !s_gpu.clip_h || bpp == 0)
        return;
    {
        uint32_t base = dma_resolve(s_gpu.color_offset);
        if (surface_write_refused(base,
                                  (s_gpu.clip_y + s_gpu.clip_h) * s_gpu.pitch,
                                  "clear"))
            return;
        s_gpu.color_base = base;
    }

    for (y = 0; y < s_gpu.clip_h; y++) {
        uint8_t *row = mem + s_gpu.color_base
                     + (size_t)(s_gpu.clip_y + y) * s_gpu.pitch;
        if (bpp == 4) {
            uint32_t *p = (uint32_t *)row + s_gpu.clip_x;
            for (x = 0; x < s_gpu.clip_w; x++)
                p[x] = s_gpu.clear_color;
        } else if (bpp == 2) {
            /* The clear value is always given as A8R8G8B8; a 16-bit surface
             * takes the same colour reduced to 5:6:5. */
            uint16_t v = (uint16_t)(((s_gpu.clear_color >> 8) & 0xF800)
                                  | ((s_gpu.clear_color >> 5) & 0x07E0)
                                  | ((s_gpu.clear_color >> 3) & 0x001F));
            uint16_t *p = (uint16_t *)row + s_gpu.clip_x;
            for (x = 0; x < s_gpu.clip_w; x++)
                p[x] = v;
        }
    }
    s_gpu.clears++;
    /* Progress markers, interleaved with everything else in the log. The
     * summary says drawing stopped; only a marker next to the surrounding
     * activity says what the title was doing when it stopped. */
    if ((s_gpu.clears % 100) == 0)
        fprintf(stderr, "  [GPU] clear #%u\n", s_gpu.clears);
    /* Distinct clear colours actually used. "Cleared to black" and "the clear
     * never ran" look identical in the framebuffer, and only one of them is a
     * bug -- so record what was asked for, not just how often. */
    {
        static uint32_t seen[8];
        static int n;
        int i;
        for (i = 0; i < n; i++)
            if (seen[i] == s_gpu.clear_color) break;
        if (i == n && n < 8) {
            seen[n++] = s_gpu.clear_color;
            fprintf(stderr, "  [GPU] clear colour 0x%08X -> surface 0x%08X"
                            " (%ubpp)\n",
                    s_gpu.clear_color, s_gpu.color_offset, surface_bpp());
        }
    }

    /* Prove the pixel path end to end, independent of whether the title has
     * given us any geometry yet.
     *
     * "Nothing on screen" has three very different causes -- the surface
     * address or pitch is wrong, the rasteriser is broken, or the title's
     * vertex buffers are empty -- and they are indistinguishable from a black
     * window. RECOMP_RASTER_TEST draws one known triangle into the surface
     * just cleared, so a visible triangle rules out the first two and leaves
     * only the third. On Wreckless it is the third: attribute 0 decodes
     * correctly (float, size 2, stride 16) and the buffer it points at stays
     * zero.
     *
     * ponytail: bring-up aid, not a feature. It costs one branch per clear. */
    static int raster_test = -1;
    if (raster_test < 0)
        raster_test = getenv("RECOMP_RASTER_TEST") != NULL;
    if (raster_test) {
        static int announced;
        /* Every clear, not once: the title clears each frame and double-buffers,
         * so a triangle drawn a single time is erased before anyone sees it. */
        if (s_gpu.clip_w && s_gpu.clip_h) {
            float a[2], b[2], c[2];
            a[0] = s_gpu.clip_w * 0.5f; a[1] = s_gpu.clip_h * 0.15f;
            b[0] = s_gpu.clip_w * 0.85f; b[1] = s_gpu.clip_h * 0.85f;
            c[0] = s_gpu.clip_w * 0.15f; c[1] = s_gpu.clip_h * 0.85f;
            raster_triangle(a, b, c, 0xFFFF00FFu, NULL);  /* magenta: never a clear colour */
            if (announced++ == 0)
            fprintf(stderr, "  [GPU] raster self-test: triangle (%.0f,%.0f)"
                            " (%.0f,%.0f) (%.0f,%.0f) into 0x%08X %ubpp\n",
                    a[0], a[1], b[0], b[1], c[0], c[1],
                    s_gpu.color_offset, surface_bpp());
        }
    }

    /* Show the surface actually being drawn into. A title that double-buffers
     * renders into the back buffer, so following AvSetDisplayMode's address
     * would show the one nothing is writing. */
    /* The window has to read where the pixels actually are, which is the
     * resolved address rather than the DMA-object offset. */
    /* Only until the title flips. Following the draw surface on every scan
     * shows the buffer being written right now, half a frame at a time; past
     * the first flip the window is repointed at the finished one instead.
     * The same once a flip has presented a drawn surface: from then on the
     * flip owns the window. */
    if (s_gpu.flips == 0 && !s_gpu.flip_shown)
        xbox_FramebufferWindowSet(dma_resolve(s_gpu.color_offset), s_gpu.pitch);

    /* And open the window, rather than waiting for AvSetDisplayMode to do it.
     *
     * That was the only caller, so a title which draws before setting a display
     * mode -- or never sets one at all -- got no window however much it
     * rendered. The Xbox Dashboard clears a 1280x960 surface at 0x00088000 on
     * its first frame and had not called AvSetDisplayMode by then, so
     * RECOMP_FB_WINDOW=1 was set, the executor knew the address and the pitch,
     * and nothing appeared.
     *
     * Here is the better trigger anyway: this runs when a surface address is
     * known to be real, because a clear just used it. Idempotent and gated on
     * RECOMP_FB_WINDOW, so the cost is one interlocked compare per clear. */
    xbox_FramebufferWindowStart();
}


/* ── Rasteriser ──────────────────────────────────────────────────────────
 *
 * Fills triangles straight into the guest framebuffer, the same memory
 * clear_surface() writes and the framebuffer window already shows. That is the
 * whole reason it is done on the CPU rather than through D3D: nothing new has
 * to be plumbed for the result to be visible.
 *
 * ponytail: flat-shaded, no depth buffer, no texturing, no perspective
 * correction, and only batches whose attribute 0 is already in screen space.
 * A title running a vertex program hands over object-space positions that mean
 * nothing without executing the program, so those batches are counted and
 * skipped rather than drawn somewhere wrong. Upgrade path is the D3D11
 * translator in src/nv2a/nv2a_pgraph_d3d11.c once vertex programs are
 * translated; this exists to get the first geometry on screen for every title,
 * which in practice is UI, HUD and 2D overlays -- all pre-transformed.
 */

/* One texel, in the title's own format.
 *
 * The codes are the NV097 colour field, which is the Xbox D3DFMT_ enum --
 * src/d3d/d3d8_xbox.h is the table, and it is the table to check against
 * rather than recollection: 0x1E is LIN_X8R8G8B8 and not, as this first read
 * it, a byte-reversed BGRA. Getting that one wrong turned an opaque black
 * render target into a screen of pure blue, which is the kind of wrong that
 * looks like content.
 *
 * Only the linear (LIN_) formats are read. A swizzled texture stores its
 * texels in Morton order rather than in rows, so reading one as if it had a
 * pitch does not give a slightly wrong colour, it gives a different image --
 * and inventing that image is exactly what this is not for. An unsupported
 * format samples nothing and the caller keeps the vertex colour, which is
 * visibly wrong rather than quietly wrong.
 *
 * ponytail: nearest texel, no filtering, whatever SET_TEXTURE_FILTER asked
 * for. Bilinear when a title's output actually depends on it.
 */
/* Off the edge of the texture, the way the title asked for.
 *
 * Refusing to sample instead is not neutral: it hands the caller back the
 * vertex colour, so a pass whose coordinates reach the last texel by half a
 * texel gets a bright line down the edge of the screen. The dashboard's
 * resolve does exactly that -- its last column and last row, 1119 pixels of
 * white on a black frame, from a rounding step at the boundary.
 */
static uint32_t wrap_coord(uint32_t c, uint32_t size, uint32_t mode)
{
    if (!size)
        return 0;
    if (mode == 1)                         /* wrap */
        return c % size;
    return c >= size ? size - 1 : c;       /* clamp, and everything else */
}

static uint32_t expand(uint32_t v, uint32_t bits)
{
    return d3d8_expand_channel(v, bits);
}

/* The linear format that decodes the same texels as a swizzled one.
 *
 * Swizzling changes where a texel lives, not what it says: A8R8G8B8 (0x06) and
 * LIN_A8R8G8B8 (0x12) are the same four bytes in the same order. So the whole
 * difference is the address calculation, and one of those lets every format
 * below serve both. Pairs read off the table in d3d8_xbox.h rather than
 * recalled -- the comment above this one is about getting exactly that wrong. */
static uint32_t linear_twin(uint32_t fmt)
{
    switch (fmt) {
    case 0x00: return 0x13;                /* L8        -> LIN_L8        */
    case 0x02: return 0x10;                /* A1R5G5B5  -> LIN_A1R5G5B5  */
    case 0x03: return 0x1C;                /* X1R5G5B5  -> LIN_X1R5G5B5  */
    case 0x04: return 0x1D;                /* A4R4G4B4  -> LIN_A4R4G4B4  */
    case 0x05: return 0x11;                /* R5G6B5    -> LIN_R5G6B5    */
    case 0x06: return 0x12;                /* A8R8G8B8  -> LIN_A8R8G8B8  */
    case 0x07: return 0x1E;                /* X8R8G8B8  -> LIN_X8R8G8B8  */
    case 0x19: return 0x1F;                /* A8        -> LIN_A8        */
    default:   return fmt;                 /* already linear, or unhandled */
    }
}

/* The texture comes in as a parameter, not from the current stage, so a back
 * end can decode one while the executor goes on changing texture state. */
static int sample_texture(const Texture *t, uint32_t u, uint32_t v, uint32_t *argb)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    const uint8_t *p;
    uint32_t fmt;

    if (!t->valid)
        return 0;
    u = wrap_coord(u, t->width,  t->addr_u);
    v = wrap_coord(v, t->height, t->addr_v);

    fmt = t->color;
    if (d3d8_format_dxt_block_bytes(fmt))
        return d3d8_dxt_decode_texel(mem + t->offset, fmt, u, v,
                                     t->width, argb);
    if (d3d8_format_is_swizzled(fmt)) {
        /* Morton order: a texel's index is interleaved from x and y instead of
         * v*pitch + u, so index from the base of the image. The switch below
         * casts to each format's own width, which makes that index a texel
         * index for every one of them. */
        fmt = linear_twin(fmt);
        p = mem + t->offset;
        u = swizzle_offset(u, v, t->width, t->height);
    } else {
        p = mem + t->offset + (size_t)v * t->pitch;
    }

    switch (fmt) {

    /* 32-bit, alpha-red-green-blue in the dword. */
    case 0x12:                                      /* LIN_A8R8G8B8 */
        *argb = ((const uint32_t *)p)[u];
        return 1;
    case 0x1E:                                      /* LIN_X8R8G8B8 */
        *argb = ((const uint32_t *)p)[u] | 0xFF000000u;
        return 1;

    /* 32-bit, other channel orders. The name gives the byte order from the
     * top of the dword down, so each is a permutation of the same four. */
    case 0x3F: {                                    /* LIN_A8B8G8R8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = (t & 0xFF00FF00u) | ((t & 0xFF) << 16) | ((t >> 16) & 0xFF);
        return 1;
    }
    case 0x40: {                                    /* LIN_B8G8R8A8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = ((t & 0xFFu) << 24)                 /* A, from the bottom */
              | (((t >>  8) & 0xFFu) << 16)         /* R */
              | (((t >> 16) & 0xFFu) <<  8)         /* G */
              |  ((t >> 24) & 0xFFu);               /* B, from the top */
        return 1;
    }
    case 0x41: {                                    /* LIN_R8G8B8A8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = ((t & 0xFFu) << 24) | (t >> 8);
        return 1;
    }

    /* 16-bit. */
    case 0x10: {                                    /* LIN_A1R5G5B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = ((t & 0x8000u) ? 0xFF000000u : 0u)
              | (expand((t >> 10) & 0x1F, 5) << 16)
              | (expand((t >>  5) & 0x1F, 5) <<  8)
              |  expand( t        & 0x1F, 5);
        return 1;
    }
    case 0x1C: {                                    /* LIN_X1R5G5B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = 0xFF000000u
              | (expand((t >> 10) & 0x1F, 5) << 16)
              | (expand((t >>  5) & 0x1F, 5) <<  8)
              |  expand( t        & 0x1F, 5);
        return 1;
    }
    case 0x11: {                                    /* LIN_R5G6B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = 0xFF000000u
              | (expand((t >> 11) & 0x1F, 5) << 16)
              | (expand((t >>  5) & 0x3F, 6) <<  8)
              |  expand( t        & 0x1F, 5);
        return 1;
    }
    case 0x1D: {                                    /* LIN_A4R4G4B4 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = (expand((t >> 12) & 0x0F, 4) << 24)
              | (expand((t >>  8) & 0x0F, 4) << 16)
              | (expand((t >>  4) & 0x0F, 4) <<  8)
              |  expand( t        & 0x0F, 4);
        return 1;
    }

    /* 8-bit. */
    case 0x13: {                                    /* LIN_L8 */
        uint32_t t = p[u];
        *argb = 0xFF000000u | (t << 16) | (t << 8) | t;
        return 1;
    }
    case 0x1F:                                      /* LIN_A8 */
        *argb = ((uint32_t)p[u] << 24) | 0x00FFFFFFu;
        return 1;

    /* 4:2:2 packed YUV, two texels per four bytes.
     *
     * This is how a title hands over a decoded video frame, and without it
     * the frame falls through to `default` -- which returns 0, so the caller
     * paints the quad's vertex colour and the movie is a flat rectangle.
     *
     * The chroma pair is shared between an even texel and the one after it,
     * so the group is found by masking the bottom bit of the index. BT.601,
     * the same coefficients the D3D8 upload path converts with, so the two
     * paths agree rather than each having its own idea of the colour. */
    case 0x24:                                      /* LC_CR8YB8CB8YA8, YUY2 */
    case 0x25: {                                    /* LC_YB8CR8YA8CB8, UYVY */
        uint32_t yoff = (fmt == 0x24) ? 0u : 1u;
        const uint8_t *g = p + (size_t)(u & ~1u) * 2;
        int c  = (int)g[(u & 1u) ? 2 + yoff : yoff] - 16;
        int cu = (int)g[1 - yoff] - 128;
        int cv = (int)g[3 - yoff] - 128;
        int r = (298 * c + 409 * cv + 128) >> 8;
        int gg = (298 * c - 100 * cu - 208 * cv + 128) >> 8;
        int b = (298 * c + 516 * cu + 128) >> 8;
        if (r < 0) r = 0;
        if (r > 255) r = 255;
        if (gg < 0) gg = 0;
        if (gg > 255) gg = 255;
        if (b < 0) b = 0;
        if (b > 255) b = 255;
        *argb = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)gg << 8)
              | (uint32_t)b;
        return 1;
    }

    default:
        return 0;
    }
}

/* Write a bound texture out as a BMP, through the sampler rather than around it.
 *
 * "Which texture is this" is not answerable from an address and a format, and
 * it is the question behind most of the ones that matter -- is that a font
 * page or an icon atlas, did the swizzle decode, is the alpha inverted. Going
 * through sample_texture means the file shows exactly what the rasteriser
 * sees, so a decode bug appears here rather than only as a wrong-looking
 * triangle.
 *
 * ponytail: RGB only, alpha dropped. A glyph page is alpha and would come out
 * black, so alpha is composited onto mid-grey to stay legible; that is a
 * viewing choice, not a decode. One file per distinct texture, first use only.
 */
static void dump_texture_bmp(uint32_t seq)
{
    const char *prefix = getenv("RECOMP_TEX_DUMP");
    uint32_t w = s_gpu.tex.width, h = s_gpu.tex.height, x, y;
    uint32_t row_bytes, pad, filesz;
    uint8_t hdr[54];
    char path[512];
    FILE *f;

    if (!prefix || !w || !h || w > 4096 || h > 4096)
        return;
    row_bytes = w * 3;
    pad = (4 - (row_bytes & 3)) & 3;
    filesz = 54 + (row_bytes + pad) * h;

    snprintf(path, sizeof path, "%s%02u_%08X_fmt%02X.bmp",
             prefix, seq, s_gpu.tex.offset, s_gpu.tex.color);
    f = fopen(path, "wb");
    if (!f)
        return;
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &filesz, 4);
    hdr[10] = 54; hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    memcpy(hdr + 22, &h, 4);
    hdr[26] = 1; hdr[28] = 24;
    fwrite(hdr, 1, sizeof hdr, f);

    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            uint32_t argb = 0, a;
            uint8_t px[3];
            if (!sample_texture(&s_gpu.tex, x, h - 1 - y, &argb))
                argb = 0;
            a = (argb >> 24) & 0xFFu;
            /* over mid-grey, so an alpha-only page is visible either way */
            px[0] = (uint8_t)(((argb & 0xFFu) * a + 128u * (255u - a)) / 255u);
            px[1] = (uint8_t)((((argb >> 8) & 0xFFu) * a + 128u * (255u - a)) / 255u);
            px[2] = (uint8_t)((((argb >> 16) & 0xFFu) * a + 128u * (255u - a)) / 255u);
            fwrite(px, 1, 3, f);
        }
        if (pad) {
            static const uint8_t zero[3] = {0, 0, 0};
            fwrite(zero, 1, pad, f);
        }
    }
    fclose(f);
    fprintf(stderr, "  [TEXDUMP] %s (%ux%u fmt 0x%02X)\n",
            path, w, h, s_gpu.tex.color);
    fflush(stderr);
}

/* A whole texture for a back end (nv2a_backend.h). Linear A8R8G8B8 and
 * X8R8G8B8 rows are copied as they are; everything else goes texel by texel
 * through the sampler, clamped at the edges. */
int nv2a_backend_decode_texture(const Nv2aTexture *tex, uint32_t *argb_out)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    Texture t;
    uint32_t x, y;

    if (sw_tex_stats()) {
        static struct { uint32_t fmt, w, h, n; } seen[64];
        static int nseen;
        int i;
        for (i = 0; i < nseen; i++)
            if (seen[i].fmt == tex->color && seen[i].w == tex->width && seen[i].h == tex->height)
                break;
        if (i == nseen && nseen < 64) {
            seen[nseen].fmt = tex->color;
            seen[nseen].w = tex->width;
            seen[nseen].h = tex->height;
            seen[nseen++].n = 0;
        }
        if (i < nseen && seen[i].n++ % 1000 == 0)
            fprintf(stderr, "  [TEX] decode fmt 0x%02X %ux%u pitch %u x%u\n",
                    tex->color, tex->width, tex->height, tex->pitch, seen[i].n);
    }
    if ((tex->color == 0x12 || tex->color == 0x1E) && tex->pitch >= 4 * tex->width) {
        for (y = 0; y < tex->height; y++) {
            uint32_t *row = argb_out + (size_t)y * tex->width;
            memcpy(row, mem + tex->offset + (size_t)y * tex->pitch, 4u * tex->width);
            if (tex->color == 0x1E)
                for (x = 0; x < tex->width; x++)
                    row[x] |= 0xFF000000u;
        }
        return 1;
    }
    t.offset = tex->offset;
    t.width = tex->width;
    t.height = tex->height;
    t.pitch = tex->pitch;
    t.color = tex->color;
    t.addr_u = t.addr_v = 3;
    t.valid = tex->width && tex->height;
    for (y = 0; y < tex->height; y++)
        for (x = 0; x < tex->width; x++)
            if (!sample_texture(&t, x, y, &argb_out[(size_t)y * tex->width + x]))
                return 0;
    return 1;
}

/* The surface, resolved once per batch.
 *
 * dma_resolve consults the contiguous arena's high-water mark and
 * surface_hits_image walks the image range; both were being done per pixel
 * -- dma_resolve twice -- which cost more than the rasterisation they
 * guarded. Neither answer can change inside a batch, because the colour
 * offset arrives as a method and a method cannot arrive mid-triangle.
 *
 * This is not a micro-optimisation for its own sake: the loader's video
 * paces on frames actually presented, so the rasteriser's throughput is the
 * playback rate. */
static uint8_t *s_surface;          /* host address of surface row 0 */

static int surface_begin_batch(const uint8_t *mem)
{
    uint32_t base = dma_resolve(s_gpu.color_offset);

    if (surface_hits_image(base, (s_gpu.clip_y + s_gpu.clip_h) * s_gpu.pitch))
        return 0;
    s_surface = (uint8_t *)mem + base;
    return 1;
}

static void put_pixel(uint8_t *mem, uint32_t bpp, int x, int y, uint32_t argb)
{
    uint8_t *row;

    (void)mem;
    if (x < (int)s_gpu.clip_x || x >= (int)(s_gpu.clip_x + s_gpu.clip_w))
        return;
    if (y < (int)s_gpu.clip_y || y >= (int)(s_gpu.clip_y + s_gpu.clip_h))
        return;
    s_gpu.pixels++;
    if ((argb & 0x00FFFFFFu) > (s_gpu.pixel_max & 0x00FFFFFFu))
        s_gpu.pixel_max = argb;
    row = s_surface + (size_t)y * s_gpu.pitch;

    /* src*srcAlpha + dst*(1-srcAlpha), and only that pair.
     *
     * Any other factor combination falls through to an opaque write rather
     * than being approximated: a wrong blend is harder to recognise on
     * screen than no blend, and this is the only pair this title sets.
     *
     * Fully opaque is left alone deliberately. It is the same arithmetic,
     * but skipping it keeps the full-screen quads -- which are drawn with
     * blending enabled and alpha 255 -- on exactly the path they were on
     * before, so this cannot change what they produce. */
    if (s_gpu.blend_enable
        && s_gpu.blend_sfactor == NV_BLEND_SRC_ALPHA
        && s_gpu.blend_dfactor == NV_BLEND_ONE_MINUS_SRC_ALPHA
        && (argb >> 24) != 0xFF) {
        uint32_t sa = argb >> 24;
        uint32_t dst = 0;
        if (sa == 0)
            return;                        /* nothing of the source survives */
        if (bpp == 4) {
            dst = ((const uint32_t *)row)[x];
        } else if (bpp == 2) {
            uint32_t t = ((const uint16_t *)row)[x];
            dst = (((t & 0xF800u) << 8) | ((t & 0x07E0u) << 5)
                 | ((t & 0x001Fu) << 3));
        }
        {
            uint32_t r = (((argb >> 16) & 0xFF) * sa
                        + ((dst >> 16) & 0xFF) * (255u - sa) + 127u) / 255u;
            uint32_t g = (((argb >>  8) & 0xFF) * sa
                        + ((dst >>  8) & 0xFF) * (255u - sa) + 127u) / 255u;
            uint32_t b = (((argb      ) & 0xFF) * sa
                        + ((dst      ) & 0xFF) * (255u - sa) + 127u) / 255u;
            argb = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }

    if (bpp == 4) {
        ((uint32_t *)row)[x] = argb;
    } else if (bpp == 2) {
        ((uint16_t *)row)[x] = (uint16_t)(((argb >> 8) & 0xF800)
                                        | ((argb >> 5) & 0x07E0)
                                        | ((argb >> 3) & 0x001F));
    }
}

/* Half-space fill. Barycentric edge functions rather than scanline slopes:
 * the same test decides both windings, so a title that emits clockwise
 * triangles does not silently render nothing. */
static void raster_triangle(const float a[2], const float b[2],
                            const float c[2], uint32_t argb,
                            const float uv[3][2])
{
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t bpp = surface_bpp();
    float area;
    int minx, maxx, miny, maxy, x, y;
    int textured = uv && s_gpu.tex.valid;

    if (bpp != 4 && bpp != 2)
        return;

    area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    if (area == 0.0f)
        return;                            /* degenerate */

    /* Where this batch writes. The same check the per-pixel path made, made
     * once: a surface address landing on the title's own image is no safer
     * one pixel at a time than 4.9 MB at once. */
    if (!surface_begin_batch(mem))
        return;

    minx = (int)floorf(fminf(a[0], fminf(b[0], c[0])));
    maxx = (int)ceilf (fmaxf(a[0], fmaxf(b[0], c[0])));
    miny = (int)floorf(fminf(a[1], fminf(b[1], c[1])));
    maxy = (int)ceilf (fmaxf(a[1], fmaxf(b[1], c[1])));

    if (minx < (int)s_gpu.clip_x) minx = (int)s_gpu.clip_x;
    if (miny < (int)s_gpu.clip_y) miny = (int)s_gpu.clip_y;
    if (maxx > (int)(s_gpu.clip_x + s_gpu.clip_w)) maxx = (int)(s_gpu.clip_x + s_gpu.clip_w);
    if (maxy > (int)(s_gpu.clip_y + s_gpu.clip_h)) maxy = (int)(s_gpu.clip_y + s_gpu.clip_h);
    if (minx >= maxx || miny >= maxy) {
        s_gpu.tris_skipped_offscreen++;
        return;
    }

    for (y = miny; y < maxy; y++) {
        for (x = minx; x < maxx; x++) {
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            float w0 = (b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0]);
            float w1 = (c[0] - b[0]) * (py - b[1]) - (c[1] - b[1]) * (px - b[0]);
            float w2 = (a[0] - c[0]) * (py - c[1]) - (a[1] - c[1]) * (px - c[0]);
            if (!((w0 >= 0 && w1 >= 0 && w2 >= 0)
               || (w0 <= 0 && w1 <= 0 && w2 <= 0)))
                continue;
            if (textured) {
                /* Barycentric, straight from the edge functions already
                 * computed: w1 is the area opposite a, w2 opposite b, w0
                 * opposite c, and the three sum to the whole triangle.
                 *
                 * No perspective divide. These are screen-space vertices with
                 * no w to divide by -- which is exactly the case a full-screen
                 * pass is, and the only case that reaches here. */
                uint32_t texel;
                float su = (w1 * uv[0][0] + w2 * uv[1][0] + w0 * uv[2][0]) / area;
                float sv = (w1 * uv[0][1] + w2 * uv[1][1] + w0 * uv[2][1]) / area;
                if (su < 0.0f) su = 0.0f;
                if (sv < 0.0f) sv = 0.0f;
                if (sample_texture(&s_gpu.tex, (uint32_t)su, (uint32_t)sv, &texel)) {
                    put_pixel(mem, bpp, x, y, texel);
                    continue;
                }
            }
            put_pixel(mem, bpp, x, y, argb);
        }
    }
    s_gpu.tris_drawn++;
    s_gpu.drawn_offset = s_gpu.color_offset;
    s_gpu.drawn_pitch = s_gpu.pitch;
}

/* Attribute 3 is diffuse colour in every NV2A layout that sets one. Absent it,
 * white -- a visible wrong colour beats an invisible correct one during
 * bring-up. */
/* Which attribute carries the colour.
 *
 * Slot 3 is diffuse by convention and titles that follow it are read straight
 * from there. Half-Life 2 does not: its vertex is position, colour, texcoord
 * at stride 24, and the colour arrives in slot 5. So fall back to the format
 * rather than the slot number -- D3DCOLOR is the one attribute type that is
 * only ever a colour, which makes it a stronger signal than the convention. */
static const VertexAttr *color_attr(void)
{
    uint32_t a;

    if (s_gpu.attr[3].offset && s_gpu.attr[3].stride)
        return &s_gpu.attr[3];
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].type == 0 && s_gpu.attr[a].size == 4
                && s_gpu.attr[a].offset && s_gpu.attr[a].stride)
            return &s_gpu.attr[a];
    return &s_gpu.attr[3];
}

/* Attribute 9 is texture coordinate 0 in the NV2A vertex layout, the same way
 * 0 is position and 3 is diffuse -- for a title that follows the convention.
 *
 * Half-Life 2 does not, in either place. Its menu and HUD vertex is position,
 * colour, texcoord at stride 24, with the colour in slot 5 and the texcoords
 * in slot 7, so reading slot 9 found nothing and every batch drew untextured.
 * That is invisible rather than wrong-looking: the menu paints a full-screen
 * quad and then draws its text over it, and with no sampling both come out
 * white, so the screen is blank white and nothing suggests the text was ever
 * drawn.
 *
 * Falling back to the format works because the three attributes of such a
 * vertex are distinguishable: position is float3, colour is D3DCOLOR, and a
 * float2 is a texture coordinate and nothing else.
 *
 * ponytail: takes the first float2 it finds, so a title with two texcoord sets
 * gets stage 0's -- which is what this single-texture rasteriser samples
 * anyway. Multi-texture wants the D3D11 translator, not another heuristic. */
static const VertexAttr *texcoord_attr(void)
{
    uint32_t a;

    if (s_gpu.attr[9].offset && s_gpu.attr[9].stride)
        return &s_gpu.attr[9];
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].type == 2 && s_gpu.attr[a].size == 2
                && s_gpu.attr[a].offset && s_gpu.attr[a].stride)
            return &s_gpu.attr[a];
    return &s_gpu.attr[9];
}

/* Texel coordinates, whichever convention the title used.
 *
 * The two are not interchangeable and the format decides which is in force: a
 * swizzled texture is addressed in [0,1], a linear one in texels. Both are
 * scaled to texels here so that everything downstream -- the barycentric
 * interpolation and the sampler -- works in one unit.
 *
 * This mattered the moment swizzled formats became samplable. Normalised
 * coordinates truncated to a texel index land on texel 0 for any coordinate
 * below 1.0, so a whole quad sampled a single texel and came out flat: the
 * background painted one near-black colour, which looks like a texture that
 * decoded wrong rather than one that was never indexed. */
static int fetch_texcoord(uint32_t index, float out[2])
{
    float t[4];

    if (uses_program()) {
        const Nv2aVshResult *r = interp_vertex(index);     /* oT0 */
        t[0] = r->t0[0];
        t[1] = r->t0[1];
    } else if (!fetch_attr(texcoord_attr(), index, t)) {
        return 0;
    }
    out[0] = t[0];
    out[1] = t[1];
    if (tex_size_from_format(s_gpu.tex.color)) {
        out[0] *= (float)s_gpu.tex.width;
        out[1] *= (float)s_gpu.tex.height;
    }
    return 1;
}

/* Fixed-function vertex lighting (SET_LIGHTING_ENABLE).
 *
 * With lighting on, the diffuse colour the combiners see is computed per
 * vertex from the normal and up to eight lights; the vertex's own colour
 * stream is ignored unless SET_COLOR_MATERIAL routes it in. Using the colour
 * stream anyway is what drew every lit mesh -- characters, streets -- black.
 *
 * XDK D3D pre-multiplies material into the light colours and folds
 * emission + material ambient * global ambient into SCENE_AMBIENT_COLOR, so
 * the hardware sum is simply
 *   colour = scene_ambient + sum_i atten_i * (ambient_i + diffuse_i * max(0, N.L_i))
 * with alpha from SET_MATERIAL_ALPHA. Everything is in eye space.
 *
 * ponytail: normals go through the model-view matrix itself rather than the
 * inverse transpose (exact for rotations and uniform scale), no specular, no
 * spot cones, no back-face colours, no skinning. Add them when a mesh looks
 * wrong rather than dark. */
#define NV_LIGHTS 8
static int lit_color(uint32_t index, float out[4])
{
    const float *mv = (const float *)&s_reg[0x0480 / 4];
    float pos[4], nrm[4], vc[4], e[3], n[3], len;
    uint32_t mask = s_reg[0x03BC / 4], colmat = s_reg[0x0298 / 4];
    int i, have_vc;

    if (!s_reg[0x0314 / 4] || !s_gpu.attr[2].size)
        return 0;
    if (!fetch_attr(&s_gpu.attr[0], index, pos) || !fetch_attr(&s_gpu.attr[2], index, nrm))
        return 0;
    have_vc = fetch_attr(color_attr(), index, vc);

    for (i = 0; i < 3; i++) {
        e[i] = mv[4 * i] * pos[0] + mv[4 * i + 1] * pos[1] + mv[4 * i + 2] * pos[2] + mv[4 * i + 3];
        n[i] = mv[4 * i] * nrm[0] + mv[4 * i + 1] * nrm[1] + mv[4 * i + 2] * nrm[2];
    }
    len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (len > 1e-8f) { n[0] /= len; n[1] /= len; n[2] /= len; }
    /* Optional: turn a normal that faces away from the eye towards it, so both
     * sides of a surface are lit as the front. A compatibility option, not
     * what the hardware does.
     * ponytail: per vertex, not per face; exact for flat ground, a vertex on
     * a silhouette may pick the other side. */
    {   /* hppoa (xemu audit finding 3): the NV2A has no such flip (xemu vsh-ff.c lights the stored normal);
         * on closed meshes it lit silhouette vertices facing away from the camera as if they faced it.
         * RECOMP_FF_FLIP_NORMALS=1 keeps the flip (X-Men Legends' streets); default here: off. */
        static int flip = -1;
        if (flip < 0) { const char *f = getenv("RECOMP_FF_FLIP_NORMALS"); flip = f && *f == '1'; }
        if (flip && n[0] * e[0] + n[1] * e[1] + n[2] * e[2] > 0.0f) {
            n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2];
        }
    }

    out[0] = reg_f(0x0A10); out[1] = reg_f(0x0A14); out[2] = reg_f(0x0A18);
    for (i = 0; i < NV_LIGHTS; i++) {
        uint32_t kind = (mask >> (2 * i)) & 3, b = 0x1000 + (uint32_t)i * 0x80;
        float l[3], att = 1.0f, ndl, amb[3], dif[3];
        int k;

        if (!kind)
            continue;
        if (kind == 1) {                                    /* infinite */
            l[0] = reg_f(b + 0x34); l[1] = reg_f(b + 0x38); l[2] = reg_f(b + 0x3C);
        } else {                                            /* local / spot */
            float d;
            l[0] = reg_f(b + 0x5C) - e[0]; l[1] = reg_f(b + 0x60) - e[1]; l[2] = reg_f(b + 0x64) - e[2];
            d = sqrtf(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
            if (d > reg_f(b + 0x24) && reg_f(b + 0x24) > 0.0f)
                continue;                                   /* out of range */
            if (d > 1e-8f) { l[0] /= d; l[1] /= d; l[2] /= d; }
            att = reg_f(b + 0x68) + reg_f(b + 0x6C) * d + reg_f(b + 0x70) * d * d;
            att = att > 1e-8f ? 1.0f / att : 1.0f;
        }
        ndl = n[0] * l[0] + n[1] * l[1] + n[2] * l[2];
        if (ndl < 0.0f) ndl = 0.0f;
        for (k = 0; k < 3; k++) {
            amb[k] = reg_f(b + 0x00 + 4 * k);
            dif[k] = reg_f(b + 0x0C + 4 * k);
            /* COLOR_MATERIAL: 1 in the ambient (bits 2-3) or diffuse (bits
             * 4-5) field takes that material colour from the vertex. */
            if (have_vc && ((colmat >> 2) & 3) == 1) amb[k] *= vc[k];
            if (have_vc && ((colmat >> 4) & 3) == 1) dif[k] *= vc[k];
            out[k] += att * (amb[k] + dif[k] * ndl);
        }
    }
    out[3] = (have_vc && ((colmat >> 4) & 3) == 1) ? vc[3] : reg_f(0x03B4);
    for (i = 0; i < 4; i++)
        out[i] = out[i] < 0.0f ? 0.0f : out[i] > 1.0f ? 1.0f : out[i];
    return 1;
}

static uint32_t vertex_color(uint32_t index)
{
    float c[4];
    int i;

    if (uses_program()) {
        const Nv2aVshResult *r = interp_vertex(index);     /* oD0, clamped */
        for (i = 0; i < 4; i++)
            c[i] = r->d0[i] < 0.0f ? 0.0f : r->d0[i] > 1.0f ? 1.0f : r->d0[i];
    } else if (!lit_color(index, c) && !fetch_attr(color_attr(), index, c)) {
        return 0xFFFFFFFFu;
    }
    return ((uint32_t)(c[3] * 255.0f) << 24)
         | ((uint32_t)(c[0] * 255.0f) << 16)
         | ((uint32_t)(c[1] * 255.0f) <<  8)
         |  (uint32_t)(c[2] * 255.0f);
}

/* An untransformed batch drawn as if it were screen space smears a few pixels
 * into the corner, so the batch has to be classified before it is rasterised.
 *
 * This used to demand that every vertex land inside the surface, which is a
 * different question and the wrong one: geometry that extends past the
 * viewport is ordinary, and clipping it is raster_triangle's job (it clamps
 * its span to the clip rect). The dashboard is exactly the case that exposed
 * it -- a full-screen pass drawn as one oversized triangle, vertices at
 * (-0.5,-0.5), (2*w,-0.5), (-0.5,2*h), all correct and all rejected.
 *
 * What actually separates the two is scale. Object-space positions are model
 * units, a handful either side of the origin; screen-space ones are measured
 * in pixels of a surface hundreds of pixels wide. So: the batch has to be able
 * to touch the surface at all, and it has to be bigger than object space.
 *
 * ponytail: a genuinely tiny screen-space sprite reads as object space and is
 * skipped. It is counted as skipped rather than silently dropped, and the
 * unambiguous answer needs the vertex-program state, which is not tracked yet.
 */
#define OBJECT_SPACE_SPAN 8.0f

static int batch_is_screen_space(void)
{
    float p[4], lo_x, hi_x, lo_y, hi_y;
    uint32_t i;
    /* Transformed here (fixed function or the program): the positions are
     * pixels by construction, and one behind the eye is clipped later. */
    int transformed = uses_fixed_function() || uses_program();

    if (!s_gpu.clip_w || !s_gpu.clip_h || !s_gpu.idx_count)
        return 0;
    if (!vertex_position(s_gpu.idx[0], p))
        return 0;
    if (transformed && p[3] < 0.0f)
        return 1;
    lo_x = hi_x = p[0];
    lo_y = hi_y = p[1];
    for (i = 1; i < s_gpu.idx_count; i++) {
        if (!vertex_position(s_gpu.idx[i], p))
            return 0;
        if (transformed && p[3] < 0.0f)
            return 1;
        if (p[0] < lo_x) lo_x = p[0];
        if (p[0] > hi_x) hi_x = p[0];
        if (p[1] < lo_y) lo_y = p[1];
        if (p[1] > hi_y) hi_y = p[1];
    }

    /* Entirely off the surface: nothing to draw under either reading. */
    if (hi_x < (float)s_gpu.clip_x
     || lo_x > (float)(s_gpu.clip_x + s_gpu.clip_w)
     || hi_y < (float)s_gpu.clip_y
     || lo_y > (float)(s_gpu.clip_y + s_gpu.clip_h))
        return 0;

    /* Small enough to be model units rather than pixels. */
    if (!transformed && hi_x - lo_x < OBJECT_SPACE_SPAN && hi_y - lo_y < OBJECT_SPACE_SPAN)
        return 0;

    return 1;
}

/* NV097 primitive types.
 *
 * These are the operand of SET_BEGIN_END, where 0 is END and the list starts
 * at 1. They were each one too low, so every title's geometry was decomposed
 * as the primitive below the one it asked for -- a strip as a fan, a fan as
 * quads, and TRIANGLES, the one case whose vertex count must be a multiple
 * of three, as a strip.
 *
 * The vertex order says which numbering is right without taking a table on
 * trust: a strip arrives in Z order and a fan in cyclic order, and they only
 * line up with the primitive under this one. */
#define NV_PRIM_POINTS         1
#define NV_PRIM_LINES          2
#define NV_PRIM_LINE_LOOP      3
#define NV_PRIM_LINE_STRIP     4
#define NV_PRIM_TRIANGLES      5
#define NV_PRIM_TRIANGLE_STRIP 6
#define NV_PRIM_TRIANGLE_FAN   7
#define NV_PRIM_QUADS          8
#define NV_PRIM_QUAD_STRIP     9
#define NV_PRIM_POLYGON        10

/* How many post-draw captures to keep: enough to see whether the geometry
 * is stable from frame to frame, few enough not to fill a directory. */
#define FB_DUMP_AFTER_DRAW 8
static int s_drawn_dumps;

static void dump_surface_bmp(void);

/* One triangle by vertex index: gather position and, if the batch has one,
 * texture coordinate 0. A vertex whose position cannot be read is not drawn;
 * a batch whose texcoords cannot be read is drawn untextured rather than not
 * at all, so a missing coordinate stream costs the colour and not the shape.
 */
/* A triangle that reaches behind the near plane (w < 1e-4) is cut there
 * first (nv2a_clip_near); the rest are drawn as they are. */
static void raster_indexed(uint32_t i0, uint32_t i1, uint32_t i2, uint32_t argb)
{
    const uint32_t ix[3] = { i0, i1, i2 };
    Nv2aVertex v[3], c[4];
    float uv[3][2];
    int textured = 1, clip = 0, n, k;

    for (k = 0; k < 3; k++) {
        float p[4];
        if (!vertex_position(ix[k], p))
            return;
        v[k].x = p[0]; v[k].y = p[1]; v[k].z = p[2]; v[k].rhw = p[3];
        v[k].diffuse = argb;
        v[k].u = v[k].v = 0.0f;
        if (textured && fetch_texcoord(ix[k], uv[k])) {
            v[k].u = uv[k][0];
            v[k].v = uv[k][1];
        } else {
            textured = 0;
        }
        if (p[3] < 0.0f || p[3] > 1.0f / NV2A_NEAR_W)
            clip = 1;
    }
    n = clip ? nv2a_clip_near(v, c) : 3;
    if (!clip)
        memcpy(c, v, sizeof v);
    for (k = 1; k + 1 < n; k++) {
        const Nv2aVertex *t[3] = { &c[0], &c[k], &c[k + 1] };
        float a[3][2], tuv[3][2];
        int j;
        for (j = 0; j < 3; j++) {
            a[j][0] = t[j]->x; a[j][1] = t[j]->y;
            tuv[j][0] = t[j]->u; tuv[j][1] = t[j]->v;
        }
        raster_triangle(a[0], a[1], a[2], argb, textured ? (const float (*)[2])tuv : NULL);
    }
}

/* hppoa-xbox-port: the fewest vertices that draw something -- one point, a
 * line's two ends, a triangle's three. Inline and SET_VERTEX batches of fewer
 * than three were dropped, and with them PoA's one-segment LINE_STRIP that
 * closes its shadow fade mask. */
static uint32_t prim_min_vertices(void)
{
    return s_gpu.prim == NV_PRIM_POINTS ? 1u : s_gpu.prim <= NV_PRIM_LINE_STRIP ? 2u : 3u;
}

/* Triangle t of a primitive as three positions in its index list (n
 * indices); 0 past the last one. Strips swap the first two corners of odd
 * triangles so all face the same way; fans and convex polygons pivot on the
 * first index; quads are two triangles each (0 1 2, 0 2 3), quad strips two
 * per pair (0 1 3, 0 3 2). Points and lines have no triangles. */
static int tri_corners(uint32_t prim, uint32_t n, uint32_t t, uint32_t k[3])
{
    uint32_t base, odd = t & 1u;

    switch (prim) {
    case NV_PRIM_TRIANGLES:
        base = 3u * t;
        k[0] = base; k[1] = base + 1u; k[2] = base + 2u;
        return base + 2u < n;
    case NV_PRIM_TRIANGLE_STRIP:
        k[0] = t + odd; k[1] = t + 1u - odd; k[2] = t + 2u;
        return t + 2u < n;
    case NV_PRIM_TRIANGLE_FAN:
    case NV_PRIM_POLYGON:
        k[0] = 0; k[1] = t + 1u; k[2] = t + 2u;
        return t + 2u < n;
    case NV_PRIM_QUADS:
        base = 4u * (t >> 1);
        k[0] = base; k[1] = base + 1u + odd; k[2] = base + 2u + odd;
        return base + 3u < n;
    case NV_PRIM_QUAD_STRIP:
        base = 2u * (t >> 1);
        k[0] = base; k[1] = odd ? base + 3u : base + 1u; k[2] = odd ? base + 2u : base + 3u;
        return base + 3u < n;
    default:
        return 0;
    }
}

typedef void (*TriVisit)(uint32_t a, uint32_t b, uint32_t c);

/* Every triangle of the batch, by vertex index, in submission order. */
static void walk_triangles(TriVisit fn)
{
    uint32_t t, k[3];

    for (t = 0; tri_corners(s_gpu.prim, s_gpu.idx_count, t, k); t++)
        fn(s_gpu.idx[k[0]], s_gpu.idx[k[1]], s_gpu.idx[k[2]]);
}

static void raster_flat(uint32_t a, uint32_t b, uint32_t c)
{
    raster_indexed(a, b, c, vertex_color(a));
}

/* ── CPU-transformed triangles for a back end with only draw() ─────────── */

#define CPU_TRI_MAX (65536u * 3u)
static Nv2aVertex *s_tri_out;
static uint32_t    s_tri_n;
static int         s_tri_tex;
static uint32_t    s_tri_batches, s_tri_dark;

static void emit_cpu_tri(uint32_t a, uint32_t b, uint32_t c)
{
    const uint32_t ix[3] = { a, b, c };
    Nv2aVertex v[3], out[4];
    int k, n;

    for (k = 0; k < 3; k++) {
        float p[4], uv[2];
        if (!vertex_position(ix[k], p))
            return;
        v[k].x = p[0]; v[k].y = p[1]; v[k].z = p[2]; v[k].rhw = p[3];
        v[k].diffuse = vertex_color(ix[k]);
        v[k].u = v[k].v = 0.0f;
        if (s_tri_tex && fetch_texcoord(ix[k], uv)) {
            v[k].u = uv[0];
            v[k].v = uv[1];
        }
    }
    n = nv2a_clip_near(v, out);
    for (k = 1; k + 1 < n && s_tri_n + 3 <= CPU_TRI_MAX; k++) {
        s_tri_out[s_tri_n++] = out[0];
        s_tri_out[s_tri_n++] = out[k];
        s_tri_out[s_tri_n++] = out[k + 1];
    }
}

static void draw_via_backend(void)
{
    const VertexAttr *tc = texcoord_attr();
    Nv2aSurface surf;
    Nv2aTexture tex;
    Nv2aBatch b;

    if (!s_tri_out && !(s_tri_out = (Nv2aVertex *)malloc(CPU_TRI_MAX * sizeof *s_tri_out)))
        return;
    s_tri_n = 0;
    s_tri_tex = s_gpu.tex.valid && tc->offset && tc->stride;
    walk_triangles(emit_cpu_tri);
    if (!s_tri_n)
        return;
    s_tri_batches++;
    if (s_reg[0x0314 / 4] && (s_tri_out[0].diffuse & 0xF8F8F8u) == 0)
        s_tri_dark++;
    current_surface(&surf);
    tex.offset = s_gpu.tex.offset;
    tex.width = s_gpu.tex.width;
    tex.height = s_gpu.tex.height;
    tex.pitch = s_gpu.tex.pitch;
    tex.color = s_gpu.tex.color;
    tex.addr_u = s_gpu.tex.addr_u;
    tex.addr_v = s_gpu.tex.addr_v;
    b.vertices = s_tri_out;
    b.count = s_tri_n;
    b.texture = s_tri_tex ? &tex : NULL;
    b.state = &s_gpu.rs;
    s_backend->draw(&surf, &b);
    s_gpu.tris_drawn += s_tri_n / 3;
}

/* Monotonic: batches drawn through draw(), batches skipped as not screen
 * space, lit batches whose first vertex came out black, triangles drawn. */
void nv2a_pb_exec_get_stats(uint32_t out[4])
{
    out[0] = s_tri_batches;
    out[1] = s_gpu.batches_untransformed;
    out[2] = s_tri_dark;
    out[3] = s_gpu.tris_drawn;
}

/* ── Off-screen culling ────────────────────────────────────────────────────
 *
 * A batch whose every vertex lies beyond one edge of the clip rectangle draws
 * nothing (draws are scissored to it). The test needs no per-vertex transform:
 * take the box of attribute 0 over the gathered vertices and push its eight
 * corners through the transform. When the screen position is a linear-
 * fractional function of the position, (a.p + b) / (d.p + e), with a
 * denominator of one sign over the box, each screen coordinate is monotone
 * along every line and so takes its extremes at corners: the corners bound
 * every vertex. That holds for the fixed-function transform when w > 0 at all
 * corners (w is affine, so its minimum is at a corner), and for a vertex
 * program whose oPos slice nv2a_vsh_slice() types as such. Anything else --
 * a corner behind the eye, NaN or infinity, a program the analysis cannot
 * type -- is not culled. A 2-pixel margin covers rasterisation rounding.
 * RECOMP_CULL_CHECK=1 runs every rejected batch through the CPU interpreter
 * and cancels the rejection if any vertex could show. */

enum { CULL_DRAW, CULL_SKIP, CULL_NO_PROGRAM, CULL_NO_ATTRIBUTE, CULL_BEHIND, CULL_NOT_TESTED };

static struct {
    uint32_t draws, tested, offscreen, no_program, no_attribute, behind;
    uint32_t lookups, analysed;
    uint32_t eq_all, eq_but_consts, eq_but_cv;
    uint32_t mismatches;                /* since start */
    uint64_t test_ns, test_verts;
    uint32_t frames;
    uint64_t last_ms;
} s_offscr;

#define SLICE_CACHE 64
typedef struct { uint64_t hash; uint32_t start; int valid; Nv2aVshSlice sl; } SliceSlot;
static SliceSlot *s_slice_tab;
static const Nv2aVshSlice *s_slice_mru;
static uint32_t s_slice_mru_gen;

/* "K" constant, "A" affine, "/3" over kept reciprocal 3, "?" not provable. */
static void vtype_label(Nv2aVshType t, char *buf, size_t size)
{
    if (t.any)
        snprintf(buf, size, "?");
    else if (t.has_den)
        snprintf(buf, size, "%s/%u", t.deg ? "A" : "K", t.den);
    else
        snprintf(buf, size, "%s", t.deg ? "A" : "K");
}

static void offscr_trace(const Nv2aVshSlice *sl)
{
    static int shown;
    uint32_t i;
    char tx[16], ty[16], tw[16];
    if (!sw_cull_trace() || shown >= 40)
        return;
    shown++;
    vtype_label(sl->tx, tx, sizeof tx);
    vtype_label(sl->ty, ty, sizeof ty);
    vtype_label(sl->tw, tw, sizeof tw);
    fprintf(stderr, "  [cull] program at %u: %s%s%s, slice %u, oPos types x %s y %s w %s, den %d%s\n",
            s_xfp.start, sl->eligible ? "eligible" : "not eligible", sl->eligible ? "" : ": ",
            sl->eligible ? "" : sl->why, sl->n, tx, ty, tw, sl->den,
            sl->fast ? ", fast form" : "");
    for (i = 0; i < sl->n; i++) {
        const Nv2aVshIns *in = &sl->ins[i];
        fprintf(stderr, "  [cull]   %2u mac %u ilu %u c[%u]%s v%u dest r%u mask %X/%X out %X%s%u\n",
                i, in->mac, in->ilu, in->cindex, in->rel ? "+a0" : "", in->input, in->dest,
                in->mac_mask, in->ilu_mask, in->out_mask, in->out_file ? " o" : " c", in->out_addr);
    }
}

static const Nv2aVshSlice *slice_for_program(void)
{
    SliceSlot *e;
    uint64_t h;

    if (s_slice_mru && s_slice_mru_gen == s_xfp.pgen)
        return s_slice_mru;
    s_offscr.lookups++;                     /* cache lookups past the reuse, since start */
    if (!s_slice_tab && !(s_slice_tab = (SliceSlot *)calloc(SLICE_CACHE, sizeof *s_slice_tab)))
        return NULL;
    h = nv2a_vsh_hash((const uint32_t (*)[4])s_xfp.prog, s_xfp.start);
    e = &s_slice_tab[(h ^ (h >> 29)) % SLICE_CACHE];
    if (!e->valid || e->hash != h || e->start != s_xfp.start) {
        nv2a_vsh_slice((const uint32_t (*)[4])s_xfp.prog, s_xfp.start, &e->sl);
        e->hash = h;
        e->start = s_xfp.start;
        e->valid = 1;
        s_offscr.analysed++;
        offscr_trace(&e->sl);
    }
    s_slice_mru = &e->sl;
    s_slice_mru_gen = s_xfp.pgen;
    return &e->sl;
}

#define NV2A_REG_VA 0xFD000000u         /* the NV2A's register window in the guest */

/* 1 if guest bytes [first, end) lie inside one mapped window: RAM and its
 * mirror views from 0, the contiguous window, or the tiled aperture (which
 * shows RAM again below the NV2A registers). */
static int guest_span_ok(uint64_t first, uint64_t end)
{
    const uint64_t ram = xbox_GetMappedSize();
    const uint64_t tiled = ram < (uint64_t)NV2A_REG_VA - XBOX_TILED_BASE
                         ? ram : (uint64_t)NV2A_REG_VA - XBOX_TILED_BASE;

    if (!ram || end < first)
        return 0;
    if (end <= ram * (1u + XBOX_NUM_MIRRORS))
        return 1;
    if (first >= XBOX_CONTIG_BASE && end <= (uint64_t)XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE)
        return 1;
    return first >= XBOX_TILED_BASE && end <= (uint64_t)XBOX_TILED_BASE + tiled;
}

/* Every array the batch [lo, lo + n) reads lies in guest memory; else the
 * batch is dropped (said once): a stale offset must not read past the map. */
static int arrays_in_guest(uint32_t lo, uint32_t n)
{
    static int said;
    uint32_t a;

    if (s_gpu.inline_active)
        return 1;                           /* bounded by the inline buffer */
    for (a = 0; a < NV_VERTEX_ATTRS; a++) {
        const VertexAttr *at = &s_gpu.attr[a];
        uint64_t first, end;
        if (!at->size || !at->stride || !at->offset)
            continue;
        first = (uint64_t)at->offset + (uint64_t)lo * at->stride;
        end = first + (uint64_t)(n - 1) * at->stride + nv2a_attr_inline_bytes(at->type, at->size);
        if (guest_span_ok(first, end))
            continue;
        if (!said) {
            said = 1;
            fprintf(stderr, "  [GPU] batch skipped: attribute %u reads 0x%llX..0x%llX, outside guest"
                            " memory (said once)\n", a, (unsigned long long)first,
                    (unsigned long long)end);
        }
        return 0;
    }
    return 1;
}

/* Where the position array of vertices [lo, lo + n) starts, or NULL. */
static const uint8_t *pos_bytes(uint32_t lo, uint32_t n)
{
    const VertexAttr *a = &s_gpu.attr[0];
    uint64_t first = (uint64_t)a->offset + (uint64_t)lo * a->stride;

    if (!a->size || !a->stride)
        return NULL;
    if (s_gpu.inline_active) {
        uint64_t end = first + (uint64_t)(n - 1) * a->stride + nv2a_attr_inline_bytes(a->type, a->size);
        if (end > (uint64_t)s_gpu.inline_count * 4)
            return NULL;
        return (const uint8_t *)s_gpu.inline_buf + first;
    }
    if (!a->offset)
        return NULL;
    if (!guest_span_ok(first, first + (uint64_t)(n - 1) * a->stride
                                     + nv2a_attr_inline_bytes(a->type, a->size)))
        return NULL;
    return (const uint8_t *)xbox_GetMemoryOffset() + first;
}

static int offscr_test(uint32_t lo, uint32_t n)
{
    const Nv2aVshSlice *sl = NULL;
    const uint8_t *base;
    float blo[3], bhi[3], min_x = INFINITY, max_x = -INFINITY, min_y = INFINITY, max_y = -INFINITY;
    uint32_t xform = xform_kind(), k;
    int sign = 0;

    if (s_gpu.prim < NV_PRIM_TRIANGLES || s_gpu.prim > NV_PRIM_POLYGON
        || !s_gpu.clip_w || !s_gpu.clip_h || xform == 0)
        return CULL_NOT_TESTED;
    if (xform == 2 && (!(sl = slice_for_program()) || !sl->eligible))
        return CULL_NO_PROGRAM;
    base = pos_bytes(lo, n);
    if (!base || !nv2a_attr_box(s_gpu.attr[0].type, s_gpu.attr[0].size, s_gpu.attr[0].stride,
                                base, n, blo, bhi))
        return CULL_NO_ATTRIBUTE;
    for (k = 0; k < 8; k++) {
        float p[3], x, y, d;
        p[0] = (k & 1) ? bhi[0] : blo[0];
        p[1] = (k & 2) ? bhi[1] : blo[1];
        p[2] = (k & 4) ? bhi[2] : blo[2];
        if (xform == 1) {
            if (!nv2a_ff_screen(s_gpu.composite, s_gpu.vp_offset, s_gpu.aa_sx, s_gpu.aa_sy, p, &x, &y))
                return CULL_BEHIND;
        } else {
            if (!nv2a_vsh_slice_eval(sl, (const float (*)[4])s_xfp.cst, p, &x, &y, &d))
                return CULL_BEHIND;
            if (sl->den >= 0) {
                int s = d > 0.0f ? 1 : -1;
                if (sign && s != sign)
                    return CULL_BEHIND;
                sign = s;
            }
            x *= s_gpu.aa_sx;
            y *= s_gpu.aa_sy;
        }
        if (x < min_x) min_x = x;
        if (x > max_x) max_x = x;
        if (y < min_y) min_y = y;
        if (y > max_y) max_y = y;
    }
    return nv2a_box_offscreen(min_x, max_x, min_y, max_y,
                              s_gpu.clip_x, s_gpu.clip_y, s_gpu.clip_w, s_gpu.clip_h)
           ? CULL_SKIP : CULL_DRAW;
}

/* RECOMP_CULL_CHECK: 1 if some vertex of a rejected batch could show. */
static int offscr_recheck(void)
{
    uint32_t i;
    float x0 = (float)s_gpu.clip_x, x1 = (float)(s_gpu.clip_x + s_gpu.clip_w);
    float y0 = (float)s_gpu.clip_y, y1 = (float)(s_gpu.clip_y + s_gpu.clip_h);

    for (i = 0; i < s_gpu.idx_count; i++) {
        float p[4];
        if (!vertex_position(s_gpu.idx[i], p) || p[3] < 0.0f)
            return 1;
        if (p[0] >= x0 && p[0] <= x1 && p[1] >= y0 && p[1] <= y1)
            return 1;
    }
    return 0;
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint64_t fnv1a(uint64_t h, uint32_t v)
{
    int b;
    for (b = 0; b < 32; b += 8) {
        h ^= (v >> b) & 0xFFu;
        h *= 1099511628211ull;
    }
    return h;
}

/* Is the whole batch the same as the previous one (statistics only)? */
static void offscr_note_repeat(uint32_t lo, uint32_t n)
{
    static uint32_t *last_regs;
    static uint32_t last_pgen, last_op, last_cgen, last_n;
    static uint64_t last_ihash, last_lhash;
    static int have_last;
    uint64_t hi = 1469598103934665603ull, hl = 1469598103934665603ull;
    uint32_t i, a;
    int same_state;

    if (!last_regs && !(last_regs = (uint32_t *)malloc(sizeof s_reg)))
        return;
    for (i = 0; i < s_gpu.idx_count; i++)
        hi = fnv1a(hi, s_gpu.idx[i] - lo);
    for (a = 0; a < NV_VERTEX_ATTRS; a++) {
        const VertexAttr *at = &s_gpu.attr[a];
        hl = fnv1a(hl, at->offset + lo * at->stride);
        hl = fnv1a(hl, at->type | at->size << 8 | at->stride << 16);
    }
    /* the texture offsets (0x1B00 + 0x40 * stage) are part of the register file */
    same_state = have_last && last_pgen == s_xfp.pgen && last_op == s_gpu.prim
              && memcmp(last_regs, s_reg, sizeof s_reg) == 0;
    if (same_state) {
        int same_vertices = last_ihash == hi && last_lhash == hl && last_n == n;
        if (same_vertices && last_cgen == s_xfp.cgen)
            s_offscr.eq_all++;
        else if (same_vertices)
            s_offscr.eq_but_consts++;
        else
            s_offscr.eq_but_cv++;
    }
    memcpy(last_regs, s_reg, sizeof s_reg);
    last_pgen = s_xfp.pgen;
    last_op = s_gpu.prim;
    last_cgen = s_xfp.cgen;
    last_n = n;
    last_ihash = hi;
    last_lhash = hl;
    have_last = 1;
}

/* RECOMP_DRAW_STATS: every 10 s, per frame. Called at each flip. */
static void offscr_report(void)
{
    uint64_t now = GetTickCount64();
    uint32_t f;

    if (!sw_draw_stats())
        return;
    s_offscr.frames++;
    if (!s_offscr.last_ms)
        s_offscr.last_ms = now;
    if (now - s_offscr.last_ms < 10000)
        return;
    f = s_offscr.frames ? s_offscr.frames : 1;
    fprintf(stderr, "[cull] program lookups %u, analysed %u\n", s_offscr.lookups, s_offscr.analysed);
    fprintf(stderr, "[cull] test %.2f us/draw, %.0f vertices/draw\n",
            s_offscr.tested ? s_offscr.test_ns / 1000.0 / s_offscr.tested : 0.0,
            s_offscr.tested ? (double)s_offscr.test_verts / s_offscr.tested : 0.0);
    fprintf(stderr, "[cull] per frame: %u draws, %u tested, %u off screen (%s); not tested: %u program,"
                    " %u attribute, %u behind the eye; check mismatches %u | same as previous: %u all,"
                    " %u but constants, %u but constants+vertices\n",
            s_offscr.draws / f, s_offscr.tested / f, s_offscr.offscreen / f, sw_cull() ? "skipped" : "drawn",
            s_offscr.no_program / f, s_offscr.no_attribute / f, s_offscr.behind / f, s_offscr.mismatches,
            s_offscr.eq_all / f, s_offscr.eq_but_consts / f, s_offscr.eq_but_cv / f);
    fflush(stderr);
    {
        /* mismatches, lookups and analyses are totals since start */
        uint32_t mism = s_offscr.mismatches, lk = s_offscr.lookups, an = s_offscr.analysed;
        memset(&s_offscr, 0, sizeof s_offscr);
        s_offscr.mismatches = mism;
        s_offscr.lookups = lk;
        s_offscr.analysed = an;
        s_offscr.last_ms = now;
    }
}

/* 1 if the batch [lo, lo + n) is off screen and is to be skipped. */
static int offscr_skip(uint32_t lo, uint32_t n)
{
    int stats = sw_draw_stats(), r;
    uint64_t t0 = 0;

    if (stats)
        s_offscr.draws++;
    if (!sw_cull() && !stats)
        return 0;
    if (stats)
        t0 = now_ns();
    r = offscr_test(lo, n);
    /* "tested": the corners were evaluated (a corner behind the eye counts) */
    if (stats && r != CULL_NOT_TESTED && r != CULL_NO_PROGRAM && r != CULL_NO_ATTRIBUTE) {
        s_offscr.tested++;
        s_offscr.test_ns += now_ns() - t0;
        s_offscr.test_verts += n;
    }
    if (r == CULL_SKIP && sw_cull_check() && offscr_recheck()) {
        if (++s_offscr.mismatches <= 20)
            fprintf(stderr, "[cull] MISMATCH: batch rejected but a vertex is on screen"
                            " (xform %s, prog start %u, %u indices)\n",
                    uses_program() ? "program" : "fixed", s_xfp.start, s_gpu.idx_count);
        r = CULL_DRAW;
    }
    switch (r) {
    case CULL_SKIP:         s_offscr.offscreen++; break;
    case CULL_NO_PROGRAM:   s_offscr.no_program++; break;
    case CULL_NO_ATTRIBUTE: s_offscr.no_attribute++; break;
    case CULL_BEHIND:       s_offscr.behind++; break;
    default: break;
    }
    if (stats && r != CULL_SKIP)
        offscr_note_repeat(lo, n);
    return r == CULL_SKIP && sw_cull();
}

/* ── The raw batch: everything goes to the back end as submitted ───────── */

static float    *s_rb_floats;
static uint32_t  s_rb_floats_cap;           /* vertices */
static uint32_t *s_rb_indices;
static uint32_t  s_rb_indices_cap;
static Nv2aRawBatch s_rb;

/* Bytes of one element passed as stored, 0 if the type is not passed so. */
static uint32_t stored_bytes(uint32_t type, uint32_t size)
{
    if (size > 4)
        return 0;
    switch (type) {
    case 0:  return size == 4 ? 4 : 0;
    case 2:  return 4 * size;
    case 4:  return size;
    case 1:
    case 5:  return 2 * size;
    default: return 0;
    }
}

static int grow(void **buf, uint32_t *cap, uint32_t need, size_t unit)
{
    void *p;
    if (need <= *cap)
        return 1;
    p = realloc(*buf, (size_t)(need + 1024u) * unit);
    if (!p)
        return 0;
    *buf = p;
    *cap = need + 1024u;
    return 1;
}

static void send_raw(void)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    uint32_t lo, hi, n, i, a, s;
    uint16_t present = 0, direct = 0;
    int is_inline = s_gpu.inline_active;

    lo = hi = s_gpu.idx[0];
    for (i = 1; i < s_gpu.idx_count; i++) {
        if (s_gpu.idx[i] < lo) lo = s_gpu.idx[i];
        if (s_gpu.idx[i] > hi) hi = s_gpu.idx[i];
    }
    n = hi - lo + 1;
    if (n > (1u << 20))
        return;                                 /* not a real batch */
    if (!arrays_in_guest(lo, n))
        return;
    if (offscr_skip(lo, n)) {
        s_gpu.drawn_offset = s_gpu.color_offset;
        s_gpu.drawn_pitch = s_gpu.pitch;
        return;
    }
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].size && s_gpu.attr[a].stride)
            present |= (uint16_t)(1u << a);

    memset(&s_rb, 0, sizeof s_rb);
    if ((s_backend->flags & NV2A_BACKEND_RAW_DIRECT) && sw_gl_direct()) {
        for (a = 0; a < NV_VERTEX_ATTRS; a++) {
            const VertexAttr *at = &s_gpu.attr[a];
            uint32_t elem = stored_bytes(at->type, at->size);
            uint64_t first = (uint64_t)at->offset + (uint64_t)lo * at->stride;
            uint64_t end = first + (uint64_t)(n - 1) * at->stride + elem;
            const uint8_t *ptr;
            if (!(present & (1u << a)) || !elem)
                continue;
            if (is_inline) {
                if (end > (uint64_t)s_gpu.inline_count * 4)
                    continue;
                ptr = (const uint8_t *)s_gpu.inline_buf + first;
            } else {
                if (!at->offset)
                    continue;
                ptr = mem + first;
            }
            s_rb.direct[a].ptr = ptr;
            s_rb.direct[a].type = at->type;
            s_rb.direct[a].size = at->size;
            s_rb.direct[a].stride = at->stride;
            direct |= (uint16_t)(1u << a);
        }
    }

    if (!grow((void **)&s_rb_floats, &s_rb_floats_cap, n, NV_VERTEX_ATTRS * 4 * sizeof(float))
        || !grow((void **)&s_rb_indices, &s_rb_indices_cap, s_gpu.idx_count, sizeof(uint32_t)))
        return;
    /* The attributes the backend cannot read in place: all of them without direct arrays, else the
     * present ones it does not read (packed normals). Only those are converted, vertex by vertex:
     * testing 16 attributes per vertex cost ~8M iterations a frame in a level of 600 draws of ~800
     * vertices each (hpcos Mulpeppers, 2026-12-20). */
    {
        uint16_t need = direct ? (uint16_t)(present & ~direct) : (uint16_t)0xFFFFu;
        for (i = 0; need && i < n; i++) {
            float *row = s_rb_floats + (size_t)i * NV_VERTEX_ATTRS * 4;
            uint32_t m;
            for (m = need; m; m &= m - 1) {
                a = (uint32_t)__builtin_ctz(m);
                if (!fetch_attr(&s_gpu.attr[a], lo + i, row + 4 * a))
                    memcpy(row + 4 * a, s_gpu.attr_const[a], 4 * sizeof(float));
            }
        }
    }
    for (i = 0; i < s_gpu.idx_count; i++)
        s_rb_indices[i] = s_gpu.idx[i] - lo;

    s_rb.prim = s_gpu.prim;
    s_rb.vertex_count = n;
    s_rb.attr_present = present;
    s_rb.attrs = s_rb_floats;
    s_rb.indices = s_rb_indices;
    s_rb.index_count = s_gpu.idx_count;
    s_rb.regs = s_reg;
    s_rb.vp_program = (const uint32_t (*)[4])s_xfp.prog;
    s_rb.vp_slots = NV2A_VSH_SLOTS;
    s_rb.vp_consts = (const float (*)[4])s_xfp.cst;
    s_rb.vp_const_count = NV2A_VSH_CONSTS;
    current_surface(&s_rb.surface);
    s_rb.color_va = s_rb.surface.color_va;
    s_rb.zeta_va = s_gpu.rs.zeta_va;
    s_rb.xform = xform_kind();
    memcpy(s_rb.composite, s_gpu.composite, sizeof s_rb.composite);
    memcpy(s_rb.vp_offset, s_gpu.vp_offset, sizeof s_rb.vp_offset);
    s_rb.aa_sx = s_gpu.aa_sx;
    s_rb.aa_sy = s_gpu.aa_sy;
    s_rb.vp_start = s_xfp.start;
    s_rb.vp_prog_gen = s_xfp.pgen ? s_xfp.pgen : 1;
    s_rb.vp_const_gen = s_xfp.cgen ? s_xfp.cgen : 1;
    for (s = 0; s < 4; s++) {
        uint32_t t = s_reg[(NV097_SET_TEXTURE_OFFSET + 0x40 * s) / 4];
        uint32_t pal = s_reg[(NV097_SET_TEXTURE_OFFSET + 0x40 * s + 0x20) / 4] & ~0x3Fu;
        s_rb.tex_va[s] = t ? dma_resolve(t) : 0;
        s_rb.pal_va[s] = pal ? dma_resolve(pal) : 0;
    }
    s_rb.attr_direct = direct;
    memcpy(s_rb.attr_const, s_gpu.attr_const, sizeof s_rb.attr_const);
    s_rb.attr_const_gen = s_gpu.attr_const_gen;
    /* The inline payload is overwritten by the next batch. */
    if (is_inline)
        s_vmem_epoch++;
    s_rb.vtx_epoch = s_vmem_epoch;

    s_backend->draw_raw(&s_rb);
    if (is_inline)
        s_vmem_epoch++;
    s_gpu.tris_drawn += s_gpu.idx_count / 3;
    s_gpu.drawn_offset = s_gpu.color_offset;
    s_gpu.drawn_pitch = s_gpu.pitch;
}

/* RECOMP_SKIP_TRACE: what a batch skipped as not screen space looked like. */
static void trace_skipped(void)
{
    static uint32_t skipped;
    float p[4] = { 0, 0, 0, 0 };
    int ok;

    if (!sw_skip_trace() || skipped++ % 1000)
        return;
    ok = s_gpu.idx_count && vertex_position(s_gpu.idx[0], p);
    fprintf(stderr, "  [SKIP] xform=%u vp=%d ffp=%d start=%u n=%u attr0 off=%08X stride=%u type=%u"
                    " | pos ok=%d (%.2f %.2f %.3f rhw %.4f) clip %ux%u\n",
            s_gpu.tmode, uses_program(), uses_fixed_function(), s_xfp.start, s_gpu.idx_count,
            s_gpu.attr[0].offset, s_gpu.attr[0].stride, s_gpu.attr[0].type, ok,
            p[0], p[1], p[2], p[3], s_gpu.clip_w, s_gpu.clip_h);
    if (uses_program() && s_gpu.idx_count) {
        const Nv2aVshResult *r = interp_vertex(s_gpu.idx[0]);
        fprintf(stderr, "  [SKIP]   raw oPos %g %g %g %g  aa %g x %g\n",
                r->pos[0], r->pos[1], r->pos[2], r->pos[3], s_gpu.aa_sx, s_gpu.aa_sy);
    }
}

/* RECOMP_FFP_TRACE: the matrix and first vertices of the first batches. */
static void trace_ffp(void)
{
    static int shown;
    uint32_t k;
    if (!sw_ffp_trace() || shown >= 4)
        return;
    shown++;
    fprintf(stderr, "  [FFP] batch %d: composite", shown);
    for (k = 0; k < 16; k++)
        fprintf(stderr, " %g", s_gpu.composite[k]);
    fprintf(stderr, " | offset %g %g %g %g\n", s_gpu.vp_offset[0], s_gpu.vp_offset[1],
            s_gpu.vp_offset[2], s_gpu.vp_offset[3]);
    for (k = 0; k < s_gpu.idx_count && k < 4; k++) {
        float p[4];
        if (vertex_position(s_gpu.idx[k], p))
            fprintf(stderr, "  [FFP]   v%u -> %.2f %.2f %.4f rhw %.5f\n", s_gpu.idx[k], p[0], p[1], p[2], p[3]);
    }
}

static void raster_batch(void)
{
    uint32_t before = s_gpu.tris_drawn;

    s_xfp.stamp++;                              /* a new batch: new interpreter results */
    if (s_gpu.idx_count < prim_min_vertices())
        return;
    if (s_backend && s_backend->draw_raw) {
        send_raw();
        return;
    }
    if (!batch_is_screen_space()) {
        s_gpu.batches_untransformed++;
        trace_skipped();
        return;
    }
    if (uses_fixed_function())
        s_gpu.batches_ffp++;
    if (s_backend && s_backend->draw) {
        draw_via_backend();
        s_gpu.drawn_offset = s_gpu.color_offset;
        s_gpu.drawn_pitch = s_gpu.pitch;
        return;
    }
    if (uses_fixed_function())
        trace_ffp();

    /* Count why, once per batch: the texture stage cannot change inside one. */
    {
        const VertexAttr *tc = texcoord_attr();

        if (!(tc->offset && tc->stride))
            s_gpu.batches_no_uv++;
        else if (!s_gpu.tex.valid)
            s_gpu.batches_no_tex++;
        else {
            s_gpu.batches_textured++;
            note_texture_use();
        }
    }

    walk_triangles(raster_flat);

    if (s_gpu.tris_drawn && (s_gpu.tris_drawn % 500) == 0)
        fprintf(stderr, "  [GPU] %u triangles rasterised\n", s_gpu.tris_drawn);

    /* Capture the surface while the geometry is still on it.
     *
     * The periodic report dumps too, but a title clears every frame and draws
     * in only some of them, so a report almost always lands on a surface that
     * was wiped a moment ago -- which reads as "nothing was drawn" when the
     * triangles went down correctly just before it. A few frames that actually
     * contain geometry are worth more than any number of clears. */
    if (s_gpu.tris_drawn != before && s_drawn_dumps < FB_DUMP_AFTER_DRAW) {
        s_drawn_dumps++;
        dump_surface_bmp();
    }
}

/* RECOMP_PB_EXEC_VERBOSE: dump batches -- 3,000 from flip RECOMP_TRACE_FLIP=<n>,
 * or the first 6 from boot when that is unset. */
static int trace_this_batch(void)
{
    static long from = -2;
    static uint32_t shown;
    if (from == -2) {
        const char *e = getenv("RECOMP_TRACE_FLIP");
        from = e && *e ? atol(e) : -1;
    }
    if (from >= 0 && s_gpu.flips < (uint32_t)from)
        return 0;
    return shown++ < (from >= 0 ? 3000u : 6u);
}

static void trace_regs(const char *what, uint32_t first, uint32_t count)
{
    uint32_t k;
    fprintf(stderr, "  [GPU]   %s:", what);
    for (k = 0; k < count; k++)
        fprintf(stderr, " %g", reg_f(first + 4 * k));
    fprintf(stderr, "\n");
}

static void trace_batch_state(void)
{
    uint32_t k;
    const Nv2aRenderState *r = &s_gpu.rs;

    fprintf(stderr, "  [GPU] batch at flip %u: transform mode %u (xform %u), texture format 0x%08X\n",
            s_gpu.flips, s_gpu.tmode, xform_kind(), s_reg[0x1B04 / 4]);
    fprintf(stderr, "  [GPU]   lighting %u, light mask 0x%08X, colour material 0x%08X, control 0x%08X,"
                    " two-sided 0x%08X\n", s_reg[0x0314 / 4], s_reg[0x03BC / 4], s_reg[0x0298 / 4],
            s_reg[0x0294 / 4], s_reg[0x17C4 / 4]);
    trace_regs("scene ambient", 0x0A10, 3);
    for (k = 0; k < 6; k++) {
        uint32_t b = 0x1000 + 0x80 * k;
        fprintf(stderr, "  [GPU]   light %u: ambient %g %g %g diffuse %g %g %g range %g dir %g %g %g"
                        " pos %g %g %g atten %g %g %g\n", k,
                reg_f(b), reg_f(b + 4), reg_f(b + 8), reg_f(b + 0x0C), reg_f(b + 0x10), reg_f(b + 0x14),
                reg_f(b + 0x24), reg_f(b + 0x34), reg_f(b + 0x38), reg_f(b + 0x3C),
                reg_f(b + 0x5C), reg_f(b + 0x60), reg_f(b + 0x64),
                reg_f(b + 0x68), reg_f(b + 0x6C), reg_f(b + 0x70));
    }
    trace_regs("model-view", 0x0480, 16);
    trace_regs("inverse model-view", 0x0580, 16);
    fprintf(stderr, "  [GPU]   state: blend %u %X %X eq %X, alpha test %u func %X ref %u, depth %u func %X"
                    " write %u, mask %08X, cull %u face %X front %X, zeta 0x%08X clip %g..%g\n",
            r->blend_enable, r->blend_src, r->blend_dst, r->blend_eq, r->alpha_test_enable,
            r->alpha_func, r->alpha_ref, r->depth_test_enable, r->depth_func, r->depth_write,
            r->color_mask, r->cull_enable, r->cull_face, r->front_face, r->zeta_va,
            r->depth_min, r->depth_max);
    if (uses_program()) {
        for (k = s_xfp.start; k < NV2A_VSH_SLOTS && k < s_xfp.start + 40; k++) {
            fprintf(stderr, "  [VP] slot %3u: %08X %08X %08X\n", k,
                    s_xfp.prog[k][1], s_xfp.prog[k][2], s_xfp.prog[k][3]);
            if (s_xfp.prog[k][3] & 1)
                break;
        }
        for (k = 0; k < NV2A_VSH_CONSTS; k++)
            if (s_xfp.cst[k][0] || s_xfp.cst[k][1] || s_xfp.cst[k][2] || s_xfp.cst[k][3])
                fprintf(stderr, "  [VP] c[%3u] = %g %g %g %g\n", k,
                        s_xfp.cst[k][0], s_xfp.cst[k][1], s_xfp.cst[k][2], s_xfp.cst[k][3]);
    }
    for (k = 0; k < s_gpu.idx_count && k < 4; k++) {
        float p[4];
        if (vertex_position(s_gpu.idx[k], p))
            fprintf(stderr, "  [GPU]   screen v%u: %.2f %.2f %.4f rhw %.5f\n", s_gpu.idx[k], p[0], p[1], p[2], p[3]);
    }
}

/* What a batch actually contains. Before anything can be rasterised, the
 * question is what space attribute 0 arrives in: a title running a vertex
 * program hands over object-space positions that mean nothing without running
 * it, while pre-transformed screen-space coordinates can be drawn directly. */
static void draw_primitive(void)
{
    float v[4];
    uint32_t i;

    if (!s_gpu.prim || !s_gpu.idx_count)
        return;
    s_gpu.draws++;
    if (sw_verbose() && (s_gpu.draws % 200) == 0)
        fprintf(stderr, "  [GPU] draw #%u\n", s_gpu.draws);
    s_gpu.verts += s_gpu.idx_count;

    /* How many batches carry coordinates at all, and what range they span.
     * A pipeline that decodes perfectly and draws nothing is indistinguishable
     * from one that never ran, unless the vertices themselves are measured. */
    {
        float p[4];
        if (fetch_attr(&s_gpu.attr[0], s_gpu.idx[0], p)) {
            if (p[0] != 0.0f || p[1] != 0.0f || p[2] != 0.0f) {
                s_gpu.nonzero_draws++;
                if (p[0] < s_gpu.min_x) s_gpu.min_x = p[0];
                if (p[0] > s_gpu.max_x) s_gpu.max_x = p[0];
                if (p[1] < s_gpu.min_y) s_gpu.min_y = p[1];
                if (p[1] > s_gpu.max_y) s_gpu.max_y = p[1];
            }
        }
    }

    raster_batch();

    if (sw_verbose() && trace_this_batch()) {
        {
            trace_batch_state();
            fprintf(stderr, "  [GPU] prim %u, %u indices, pos attr:"
                            " off 0x%08X type %u size %u stride %u\n",
                    s_gpu.prim, s_gpu.idx_count, s_gpu.attr[0].offset,
                    s_gpu.attr[0].type, s_gpu.attr[0].size, s_gpu.attr[0].stride);
            /* The texture stage, for either kind of batch. This used to print
             * only for inline batches, which meant a title drawing through
             * vertex arrays -- Half-Life 2's menu, for one -- showed no
             * texture state at all, and the reason a quad sampled flat was
             * invisible. */
            fprintf(stderr, "  [GPU]   tex: off 0x%08X %ux%u pitch %u"
                            " colour 0x%02X swizzled %d valid %d\n",
                    s_gpu.tex.offset, s_gpu.tex.width, s_gpu.tex.height,
                    s_gpu.tex.pitch, s_gpu.tex.color,
                    d3d8_format_is_swizzled(s_gpu.tex.color), s_gpu.tex.valid);
            {
                uint32_t k;
                for (k = 0; k < s_gpu.idx_count && k < 3; k++) {
                    float t[2];
                    if (fetch_texcoord(s_gpu.idx[k], t))
                        fprintf(stderr, "  [GPU]   uv[%u] = %.3f %.3f\n",
                                k, t[0], t[1]);
                }
            }
            /* An inline batch has no guest buffer to go and look at -- the
             * vertices are the payload -- so print the payload too. */
            if (s_gpu.inline_active) {
                uint32_t k;
                fprintf(stderr, "  [GPU]   inline %u dwords:", s_gpu.inline_count);
                for (k = 0; k < s_gpu.inline_count && k < 16; k++)
                    fprintf(stderr, " %08X", s_gpu.inline_buf[k]);
                fprintf(stderr, "\n");
                for (k = 0; k < s_gpu.idx_count && k < 4; k++) {
                    float t[2];
                    if (fetch_texcoord(s_gpu.idx[k], t))
                        fprintf(stderr, "  [GPU]   uv[%u] = %.3f %.3f\n",
                                k, t[0], t[1]);
                }
                fprintf(stderr, "  [GPU]   tex: off 0x%08X %ux%u pitch %u"
                                " colour 0x%02X valid %d\n",
                        s_gpu.tex.offset, s_gpu.tex.width, s_gpu.tex.height,
                        s_gpu.tex.pitch, s_gpu.tex.color, s_gpu.tex.valid);
            }
            {
                /* Every attribute the batch has, not just position. If the
                 * other streams carry data and position does not, the problem
                 * is one buffer rather than the whole vertex path. */
                const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
                uint32_t a, k;
                for (a = 0; a < NV_VERTEX_ATTRS; a++) {
                    const VertexAttr *at = &s_gpu.attr[a];
                    uint32_t nz = 0;
                    if (!at->offset || !at->size)
                        continue;
                    for (k = 0; k < 64; k++)
                        if (mem[at->offset + k]) nz++;
                    fprintf(stderr, "  [GPU]   attr%-2u off 0x%08X type %u"
                                    " size %u stride %-3u  %u/64 bytes set\n",
                            a, at->offset, at->type, at->size, at->stride, nz);
                }
            }
            {
                /* Raw bytes at the array, in case the values read as zero:
                 * that looks the same whether the offset is wrong or the
                 * buffer genuinely has not been filled yet. */
                const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
                uint32_t k;
                fprintf(stderr, "  [GPU]   bytes @0x%08X:", s_gpu.attr[0].offset);
                for (k = 0; k < 32; k++)
                    fprintf(stderr, " %02X", mem[s_gpu.attr[0].offset + k]);
                fprintf(stderr, "\n");
                fprintf(stderr, "  [GPU]   indices:");
                for (k = 0; k < s_gpu.idx_count && k < 8; k++)
                    fprintf(stderr, " %u", s_gpu.idx[k]);
                fprintf(stderr, "\n");
            }
            for (i = 0; i < s_gpu.idx_count && i < 3; i++) {
                if (fetch_attr(&s_gpu.attr[0], s_gpu.idx[i], v))
                    fprintf(stderr, "  [GPU]   v[%u] = %.3f %.3f %.3f %.3f\n",
                            s_gpu.idx[i], v[0], v[1], v[2], v[3]);
            }
        }
    }
}

/* Draw the vertices the title wrote straight into the pushbuffer.
 *
 * INLINE_ARRAY carries no offsets and no indices: the dwords between BEGIN and
 * END *are* the vertex buffer, packed in attribute order using the same
 * SET_VERTEX_DATA_ARRAY_FORMAT registers an ordinary array would use. So the
 * whole batch is describable as a vertex array whose base happens to be that
 * payload, which means synthesising the layout and handing it to the existing
 * path -- rather than a second copy of the topology and rasterisation code.
 *
 * The title's own attribute table is saved and put back: these offsets and
 * strides are ours, and it has not stopped using its.
 *
 * ponytail: each attribute is padded to a whole dword. That is exact for the
 * float and D3DCOLOR formats every inline batch actually uses; a packed
 * sub-dword attribute would need the unpadded layout.
 */
static void draw_inline_array(void)
{
    VertexAttr saved[NV_VERTEX_ATTRS];
    uint32_t off = 0, a, i, vsize, count;

    memcpy(saved, s_gpu.attr, sizeof saved);

    for (a = 0; a < NV_VERTEX_ATTRS; a++) {
        uint32_t bytes;
        if (!s_gpu.attr[a].size)
            continue;
        switch (s_gpu.attr[a].type) {
        case 0:  bytes = 4;                        break;  /* D3DCOLOR   */
        case 2:  bytes = 4 * s_gpu.attr[a].size;   break;  /* float      */
        case 4:  bytes = s_gpu.attr[a].size;       break;  /* ubyte norm */
        case 1:                                         /* S1, S32K   */
        case 5:  bytes = 2 * s_gpu.attr[a].size;   break;
        case 6:  bytes = 4;                        break;  /* packed normal */
        default: bytes = 4 * s_gpu.attr[a].size;   break;
        }
        s_gpu.attr[a].offset = off;
        off += (bytes + 3u) & ~3u;
    }
    vsize = off;
    if (!vsize)
        goto out;

    count = (s_gpu.inline_count * 4) / vsize;
    if (count < prim_min_vertices() || count > NV_MAX_INDICES)
        goto out;
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].size)
            s_gpu.attr[a].stride = vsize;

    for (i = 0; i < count; i++)
        s_gpu.idx[i] = i;
    s_gpu.idx_count = count;

    s_gpu.inline_active = 1;
    draw_primitive();
    s_gpu.inline_active = 0;

out:
    memcpy(s_gpu.attr, saved, sizeof saved);
    s_gpu.idx_count = 0;
}

/* Draw the vertices SET_VERTEX3F/4F completed.
 *
 * Same trick as draw_inline_array: rather than a second copy of the topology
 * and rasterisation code, describe what was accumulated as an ordinary vertex
 * array and hand it to the existing path. The layout is ours and fixed, so
 * the attribute table is written out here rather than derived from the
 * title's format registers.
 *
 * The title's own table is saved and put back -- it has not stopped using it.
 *
 * ponytail: position, diffuse and texcoord0 only. That is what a 2D quad
 * carries and what this rasteriser samples; a second texcoord set or a normal
 * would need the D3D11 translator, not more slots here.
 */
static void draw_immediate(void)
{
    VertexAttr saved[NV_VERTEX_ATTRS];
    uint32_t i;

    if (s_gpu.imm_count < prim_min_vertices())
        return;

    memcpy(saved, s_gpu.attr, sizeof saved);
    memset(s_gpu.attr, 0, sizeof s_gpu.attr);
    /* Offsets are byte offsets into inline_buf here, not guest addresses --
     * fetch_attr reads them that way while inline_active is set, which is
     * also why 0 is a legal offset for position. */
    s_gpu.attr[0].type = 2; s_gpu.attr[0].size = 4;   /* position float4  */
    s_gpu.attr[0].offset = 0;
    s_gpu.attr[3].type = 0; s_gpu.attr[3].size = 4;   /* diffuse D3DCOLOR */
    s_gpu.attr[3].offset = 16;
    s_gpu.attr[9].type = 2; s_gpu.attr[9].size = 2;   /* texcoord0 float2 */
    s_gpu.attr[9].offset = 20;
    s_gpu.attr[0].stride = s_gpu.attr[3].stride = s_gpu.attr[9].stride =
        IMM_VERTEX_DWORDS * 4;

    for (i = 0; i < s_gpu.imm_count && i < NV_MAX_INDICES; i++)
        s_gpu.idx[i] = i;
    s_gpu.idx_count = i;

    /* fetch_attr bounds-checks against inline_count dwords. */
    s_gpu.inline_count = s_gpu.imm_count * IMM_VERTEX_DWORDS;
    s_gpu.inline_active = 1;
    draw_primitive();
    s_gpu.inline_active = 0;

    memcpy(s_gpu.attr, saved, sizeof saved);
    s_gpu.idx_count = 0;
    s_gpu.inline_count = 0;
}

/* A vertex is complete: append it in the layout draw_immediate describes. */
static void imm_emit_vertex(void)
{
    uint32_t at = s_gpu.imm_count * IMM_VERTEX_DWORDS;

    if (!s_gpu.prim || at + IMM_VERTEX_DWORDS > NV_MAX_INLINE)
        return;
    memcpy(&s_gpu.inline_buf[at],     s_gpu.imm_pos, 4 * sizeof(float));
    memcpy(&s_gpu.inline_buf[at + 4], &s_gpu.imm_diffuse, sizeof(uint32_t));
    memcpy(&s_gpu.inline_buf[at + 5], s_gpu.imm_tex, 2 * sizeof(float));
    s_gpu.imm_count++;
}

/* The immediate-mode writes. Returns 1 if `method` was one of them.
 *
 * Split out because it is a range test against five separate bases, and that
 * reads better than five more cases in an already long switch.
 */
static int imm_vertex_method(uint32_t method, uint32_t param)
{
    union { uint32_t u; float f; } v;
    v.u = param;

    /* Every SET_VERTEX_DATA* write sets the attribute's current value first;
     * the immediate-vertex handling below reads it. */
    if (nv2a_vertex_data(method, param, s_gpu.attr_const))
        s_gpu.attr_const_gen = gen_next(s_gpu.attr_const_gen);

    if (method >= NV097_SET_VERTEX_DATA2S
            && method < NV097_SET_VERTEX_DATA2S + NV_VERTEX_ATTRS * 4)
        return 1;
    if (method >= NV097_SET_VERTEX_DATA4S_M
            && method < NV097_SET_VERTEX_DATA4S_M + NV_VERTEX_ATTRS * 8)
        return 1;

    if (method >= NV097_SET_VERTEX4F && method < NV097_SET_VERTEX4F + 16) {
        uint32_t c = (method - NV097_SET_VERTEX4F) / 4;
        s_gpu.imm_pos[c] = v.f;
        if (c == 3)                      /* w completes the vertex */
            imm_emit_vertex();
        return 1;
    }
    if (method >= NV097_SET_VERTEX3F && method < NV097_SET_VERTEX3F + 12) {
        uint32_t c = (method - NV097_SET_VERTEX3F) / 4;
        s_gpu.imm_pos[c] = v.f;
        if (c == 2) {                    /* z completes it, w is implicitly 1 */
            s_gpu.imm_pos[3] = 1.0f;
            imm_emit_vertex();
        }
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA2F_M
            && method < NV097_SET_VERTEX_DATA2F_M + NV_VERTEX_ATTRS * 8) {
        uint32_t off = method - NV097_SET_VERTEX_DATA2F_M;
        if (off / 8 == 9)                /* attribute 9 is texture coord 0 */
            s_gpu.imm_tex[(off % 8) / 4] = v.f;
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4F_M
            && method < NV097_SET_VERTEX_DATA4F_M + NV_VERTEX_ATTRS * 16) {
        uint32_t off = method - NV097_SET_VERTEX_DATA4F_M;
        uint32_t attr = off / 16, c = (off % 16) / 4;
        if (attr == 0) {
            s_gpu.imm_pos[c] = v.f;
            if (c == 3)
                imm_emit_vertex();
        } else if (attr == 9 && c < 2) {
            s_gpu.imm_tex[c] = v.f;
        } else if (attr == 3) {
            /* hppoa-xbox-port: diffuse as four floats (D3D SetVertexData4f,
             * SET_VERTEX_DATA4F(3)); only the 4UB form was taken, so PoA's
             * shadow fade mask (black top row and closing line) came out white. */
            const float *d = s_gpu.attr_const[3];
            uint32_t k, b[4];
            for (k = 0; k < 4; k++) {
                float x = d[k] < 0.0f ? 0.0f : d[k] > 1.0f ? 1.0f : d[k];
                b[k] = (uint32_t)(x * 255.0f + 0.5f);
            }
            s_gpu.imm_diffuse = b[3] << 24 | b[0] << 16 | b[1] << 8 | b[2];   /* D3DCOLOR */
        }
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4UB
            && method < NV097_SET_VERTEX_DATA4UB + NV_VERTEX_ATTRS * 4) {
        if ((method - NV097_SET_VERTEX_DATA4UB) / 4 == 3)   /* diffuse */
            s_gpu.imm_diffuse = param;
        return 1;
    }
    return 0;
}
/* ── Render state for a back end ─────────────────────────────────────────
 * Stored as the title sent it (NV2A's GL enums); the depth range as floats,
 * the depth surface resolved. 1 if `method` was one of them. */
static int rs_capture(uint32_t method, uint32_t param)
{
    Nv2aRenderState *r = &s_gpu.rs;
    float f;

    memcpy(&f, &param, 4);
    switch (method) {
    case 0x0300: r->alpha_test_enable = param; break;
    case 0x0304: r->blend_enable = param; break;
    case 0x0308: r->cull_enable = param; break;
    case 0x030C: r->depth_test_enable = param; break;
    case 0x033C: r->alpha_func = param; break;
    case 0x0340: r->alpha_ref = param; break;
    case 0x0344: r->blend_src = param; break;
    case 0x0348: r->blend_dst = param; break;
    case 0x034C: r->blend_color = param; break;
    case 0x0350: r->blend_eq = param; break;
    case 0x0354: r->depth_func = param; break;
    case 0x0358: r->color_mask = param; break;
    case 0x035C: r->depth_write = param; break;
    case 0x0394: r->depth_min = f; break;
    case 0x0398: r->depth_max = f; break;
    case 0x039C: r->cull_face = param; break;
    case 0x03A0: r->front_face = param; break;
    case 0x0214: r->zeta_va = param ? dma_resolve(param) : 0; break;   /* SET_SURFACE_ZETA_OFFSET */
    case 0x1D8C: s_gpu.zstencil_clear = param; break;                  /* SET_ZSTENCIL_CLEAR_VALUE */
    default: return 0;
    }
    return 1;
}

/* ── The driver side: software-method traps and flips ────────────────────
 *
 * NV097_NO_OPERATION with a non-zero parameter raises a PGRAPH software-method
 * interrupt, and PGRAPH stalls until the driver has handled it; a trap is never
 * dropped. XDK D3D uses it for its fences (NOP after a wait-for-idle, then it
 * sleeps on an event its PGRAPH handler sets) and for Present (data
 * (interval << 5) | 1). The registers below are offsets in the NV2A aperture
 * at guest 0xFD000000; the interrupt is vector 3. */
#define NV_PMC_INTR_0      0x000100u
#define NV_PMC_INTR_EN     0x000140u
#define NV_PMC_PGRAPH      0x00001000u
#define NV_PGRAPH_INTR     0x400100u
#define NV_PGRAPH_NSOURCE  0x400108u
#define NV_PGRAPH_TRAPPED_ADDR 0x400704u
#define NV_PGRAPH_TRAPPED_DATA 0x400708u
#define NV_PGRAPH_FIFO     0x400720u
#define NV_PGRAPH_PATT_COLOR0 0x400B10u
#define NV_IRQ_GPU         3u

static volatile uint32_t *nv_reg(uint32_t off)
{
    return (volatile uint32_t *)((uint8_t *)xbox_GetMemoryOffset() + NV2A_REG_VA + off);
}

/* Atomic: the GPU register threads and the vblank tick change other bits of the same words. */
static void nv_set(uint32_t off, uint32_t bits)   { __atomic_fetch_or(nv_reg(off), bits, __ATOMIC_SEQ_CST); }
static void nv_clear(uint32_t off, uint32_t bits) { __atomic_fetch_and(nv_reg(off), ~bits, __ATOMIC_SEQ_CST); }

static volatile LONG s_swm_hooked;      /* a project wraps the PGRAPH handler */
static volatile LONG s_swm_lock;
static volatile LONG s_swm_done;
static volatile LONG s_retire_hooked;      /* a project reports retired flips */
static volatile LONG s_retire_pending;
static HANDLE        s_drv_wake;     /* trap taken / flip retired */
static uint32_t      s_swm_count;

static pthread_once_t s_drv_wake_once = PTHREAD_ONCE_INIT;

static void drv_wake_create(void)
{
    s_drv_wake = CreateEventA(NULL, FALSE, FALSE, NULL);   /* auto-reset, unsignalled */
}

/* The game's hooks may signal from their own threads before the first method,
 * so the event is made on first use by whichever thread gets there. */
static void drv_wake_signal(void)
{
    pthread_once(&s_drv_wake_once, drv_wake_create);
    SetEvent(s_drv_wake);
}

/* Up to 1 ms: a missed signal costs no more than that. */
static void drv_wake_wait(void)
{
    pthread_once(&s_drv_wake_once, drv_wake_create);
    WaitForSingleObject(s_drv_wake, 1);
}

static int swm_try_lock(void)
{
    return InterlockedCompareExchange(&s_swm_lock, 1, 0) == 0;
}

void nv2a_pb_trap_lock(void)
{
    InterlockedExchange(&s_swm_hooked, 1);
    while (!swm_try_lock())
        SwitchToThread();
}

void nv2a_pb_trap_unlock(void)
{
    InterlockedExchange(&s_swm_lock, 0);
}

/* The title's handler found the trap (called under the lock). */
void nv2a_pb_trap_taken(void)
{
    *nv_reg(NV_PGRAPH_NSOURCE) = 0;
    nv_clear(NV_PGRAPH_INTR, 1);
    nv_clear(NV_PMC_INTR_0, NV_PMC_PGRAPH);
    InterlockedExchange(&s_swm_done, 1);
    drv_wake_signal();
}

static void swm_post(uint32_t method, uint32_t param)
{
    *nv_reg(NV_PGRAPH_TRAPPED_ADDR) = method;          /* subchannel 0 */
    *nv_reg(NV_PGRAPH_TRAPPED_DATA) = param;
    *nv_reg(NV_PGRAPH_NSOURCE) = 1;
}

static void swm_level(void)
{
    nv_set(NV_PGRAPH_INTR, 1);
    nv_set(NV_PMC_INTR_0, NV_PMC_PGRAPH);
}

static void swm_log_wait(uint32_t param, uint64_t *last)
{
    uint64_t now = GetTickCount64();
    if (now - *last < 2000)
        return;
    *last = now;
    fprintf(stderr, "  [PB] NOP(%u) trap still pending after 2 s (PMC_INTR %08X EN %08X)\n",
            param, *nv_reg(NV_PMC_INTR_0), *nv_reg(NV_PMC_INTR_EN));
    fflush(stderr);
    /* The handler runs only once no guest thread holds DISPATCH_LEVEL: say which ones do (once a run). */
    {
        static volatile LONG dumped;
        if (InterlockedExchange(&dumped, 1) == 0)
            xbox_IrqlDumpHolders();
    }
}

/* With the project's hook: the handler reads TRAPPED_ADDR/DATA (and may
 * rewrite DATA), so they are in place before the interrupt; the lock keeps a
 * handler call from seeing a half-raised trap. The level is re-asserted while
 * waiting, as hardware keeps it, in case the ack thread cleared it. */
static void swm_with_hook(uint32_t param)
{
    uint64_t last = GetTickCount64();

    nv2a_pb_trap_lock();
    InterlockedExchange(&s_swm_done, 0);
    swm_post(0x0100, param);
    swm_level();
    nv2a_pb_trap_unlock();
    xbox_set_irq_line(NV_IRQ_GPU, 1);
    while (!InterlockedCompareExchange(&s_swm_done, 0, 0)) {
        if (swm_try_lock()) {
            if (!InterlockedCompareExchange(&s_swm_done, 0, 0))
                swm_level();
            nv2a_pb_trap_unlock();
        }
        swm_log_wait(param, &last);
        drv_wake_wait();
    }
    xbox_set_irq_line(NV_IRQ_GPU, 0);
    if (s_swm_count % 1024 == 0)
        fprintf(stderr, "  [PB] NOP trap handled, %u so far\n", s_swm_count);
}

/* Without it: D3D's handler writes PGRAPH_FIFO 0 on entry and 1 on exit; 2 is
 * our "not entered yet". Once entered, PMC bit 12 drops at once: D3D's DPC
 * re-runs its handler while the bit is up, and each run queued the same flip
 * again. */
static void swm_without_hook(uint32_t param)
{
    uint64_t last = GetTickCount64(), t0;
    int timed_out;

    swm_post(0x0100, param);
    *nv_reg(NV_PGRAPH_FIFO) = 2;
    swm_level();
    xbox_set_irq_line(NV_IRQ_GPU, 1);
    while (*nv_reg(NV_PGRAPH_FIFO) == 2) {
        swm_level();
        swm_log_wait(param, &last);
        SwitchToThread();
    }
    nv_clear(NV_PMC_INTR_0, NV_PMC_PGRAPH);
    xbox_set_irq_line(NV_IRQ_GPU, 0);
    t0 = now_ns();
    while (*nv_reg(NV_PGRAPH_FIFO) != 1 && now_ns() - t0 < 2000000u)
        ;
    timed_out = *nv_reg(NV_PGRAPH_FIFO) != 1;
    if (s_swm_count <= 8 || s_swm_count % 1024 == 0 || timed_out)
        fprintf(stderr, "  [PB] NOP(%u) trap %s, %u handled so far (PMC_INTR %08X EN %08X PGRAPH_INTR %08X"
                        " irql-raised %d)\n", param, timed_out ? "timed out" : "handled", s_swm_count,
                *nv_reg(NV_PMC_INTR_0), *nv_reg(NV_PMC_INTR_EN), *nv_reg(NV_PGRAPH_INTR),
                xbox_IrqlRaisedCount());
    nv_clear(NV_PGRAPH_INTR, 1);
    *nv_reg(NV_PGRAPH_NSOURCE) = 0;
    nv_clear(NV_PMC_INTR_0, NV_PMC_PGRAPH);
    *nv_reg(NV_PGRAPH_FIFO) = 1;
    xbox_set_irq_line(NV_IRQ_GPU, 0);
}

/* The clear pair reaches PGRAPH when a trap is raised, the last value of each
 * since the previous trap. XDK 5028's D3D reads it in its deferred handler
 * (InsertCallback: the routine and its argument): a changed value waits, at
 * most 500 ms, until D3D's GPU DPC is neither queued nor running, so the
 * previous trap's DPC still reads its own pair. Written at once, a later Z
 * clear (0xFFFFFF00) overwrote a callback before its DPC read it. */
static Nv2aClearLatch s_clear_latch;

/* RECOMP_PB_CLEAR_LATCH=0 (an A/B switch): the pair is never written to PGRAPH and nothing waits, as before the latch
 * (HP1 0.2.0 on main). A wait of 2 ms or more is logged (the first 200) with the CLOCK_MONOTONIC time the step log
 * uses, so a stutter in a recording can be matched to it. */
CACHED_SWITCH(sw_clear_latch, "RECOMP_PB_CLEAR_LATCH", 1)

static void clear_latch_flush(uint32_t param)
{
    volatile uint32_t *z = nv_reg(NV2A_PGRAPH_ZSTENCILCLEARVALUE), *c = nv_reg(NV2A_PGRAPH_COLORCLEARVALUE);
    static unsigned said, said_long;
    if (!s_clear_latch.set)
        return;
    if (!sw_clear_latch()) {
        s_clear_latch.set = 0;
        return;
    }
    if (nv2a_clear_latch_changes(&s_clear_latch, *z, *c)) {
        static uint64_t waits, polls, max_waited;
        uint64_t t0 = GetTickCount64(), waited;
        polls++;
        while (xbox_Nv2aDpcBusy() && GetTickCount64() - t0 < 500) {
            polls++;
            SwitchToThread();
        }
        waited = GetTickCount64() - t0;
        /* How often this waits and for how long at most: a long wait is a stutter (review 2026-12-20). Said at
         * each new maximum and every 4096 waits. */
        waits++;
        if (waited > max_waited || (waits & 4095) == 0) {
            if (waited > max_waited)
                max_waited = waited;
            fprintf(stderr, "  [PB] clear latch: %llu changes, %llu GPU-DPC polls, longest wait %llu ms\n",
                    (unsigned long long)waits, (unsigned long long)polls, (unsigned long long)max_waited);
        }
        if (waited >= 2 && said_long < 200) {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            said_long++;
            fprintf(stderr, "  [PB] NOP(%u): clear pair waited %llu ms for the GPU DPC at %.3f\n", param,
                    (unsigned long long)waited, (double)ts.tv_sec + ts.tv_nsec / 1e9);
        }
        if (said < 4 || waited >= 500) {
            said++;
            fprintf(stderr, "  [PB] NOP(%u): clear pair Z %08X colour %08X to PGRAPH (waited %llu ms for the GPU DPC)\n",
                    param, s_clear_latch.val[0], s_clear_latch.val[1], (unsigned long long)waited);
        }
    }
    nv2a_clear_latch_flush(&s_clear_latch, z, c);
}

static void swm_trap(uint32_t param)
{
    clear_latch_flush(param);
    xbox_Nv2aHoldInterrupts(1);
    s_swm_count++;
    if (InterlockedCompareExchange(&s_swm_hooked, 0, 0))
        swm_with_hook(param);
    else
        swm_without_hook(param);
    xbox_Nv2aHoldInterrupts(0);
}

/* Flips the title's vblank handler retired (D3D writes PGRAPH_INCREMENT on a
 * vblank, which cannot be seen from here). Any thread. */
void nv2a_pb_flip_retired(unsigned n)
{
    InterlockedExchange(&s_retire_hooked, 1);
    if (n > 0 && n < 0x10000u) {
        InterlockedExchangeAdd(&s_retire_pending, (LONG)n);
        drv_wake_signal();
    }
}

static void read_index_step(void)
{
    s_gpu.flip_read = s_gpu.flip_modulo ? (s_gpu.flip_read + 1) % s_gpu.flip_modulo
                                        : s_gpu.flip_read + 1;
}

/* Executor thread only. */
static void take_retired(void)
{
    LONG k = InterlockedExchange(&s_retire_pending, 0);
    while (k-- > 0)
        read_index_step();
}

/* FLIP_STALL: wait for a retired flip, so the title cannot render past vblank
 * and overwrite D3D's two-entry flip queue. After 250 ms without one the sync
 * is taken as lost and the read index moves on by one (with two buffers, one
 * ahead is one behind). */
static void stall_for_retire(void)
{
    static uint32_t lost;
    uint64_t t0;

    if (!InterlockedCompareExchange(&s_retire_hooked, 0, 0)) {
        s_gpu.flip_read = s_gpu.flip_write;
        return;
    }
    t0 = GetTickCount64();
    for (;;) {
        take_retired();
        if (s_gpu.flip_read != s_gpu.flip_write)
            return;
        if (GetTickCount64() - t0 >= 250) {
            if (lost++ < 8)
                fprintf(stderr, "  [PB] FLIP_STALL: no flip retired in 250 ms (read %u write %u), going on\n",
                        s_gpu.flip_read, s_gpu.flip_write);
            read_index_step();
            return;
        }
        drv_wake_wait();
    }
}

void nv2a_pb_exec_report(void);

/* The 2D objects (CopyRects). A copy whose source the back end rendered is the back end's (its pixels are not in
 * guest memory); any other copies guest bytes. */
static Nv2a2d s_2d;

static void blit_2d(Nv2aCopyRect *c)
{
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint64_t src_span, dst_span;
    c->src_va = dma_resolve(c->src_va);
    c->dst_va = dma_resolve(c->dst_va);
    if (sw_pb_2d())
        fprintf(stderr, "  [2D] copy %ux%u format 0x%X from 0x%08X (%u,%u) pitch %u to 0x%08X (%u,%u) pitch %u\n", c->w,
                c->h, c->format, c->src_va, c->sx, c->sy, c->src_pitch, c->dst_va, c->dx, c->dy, c->dst_pitch);
    if (s_backend && s_backend->copy_rect && s_backend->copy_rect(c))
        return;
    if (!c->src_pitch || !c->dst_pitch || c->w > 4096 || c->h > 4096)
        return;
    src_span = ((uint64_t)c->sy + c->h - 1) * c->src_pitch + ((uint64_t)c->sx + c->w) * c->bpp;
    dst_span = ((uint64_t)c->dy + c->h - 1) * c->dst_pitch + ((uint64_t)c->dx + c->w) * c->bpp;
    if (!guest_span_ok(c->src_va, c->src_va + src_span) || !guest_span_ok(c->dst_va, c->dst_va + dst_span))
        return;
    if (surface_hits_image(c->src_va, (uint32_t)src_span) ||
        surface_write_refused(c->dst_va, (uint32_t)dst_span, "copy into"))
        return;
    nv2a_2d_copy_bytes(mem + c->dst_va, mem + c->src_va, c);
}

/* State the first method finds: empty dirty-rectangle bounds and the
 * attributes' reset current values (generation 1: never 0 once set up). */
static void gpu_power_on(void)
{
    nv2a_2d_reset(&s_2d);
    s_gpu.min_x = s_gpu.min_y = 1e30f;
    s_gpu.max_x = s_gpu.max_y = -1e30f;
    memcpy(s_gpu.attr_const, k_current_value_reset, sizeof s_gpu.attr_const);
    s_gpu.attr_const_gen = 1;
}

/* A title's fast-forward (passes run but not shown): 1 = batches are not drawn and surfaces not cleared; every
 * other method (state, textures, semaphores, notifiers, flips, 2D copies) runs as always. Read per batch: the title
 * sets it only once the executor has caught up (xbox_nv2a_pb_idle), so no shown frame loses a draw. */
volatile int nv2a_pb_skip_draws;

void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param)
{
    static int inited;

    /* The register file is the 3D class's alone: other subchannels (2D
     * surfaces, blits) reuse the same offsets -- NV062's SET_OFFSET_SOURCE is
     * 0x0308, SET_CULL_FACE_ENABLE in 3D. */
    if (subch == 0)
        reg_store(method, param);
    if (sw_verbose() && subch == 0
        && (method == 0x17C4 || (method >= 0x0C00 && method <= 0x0C20))) {
        static int shown;
        if (shown++ < 20)
            fprintf(stderr, "  [GPU] light method 0x%04X = 0x%08X\n", method, param);
    }
    /* BACK_END_WRITE_SEMAPHORE_RELEASE, on any subchannel: everything before
     * it has run. The title named the semaphore word (SET_SEMAPHORE_OFFSET is
     * not added: titles leave odd values in it). */
    if (method == 0x1D70) {
        s_vmem_epoch++;
        uint32_t sem = __atomic_load_n(&s_sem_va, __ATOMIC_ACQUIRE);
        if (sem && xbox_GuestSpanMapped(sem, 4)) {   /* the word the title named, only where memory is mapped now */
            uint32_t v = param;   /* memcpy: the title may name a word that is not 4-byte aligned */
            memcpy((uint8_t *)xbox_GetMemoryOffset() + sem, &v, 4);
            return;
        }
    }
    if (subch == 0)
        nv2a_clear_latch_note(&s_clear_latch, method, param);   /* the methods still set the clear values */
    if (subch == 0 && method == 0x0100 && param) {
        s_vmem_epoch++;
        swm_trap(param);
        return;
    }
    /* The pattern object's SET_MONOCHROME_COLOR0 latches into PATT_COLOR0; XDK
     * D3D's fence writes (sequence & 0x1F) << 2 there and polls it. */
    if (subch != 0 && method == 0x0310) {
        *nv_reg(NV_PGRAPH_PATT_COLOR0) = param;
        return;
    }
    if (!inited) {
        inited = 1;
        gpu_power_on();
    }
    /* Bring-up: the first parameters each surface method carries. A wrong
     * pitch or clip is indistinguishable from a method never arriving unless
     * the values are visible. */
    if (sw_verbose()) {
        static int shown[8];
        int slot = -1;
        switch (method) {
        case NV097_SET_SURFACE_CLIP_HORIZONTAL: slot = 0; break;
        case NV097_SET_SURFACE_CLIP_VERTICAL:   slot = 1; break;
        case NV097_SET_SURFACE_FORMAT:          slot = 2; break;
        case NV097_SET_SURFACE_PITCH:           slot = 3; break;
        case NV097_SET_SURFACE_COLOR_OFFSET:    slot = 4; break;
        case NV097_SET_COLOR_CLEAR_VALUE:       slot = 5; break;
        case NV097_CLEAR_SURFACE:               slot = 6; break;
        default: break;
        }
        if (slot >= 0 && shown[slot]++ < 4)
            fprintf(stderr, "  [GPU] subch %u method 0x%04X param 0x%08X\n",
                    subch, method, param);
    }

    if (subch != 0) {                      /* 3D class lives on subchannel 0 */
        Nv2aCopyRect copy;
        int took = nv2a_2d_method(&s_2d, subch, method, param, &copy);
        if (sw_pb_2d()) {
            static int shown;
            if (shown++ < 4000)
                fprintf(stderr, "  [2D] subch %u method 0x%04X param 0x%08X\n", subch, method, param);
        }
        if (took == 2)
            blit_2d(&copy);
        else if (!took)
            note_unhandled(method, param);
        return;
    }
    switch (method) {
    case NV097_SET_SURFACE_CLIP_HORIZONTAL:
        s_gpu.clip_raw_h = param;
        surface_apply_clip();
        break;
    case NV097_SET_SURFACE_CLIP_VERTICAL:
        s_gpu.clip_raw_v = param;
        surface_apply_clip();
        break;
    case NV097_SET_SURFACE_FORMAT:
        s_gpu.format = param;
        surface_apply_clip();
        break;
    case NV097_SET_SURFACE_PITCH:
        s_gpu.pitch = param & 0xFFFF;      /* colour pitch; zeta is the top half */
        break;
    case NV097_SET_SURFACE_COLOR_OFFSET:
        s_gpu.color_offset = param;
        break;
    case NV097_SET_COLOR_CLEAR_VALUE:
        s_gpu.clear_color = param;
        break;
    case NV097_SET_BLEND_ENABLE:
        s_gpu.blend_enable = param;
        rs_capture(method, param);
        break;
    case NV097_SET_BLEND_FUNC_SFACTOR:
        s_gpu.blend_sfactor = param;
        rs_capture(method, param);
        break;
    case NV097_SET_BLEND_FUNC_DFACTOR:
        s_gpu.blend_dfactor = param;
        rs_capture(method, param);
        break;
    case NV097_CLEAR_SURFACE:
        if (!nv2a_pb_skip_draws)
            clear_surface(param);
        break;

    case NV097_SET_BEGIN_END:
        if (param) {
            s_gpu.prim = param;
            s_gpu.idx_count = 0;
            s_gpu.inline_count = 0;
            s_gpu.imm_count = 0;
        } else {
            /* Three ways a batch can have arrived, and only one is in use at
             * a time: vertices completed by SET_VERTEX4F, a payload written
             * with INLINE_ARRAY, or indices into the title's own arrays. */
            if (nv2a_pb_skip_draws)
                ;
            else if (s_gpu.imm_count)
                draw_immediate();
            else if (s_gpu.inline_count)
                draw_inline_array();
            else
                draw_primitive();
            s_gpu.prim = 0;
            s_gpu.inline_count = 0;
            s_gpu.imm_count = 0;
        }
        break;

    case NV097_INLINE_ARRAY:
        /* Vertex data, not a pointer to it. Buffered rather than decoded here
         * because the format is only fully known at END. */
        if (s_gpu.prim && s_gpu.inline_count < NV_MAX_INLINE)
            s_gpu.inline_buf[s_gpu.inline_count++] = param;
        break;

    case NV097_DRAW_ARRAYS: {
        /* The method this title actually draws with, and the reason the
         * executor reported zero draws while geometry was being submitted the
         * whole time: BEGIN_END arrived, END arrived, and in between came a
         * run description rather than the index list the draw path wanted, so
         * every batch ended with idx_count == 0 and was dropped in silence.
         *
         * Expanded into indices because that is what the rasteriser consumes,
         * and an implicit run is just the indices start..start+count-1. */
        uint32_t start = param & 0x00FFFFFFu;
        uint32_t count = ((param >> 24) & 0xFFu) + 1u;
        uint32_t i;

        if (!s_gpu.prim)
            break;
        for (i = 0; i < count && s_gpu.idx_count < NV_MAX_INDICES; i++)
            s_gpu.idx[s_gpu.idx_count++] = start + i;
        break;
    }

    case NV097_ARRAY_ELEMENT16:
        /* Two 16-bit indices per parameter word. */
        if (s_gpu.prim && s_gpu.idx_count + 2 <= NV_MAX_INDICES) {
            s_gpu.idx[s_gpu.idx_count++] = (uint16_t)(param & 0xFFFF);
            s_gpu.idx[s_gpu.idx_count++] = (uint16_t)(param >> 16);
        }
        break;
    case 0x1808:                            /* ARRAY_ELEMENT32: one index */
        if (s_gpu.prim && s_gpu.idx_count < NV_MAX_INDICES)
            s_gpu.idx[s_gpu.idx_count++] = param;
        break;
    case NV097_SET_TEXTURE_OFFSET:
        /* A texture offset is a DMA-object offset, exactly like a surface or a
         * vertex array offset -- physical, and reachable only through the
         * contiguous window when it names contiguous memory. */
        s_gpu.tex.offset = dma_resolve(param);
        record_tex_reg(method, param);
        break;

    case NV097_SET_FLIP_READ:
        s_gpu.flip_read = param;
        InterlockedExchange(&s_retire_pending, 0);
        return;

    case NV097_SET_FLIP_WRITE:
        s_gpu.flip_write = param;
        return;

    case NV097_SET_FLIP_MODULO:
        s_gpu.flip_modulo = param;
        return;

    case NV097_FLIP_INCREMENT_WRITE:
        s_gpu.flip_write = s_gpu.flip_modulo
                         ? (s_gpu.flip_write + 1) % s_gpu.flip_modulo
                         : s_gpu.flip_write + 1;
        s_gpu.flips++;
        /* Now and then, so a killed run still leaves a report. */
        if (sw_verbose() && s_gpu.flips % 600 == 0)
            nv2a_pb_exec_report();
        return;

    case NV097_FLIP_STALL:
        stall_for_retire();
        /* And this is a completed swap, which is what a title's own swap
         * counter counts -- see xbox_Nv2aFrameCounterFlip. */
        xbox_Nv2aFrameCounterFlip();
        /* Hand the window a copy of the frame just finished: the surface the
         * last batch drew into. By the flip the colour offset has already
         * moved on to the next buffer. */
        if (s_gpu.drawn_offset || s_gpu.color_offset) {
            uint32_t done = s_gpu.drawn_offset ? s_gpu.drawn_offset : s_gpu.color_offset;
            uint32_t pitch = s_gpu.drawn_offset && s_gpu.drawn_pitch ? s_gpu.drawn_pitch : s_gpu.pitch;
            if (s_gpu.drawn_offset)
                s_gpu.flip_shown = 1;
            if (pitch) {
                xbox_FramebufferWindowSet(dma_resolve(done), pitch);
                xbox_FramebufferWindowPresent(dma_resolve(done), pitch);
            }
        }
        if (s_backend && s_backend->flip)
            s_backend->flip();
        offscr_report();
        if (sw_verbose()) {
            static unsigned n;
            if (n++ < 8) {
                fprintf(stderr, "  [GPU] flip %u: read=%u write=%u\n",
                        s_gpu.flips, s_gpu.flip_read, s_gpu.flip_write);
                fflush(stderr);
            }
        }
        return;

    case NV097_SET_TEXTURE_FORMAT:
        s_gpu.tex.color = (param >> 8) & 0xFF;
        /* A swizzled texture carries its own dimensions here, as log2 in
         * BASE_SIZE_U/V (nv2a_regs.h: 0x00F00000 / 0x0F000000). It has to:
         * SET_TEXTURE_IMAGE_RECT describes a linear image, and a title that
         * only uses swizzled textures never sends one -- this title sends it
         * once and sets a format 3,176 times. Without this the width and
         * height stayed zero and nothing was ever sampled. */
        if (tex_size_from_format((param >> 8) & 0xFF)) {
            s_gpu.tex.width  = 1u << ((param >> 20) & 0xF);
            s_gpu.tex.height = 1u << ((param >> 24) & 0xF);
        }
        record_tex_reg(method, param);
        break;

    case NV097_SET_TEXTURE_ADDRESS:
        /* Four bits per axis. 1 is wrap, 3 is clamp-to-edge; the rest (mirror,
         * border) fall back to clamp, which is wrong at an edge rather than
         * wrong everywhere. */
        s_gpu.tex.addr_u =  param        & 0xF;
        s_gpu.tex.addr_v = (param >>  8) & 0xF;
        record_tex_reg(method, param);
        break;

    case NV097_SET_TEXTURE_CONTROL1:
        /* Pitch lives in the top half. Only meaningful for a linear format; a
         * swizzled texture has no pitch because it has no rows. */
        s_gpu.tex.pitch = param >> 16;
        record_tex_reg(method, param);
        break;

    case NV097_SET_TEXTURE_IMAGE_RECT:
        s_gpu.tex.width  = param >> 16;
        s_gpu.tex.height = param & 0xFFFF;
        record_tex_reg(method, param);
        break;

    default:
        if (rs_capture(method, param))
            break;
        if (method >= 0x0680 && method <= 0x06BC) {        /* SET_COMPOSITE_MATRIX */
            memcpy(&s_gpu.composite[(method - 0x0680) / 4], &param, 4);
            s_gpu.composite_set = 1;
            break;
        }
        if (method >= 0x0A20 && method <= 0x0A2C)          /* SET_VIEWPORT_OFFSET: fixed function reads it too */
            memcpy(&s_gpu.vp_offset[(method - 0x0A20) / 4], &param, 4);
        if (xfp_viewport_method(method, param))
            break;
        if (method == NV097_SET_TRANSFORM_EXEC_MODE) {
            s_gpu.tmode = param;
            break;
        }
        if (xfp_method(method, param))
            break;
        if (method >= NV_TEX_FIRST && method <= NV_TEX_LAST)
            record_tex_reg(method, param);
        if (method >= NV097_SET_VERTEX_DATA_ARRAY_OFFSET
                && method < NV097_SET_VERTEX_DATA_ARRAY_OFFSET + NV_VERTEX_ATTRS * 4) {
            /* Resolved here, once, so every consumer -- the rasteriser's
             * attribute reads and the diagnostics alike -- sees the same
             * address. A vertex array offset is a DMA-object offset exactly
             * like a surface offset: physical, and addressable only through
             * the window when it names contiguous memory. */
            s_gpu.attr[(method - NV097_SET_VERTEX_DATA_ARRAY_OFFSET) / 4].offset =
                dma_resolve(param);
        } else if (method >= NV097_SET_VERTEX_DATA_ARRAY_FORMAT
                && method < NV097_SET_VERTEX_DATA_ARRAY_FORMAT + NV_VERTEX_ATTRS * 4) {
            VertexAttr *a = &s_gpu.attr[(method - NV097_SET_VERTEX_DATA_ARRAY_FORMAT) / 4];
            a->type   =  param        & 0x0F;
            a->size   = (param >> 4)  & 0x0F;
            if (a->size == 7)                   /* SIZE_3W */
                a->size = 3;
            a->stride = (param >> 8)  & 0xFF;
        } else if (!imm_vertex_method(method, param)) {
            note_unhandled(method, param);
        }
        break;
    }
}

/* A whole method run (one header, `count` words) at once, for the two runs
 * that dominate a frame: index lists (ARRAY_ELEMENT16, non-incrementing) and
 * constant uploads (incrementing SET_TRANSFORM_CONSTANT). The effect equals
 * calling nv2a_pb_exec_method per word. Returns the words taken, 0 for "not
 * taken: go word by word". */
uint32_t nv2a_pb_exec_run(uint32_t subch, uint32_t method, int noninc,
                          const uint32_t *words, uint32_t count)
{
    uint32_t i;

    if (subch != 0 || !count || sw_verbose())
        return 0;
    if (method == NV097_ARRAY_ELEMENT16 && (noninc || count == 1)) {
        uint32_t w = NV097_ARRAY_ELEMENT16 / 4;
        for (i = 0; i < count; i++) {
            uint32_t v = words[i];
            if (s_reg[w] != v) {
                s_reg[w] = v;
                nv2a_pb_reg_dirty()[w >> 4] = 1;
            }
            if (s_gpu.prim && s_gpu.idx_count + 2 <= NV_MAX_INDICES) {
                s_gpu.idx[s_gpu.idx_count++] = v & 0xFFFFu;
                s_gpu.idx[s_gpu.idx_count++] = v >> 16;
            }
        }
        return count;
    }
    if (!noninc && method >= NV097_SET_TRANSFORM_CONSTANT
        && method + 4 * (count - 1) <= NV097_SET_TRANSFORM_CONSTANT + 0x7C) {
        for (i = 0; i < count; i++) {
            reg_store(method + 4 * i, words[i]);
            xfp_const_word(method + 4 * i, words[i]);
        }
        s_xfp.cgen = gen_next(s_xfp.cgen);
        s_xfp.stamp++;
        return count;
    }
    return 0;
}

/* Find where the title actually wrote its quad.
 *
 * The GPU is pointed at a buffer that stays zero, which says the data went
 * somewhere else -- and the only way to find somewhere else is to look for the
 * data. A screen-space quad for a 640x480 target contains 640.0f and 480.0f as
 * floats, which is a distinctive enough pair to search guest RAM for. Whatever
 * address that turns up is where the title's writes are landing, and the
 * difference from the programmed offset is the bug. */
static void find_quad_vertices(void)
{
    const uint32_t W = 0x44200000u;   /* 640.0f */
    const uint32_t H = 0x43F00000u;   /* 480.0f */
    const uint32_t *ram = (const uint32_t *)xbox_GetMemoryOffset();
    uint32_t i, hits = 0;

    fprintf(stderr, "[GPU] searching guest RAM for 640.0f/480.0f pairs...\n");
    for (i = 0x1000 / 4; i < (0x04000000u / 4) - 8 && hits < 12; i++) {
        if (ram[i] != W && ram[i] != H)
            continue;
        /* Both values within a few words of each other: a lone 640.0f is
         * common, the pair much less so. */
        {
            int has_w = 0, has_h = 0;
            uint32_t k;
            for (k = 0; k < 8; k++) {
                if (ram[i + k] == W) has_w = 1;
                if (ram[i + k] == H) has_h = 1;
            }
            if (!has_w || !has_h)
                continue;
        }
        hits++;
        fprintf(stderr, "  [GPU]   0x%08X:", i * 4);
        {
            uint32_t k;
            for (k = 0; k < 8; k++)
                fprintf(stderr, " %08X", ram[i + k]);
        }
        fprintf(stderr, "\n");
        i += 8;
    }
    if (!hits)
        fprintf(stderr, "  [GPU]   none found -- the quad is not in RAM in"
                        " that form\n");
    fflush(stderr);
}

/* Locate NaN-filled transform matrices in guest RAM.
 *
 * A matrix arriving as NaN says the maths went wrong somewhere upstream, and
 * the only way to find where is to find the matrix and watch who writes it.
 * Three consecutive real-indefinite values is a distinctive enough signature:
 * ordinary data does not contain runs of 0xFFC00000. */
static void find_nan_matrices(void)
{
    const uint32_t NAN_NEG = 0xFFC00000u;
    const uint32_t *ram = (const uint32_t *)xbox_GetMemoryOffset();
    uint32_t i, hits = 0;

    fprintf(stderr, "[GPU] searching guest RAM for NaN matrices...\n");
    for (i = 0x1000 / 4; i < (0x04000000u / 4) - 20 && hits < 10; i++) {
        if (ram[i] != NAN_NEG || ram[i + 1] != NAN_NEG || ram[i + 2] != NAN_NEG)
            continue;
        hits++;
        fprintf(stderr, "  [GPU]   0x%08X:", i * 4);
        {
            uint32_t k;
            for (k = 0; k < 16; k++)
                fprintf(stderr, " %08X", ram[i + k]);
        }
        fprintf(stderr, "\n");
        i += 16;
    }
    if (!hits)
        fprintf(stderr, "  [GPU]   none in RAM -- the NaNs are computed into"
                        " registers, not stored\n");
    fflush(stderr);
}

/* Print guest dwords named by RECOMP_PEEK, as hex and as float.
 *
 * Chasing a value backwards means reading it, and a value that is only wrong
 * for one frame in a thousand cannot be caught by stopping. Both
 * interpretations are printed because the question is usually "is this a
 * pointer or a number", and guessing wrong costs a run. */
static void peek_addresses(void)
{
    const char *spec = getenv("RECOMP_PEEK");
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    char buf[256];
    char *tok, *ctx = NULL;

    if (!spec)
        return;
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        uint32_t va = (uint32_t)strtoul(tok, NULL, 0);
        uint32_t v;
        float f;
        if (va < 0x1000u || va >= 0x04000000u)
            continue;
        v = *(const uint32_t *)(mem + va);
        memcpy(&f, &v, 4);
        fprintf(stderr, "  [PEEK] 0x%08X = %08X  (%g)\n", va, v, f);
    }
    fflush(stderr);
}

/* Walk a pointer chain and print every step.
 *
 * RECOMP_PEEK_CHAIN="0x1315A8,8,0x10,0" starts at that address, and for each
 * offset dereferences the current pointer and adds it. Following a chain by
 * hand costs one run per level; this costs one run for the whole chain, and
 * prints where it goes wrong when a level is null.
 */
static void peek_chain(void)
{
    const char *spec = getenv("RECOMP_PEEK_CHAIN");
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    char buf[256], *tok, *ctx = NULL;
    uint32_t cur = 0;
    int step = 0;

    if (!spec)
        return;
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;

    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        uint32_t off = (uint32_t)strtoul(tok, NULL, 0);
        if (step == 0) {
            cur = off;
            fprintf(stderr, "  [CHAIN] start 0x%08X\n", cur);
        } else {
            if (cur < 0x1000u || cur + 4 >= 0x04000000u) {
                fprintf(stderr, "  [CHAIN] step %d: 0x%08X is not a guest"
                                " pointer -- chain ends\n", step, cur);
                return;
            }
            cur = *(const uint32_t *)(mem + cur) + off;
            fprintf(stderr, "  [CHAIN] step %d: deref +0x%X -> 0x%08X\n",
                    step, off, cur);
        }
        step++;
    }
    if (cur >= 0x1000u && cur + 4 < 0x04000000u)
        fprintf(stderr, "  [CHAIN] final value at 0x%08X = 0x%08X\n",
                cur, *(const uint32_t *)(mem + cur));
    fflush(stderr);
}

void nv2a_pb_exec_report(void)
{
    if (xbox_log_quiet())
        return;
    peek_addresses();
    peek_chain();
    if (getenv("RECOMP_FIND_NAN")) {
        /* Every report, not once: the matrix is fine early on and only turns
         * to NaN later, so a single scan at startup finds nothing and says
         * nothing. */
        find_nan_matrices();
    }
    if (getenv("RECOMP_FIND_QUAD")) {
        static int done;
        if (!done) { done = 1; find_quad_vertices(); }
    }
    int i, j;

    fprintf(stderr, "[GPU] surface 0x%08X pitch %u clip %ux%u+%u+%u"
                    " clears %u | %u unhandled methods (%d distinct)\n",
            s_gpu.color_offset, s_gpu.pitch, s_gpu.clip_w, s_gpu.clip_h,
            s_gpu.clip_x, s_gpu.clip_y, s_gpu.clears,
            s_gpu.unhandled_total, s_unhandled_count);
    fprintf(stderr, "[GPU] draws %u (%u with coordinates), %u indices;"
                    " x %.1f..%.1f  y %.1f..%.1f\n",
            s_gpu.draws, s_gpu.nonzero_draws, s_gpu.verts,
            s_gpu.min_x, s_gpu.max_x, s_gpu.min_y, s_gpu.max_y);
    /* One picture per report rather than per clear: a title clears hundreds of
     * times a second and nobody wants that many files. */
    dump_surface_bmp();

    /* Drawn and skipped separately: "nothing appeared" and "every batch needed
     * a vertex program we do not run" look identical on screen, and only one
     * of them means the rasteriser is broken. */
    fprintf(stderr, "[GPU] brightest pixel written 0x%08X\n", s_gpu.pixel_max);
    fprintf(stderr, "[GPU] %llu pixels written; draw surface 0x%08X"
                    " -> 0x%08X, clear surface 0x%08X -> 0x%08X\n",
            (unsigned long long)s_gpu.pixels, s_gpu.drawn_offset,
            dma_resolve(s_gpu.drawn_offset), s_gpu.color_offset,
            dma_resolve(s_gpu.color_offset));
    fprintf(stderr, "[GPU] rasterised %u triangles; %u batches skipped as not"
                    " screen-space, %u triangles fully off-surface; %u batches via the"
                    " fixed-function transform\n",
            s_gpu.tris_drawn, s_gpu.batches_untransformed,
            s_gpu.tris_skipped_offscreen, s_gpu.batches_ffp);

    /* And of the batches that did rasterise, how many sampled anything. A menu
     * that draws its background from one texture and its text from another
     * shows both as flat colour if either half is missing, so the split is
     * what says which half. */
    fprintf(stderr, "[GPU] batches: %u textured, %u with no texcoords,"
                    " %u with texcoords but no usable stage\n",
            s_gpu.batches_textured, s_gpu.batches_no_uv, s_gpu.batches_no_tex);
    for (i = 0; i < s_tex_use_count; i++)
        fprintf(stderr, "  [TEXUSE] 0x%08X %ux%u fmt 0x%02X%s: %u batches\n",
                s_tex_use[i].offset, s_tex_use[i].width, s_tex_use[i].height,
                s_tex_use[i].color,
                d3d8_format_dxt_block_bytes(s_tex_use[i].color) ? " dxt"
                    : d3d8_format_is_swizzled(s_tex_use[i].color) ? " swz" : " lin",
                s_tex_use[i].batches);

    if (getenv("RECOMP_TEX_STATE")) {
        uint32_t k;
        for (k = 0; k < sizeof s_tex_set / sizeof s_tex_set[0]; k++)
            if (s_tex_set[k])
                fprintf(stderr, "  [TEX] 0x%04X = 0x%08X\n",
                        (unsigned)(NV_TEX_FIRST + k * 4), s_tex_reg[k]);
    }

    /* Top ten by frequency: selection sort over a small table, once every few
     * seconds, is not worth a better algorithm.
     *
     * RECOMP_PB_UNHANDLED_ALL lists every one instead. Ten is the right
     * default -- the tail is a long list of state registers nobody needs to
     * read -- but when a title stops and the question is which method it
     * stopped on, the answer is as likely to be the one seen twice as the
     * one seen a thousand times, and ten hides it. It lists them in the
     * reports where a method was new since the last full list (and in the
     * first), the top ten in the others: a long recorded run keeps the whole
     * list without a few hundred lines every report. */
    {
        static int listed = -1;
        int all = getenv("RECOMP_PB_UNHANDLED_ALL") && s_unhandled_count != listed;
        int shown = all ? s_unhandled_count : 10;
        if (all) {
            listed = s_unhandled_count;
            fprintf(stderr, "[GPU] all %d unhandled methods (RECOMP_PB_UNHANDLED_ALL):\n", s_unhandled_count);
        }
    for (i = 0; i < shown && i < s_unhandled_count; i++) {
        int best = i;
        for (j = i + 1; j < s_unhandled_count; j++)
            if (s_unhandled[j].count > s_unhandled[best].count)
                best = j;
        if (best != i) {
            PbUnhandled t = s_unhandled[i];
            s_unhandled[i] = s_unhandled[best];
            s_unhandled[best] = t;
        }
        {
            /* The value as well as the count. A method nobody decoded is
             * a guess until you see what it carried: screen coordinates,
             * a 0..1 texcoord and a packed colour are told apart at a
             * glance, and that is what says which vertex encoding a title
             * is using. */
            union { uint32_t u; float f; } v;
            v.u = s_unhandled[i].last_param;
            fprintf(stderr, "  [GPU]   0x%04X x%-8u last=0x%08X (%.4f)\n",
                    s_unhandled[i].method, s_unhandled[i].count,
                    v.u, v.f);
        }
    }
    }
    for (i = 0; i < s_unhandled_count; i++)       /* the sort moved them */
        s_unhandled_slot[(s_unhandled[i].method & 0x1FFC) / 4] = (uint16_t)(i + 1);
    fflush(stderr);
}
