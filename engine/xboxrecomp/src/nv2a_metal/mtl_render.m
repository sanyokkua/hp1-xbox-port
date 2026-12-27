/*
 * mtl_render.m -- the Metal back end of the NV2A pushbuffer executor (see mtl_renderer.h).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * Written from a behaviour description of the NV2A state the executor hands over (register
 * file, raw batches, clears, flips), the public NV097 method layout and Apple's Metal
 * documentation. Shaders come from mtl_translate.c, programs and pipelines from
 * mtl_pipes.m, picture effects and pacing from nv2a_post.m.
 *
 * Threading: every entry point (clear, draw_raw, flip) runs on the executor's thread, one
 * at a time; everything here runs there too, except Metal's completion and presented
 * handlers (counters under a lock or atomics) and the spare-buffer allocator queue.
 *
 * Frames: three in flight. A frame has a staging arena in shared memory (vertices,
 * indices, constants, texture bytes) and one command buffer for its draws. Texture uploads
 * and the first clear of new render targets always go into a second command buffer, the
 * upload buffer, committed just before the frame's: they never end a render pass of the
 * frame. Uploads happen at a texture's first use in a frame, so running them all before the
 * frame's draws gives the same picture.
 *
 * Section map: settings, frame slots and staging, encoders, render targets, cube maps
 * built from targets, texture cache, sampler and depth-stencil states, draw (stages,
 * vertices, instancing), clear, setup, flip (dumps, present), registration.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "../kernel/nv2a_backend.h"
#include "../kernel/pvideo.h"
#include "mtl_pipes.h"
#include "mtl_renderer.h"
#include "mtl_translate.h"
#include "mtl_pace.h"
#include "mtl_repeat.h"
#include "mtl_shot.h"
#include "mtl_util.h"
#include "nv2a_frametime.h"
#include "nv2a_post.h"

#define SAY(...) fprintf(stderr, "  [MTL] " __VA_ARGS__)

/* ---- executor and kernel exports ---- */
extern uint8_t *nv2a_pb_reg_dirty(void);
extern ptrdiff_t xbox_GetMemoryOffset(void);
extern long long xbox_vblank_period_us(void);
extern long long xbox_vblank_next_us(void);
extern void xbox_vblank_report(double secs, char *buf, size_t cap);

/* ---- option globals (the game's Options rows and the overlay write them) ---- */
__attribute__((weak)) volatile int nv2a_vk_scale_pct = 0;
__attribute__((weak)) volatile int nv2a_vk_cube_maps = 1;
__attribute__((weak)) volatile int nv2a_vk_fxaa = 1;
__attribute__((weak)) volatile int nv2a_vk_aniso = 16;
__attribute__((weak)) volatile int nv2a_vk_square = 1;
/* For title hooks: the visible fraction of the picture width (crop), and a counter of movie
 * draws the hooks bump. Nothing in NFSU (the first port on this renderer) reads the first or writes the second. */
volatile int nv2a_mtl_fps_overlay;
void (*nv2a_mtl_overlay_hook)(void *command_buffer, void *texture);
void (*nv2a_mtl_overlay_warm)(void *command_queue, unsigned long pixel_format);

__attribute__((weak)) void *nv2a_mtl_host_layer(void) { return NULL; }
__attribute__((weak)) void nv2a_mtl_host_gate(void) {}

void nv2a_mtl_post_reload(void) { nv2a_post_reload(); }
void nv2a_mtl_set_scene_votes(unsigned cold, unsigned warm) { nv2a_post_set_scene_votes(cold, warm); }

/* ======================================================================
 * Settings (all read once, at start)
 * ====================================================================== */

static struct {
    int log_creates, trace_budget;
    int overlay_shot, shot_presented, invariant, want_bc, log_tex_changes, cube_maps, stencil_op_zero;
    int depth_clamp_pixel, clip_cull, poly_offset, slope_by_scale, atest_round, fog, wdepth, no_alpha_one, no_discard, plain_pixel;
    int draw_stats, fps_log, fps_cap, surf_log, early_cubes, mip_chains, keep_title_filter;
    int probe, instancing;                 /* instancing: 0 off, 1 on, 2 every other frame */
    int bump_log;                          /* RECOMP_MTL_BUMP_LOG=1: state of draws with bump / dot stages */
    int repeat_layer;                      /* RECOMP_REPEAT_LAYER=0: the repeated-layer fix off */
    unsigned movie43_hold;                 /* RECOMP_MOVIE43_HOLD: presents at 4:3 after a movie frame (10) */
    double compile_wait_ms;
    long pass_trace_from;
    size_t tex_budget;
    char dump_stem[512];
    int dump_period;
    double dump_at_secs;
    int dump_at_count;
    char dump_targets[512];
    char record_file[1024];
} Opt;

static int env_flag(const char *name, int dflt)
{
    const char *e = getenv(name);
    return e && *e ? e[0] != '0' : dflt;
}

static long env_num(const char *name, long dflt)
{
    const char *e = getenv(name);
    return e && *e ? strtol(e, NULL, 10) : dflt;
}

static void make_dirs(const char *path)
{
    char p[1024];
    snprintf(p, sizeof p, "%s", path);
    for (char *c = p + 1; *c; c++)
        if (*c == '/') {
            *c = 0;
            mkdir(p, 0755);
            *c = '/';
        }
    mkdir(p, 0755);
}

static void load_options(void)
{
    const char *e;
    Opt.log_creates = getenv("RECOMP_GL_TRACE") != NULL;
    Opt.trace_budget = (int)env_num("RECOMP_MTL_TRACE", 0);
    /* the overlay's shot needs a drawable that is not framebufferOnly (the host sets this for <PREFIX>_OVERLAY_SHOT) */
    Opt.overlay_shot = getenv("RECOMP_OVERLAY_SHOT") != NULL;
    /* RECOMP_SHOT_PRESENTED=1: the title side's shots (nv2a_mtl_shot) are of the presented picture, after the post
     * passes (FXAA, gamma, effects) and before the settings menu, instead of the game's render target */
    Opt.shot_presented = env_flag("RECOMP_SHOT_PRESENTED", 0);
    Opt.invariant = env_flag("RECOMP_MTL_INVARIANT", 1);
    Opt.want_bc = env_flag("RECOMP_GL_DXT", 1);
    Opt.tex_budget = (size_t)env_num("RECOMP_GL_TEX_MB", 256) << 20;
    Opt.log_tex_changes = env_num("RECOMP_TEX_CHANGES", 0) > 0;
    Opt.cube_maps = env_flag("RECOMP_VK_CUBE", 1);
    Opt.stencil_op_zero = env_flag("RECOMP_MTL_STENCIL_ZERO", 1);
    Opt.depth_clamp_pixel = env_flag("RECOMP_MTL_ZCLAMP_PIXEL", 1);
    Opt.clip_cull = env_flag("RECOMP_MTL_ZCULL", 1);
    Opt.no_discard = env_flag("RECOMP_MTL_NO_DISCARD", 1);   /* draws that drop no pixel: a shader without discard */
    Opt.plain_pixel = env_flag("RECOMP_MTL_PLAIN_PIXEL", 0); /* developer: one pixel text, every test at run time */
    Opt.poly_offset = env_flag("RECOMP_MTL_ZBIAS", 1);
    Opt.wdepth = env_flag("RECOMP_MTL_WDEPTH", 1);        /* the W-buffer: depth w / zmax (0: z / w) */
    Opt.no_alpha_one = env_flag("RECOMP_MTL_XALPHA", 1);   /* targets read through a no-alpha format: alpha 1 */
    Opt.fog = env_flag("RECOMP_MTL_FOG", 1);              /* the NV2A fog unit (0: the raw coordinate) */
    Opt.slope_by_scale = env_flag("RECOMP_MTL_ZSLOPE", 1);
    Opt.atest_round = env_flag("RECOMP_ATEST_ROUND", 1);
    Opt.draw_stats = env_flag("RECOMP_DRAW_STATS", 0);
    Opt.pass_trace_from = env_num("RECOMP_PASS_TRACE", -1);
    Opt.fps_log = env_flag("RECOMP_FPS_LOG", 0);
    Opt.fps_cap = (int)env_num("RECOMP_FPS_LIMIT", 0);
    if (Opt.fps_cap < 1 || Opt.fps_cap > 1000)
        Opt.fps_cap = 0;
    Opt.surf_log = (e = getenv("RECOMP_SURF_LOG")) && e[0] == '1';
    Opt.early_cubes = env_flag("RECOMP_MTL_CUBE_EARLY", 1);
    Opt.mip_chains = env_flag("RECOMP_VK_MIPS", 1);
    Opt.keep_title_filter = env_flag("RECOMP_TITLE_NOMIP", 1);
    Opt.probe = env_flag("RECOMP_MTL_PROBE", 0);
    Opt.bump_log = env_flag("RECOMP_MTL_BUMP_LOG", 0);
    Opt.repeat_layer = env_flag("RECOMP_REPEAT_LAYER", 1);
    {
        long hold = env_num("RECOMP_MOVIE43_HOLD", 10);   /* presents at 4:3 after a movie frame; 0: never */
        Opt.movie43_hold = hold >= 0 && hold <= 100000 ? (unsigned)hold : 10;
    }
    Opt.instancing = (int)env_num("RECOMP_VK_INSTANCE", 1);
    /* RECOMP_MTL_COMPILE_WAIT=<ms>: the per-frame budget for draws waiting on their shaders
     * (default 200, reset at the flip); 0 = skip a draw while its shader compiles */
    Opt.compile_wait_ms = (double)env_num("RECOMP_MTL_COMPILE_WAIT", 200);
    if (Opt.compile_wait_ms < 0)
        Opt.compile_wait_ms = 0;
    if ((e = getenv("RECOMP_GL_DUMP")) && *e) {
        const char *comma = strchr(e, ',');
        size_t n = comma ? (size_t)(comma - e) : strlen(e);
        snprintf(Opt.dump_stem, sizeof Opt.dump_stem, "%.*s", (int)n, e);
        Opt.dump_period = comma ? atoi(comma + 1) : 60;
        if (Opt.dump_period <= 0)
            Opt.dump_period = 60;
    }
    if ((e = getenv("RECOMP_GL_DUMP_AT")) && *e) {
        const char *comma = strchr(e, ',');
        Opt.dump_at_secs = strtod(e, NULL);
        Opt.dump_at_count = comma ? atoi(comma + 1) : 8;
    }
    if ((e = getenv("RECOMP_GL_DUMP_SURF")))
        snprintf(Opt.dump_targets, sizeof Opt.dump_targets, "%s", e);
    e = getenv("RECOMP_PROG_CACHE");
    if (e && !strcmp(e, "0")) {
        Opt.record_file[0] = 0;
    } else if (e && *e) {
        snprintf(Opt.record_file, sizeof Opt.record_file, "%s", e);
    } else {
        const char *xdg = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
        char dir[900];
        if (xdg && *xdg)
            snprintf(dir, sizeof dir, "%s", xdg);
        else
            snprintf(dir, sizeof dir, "%s/Library/Caches/xboxrecomp", home ? home : "/tmp");
        make_dirs(dir);
        snprintf(Opt.record_file, sizeof Opt.record_file, "%s/metal-shaders.bin", dir);
    }
}

/* ======================================================================
 * Frame slots and the staging arena
 * ====================================================================== */

#define FRAMES 3
#define ARENA_BYTES (32u << 20)         /* per frame; spill-over continues in a spare */
#define SPARE_BYTES (72u << 20)         /* covers a 4096 x 4096 BGRA texture */
#define SPARES_KEPT 3

typedef struct {
    id<MTLBuffer> home;                 /* the frame's own arena */
    id<MTLBuffer> cur;                  /* where allocation continues */
    uint8_t *cpu;
    size_t used, size;
    id<MTLBuffer> borrowed[8];          /* spares in use by this frame */
    int nborrowed;
    pthread_mutex_t lock;
    int busy_buffers, sealed;           /* committed command buffers not done; frame committed */
} FrameSlot;

static struct {
    pthread_mutex_t lock;
    id<MTLBuffer> list[8];
    int count, refills;                 /* ready spares; allocations queued */
    dispatch_queue_t maker;
} Spares = { .lock = PTHREAD_MUTEX_INITIALIZER };

static struct {
    int state;                          /* 0 not started, 1 ready, -1 off */
    int headless;
    id<MTLDevice> dev;
    id<MTLCommandQueue> queue;
    CAMetalLayer *layer;
    MTLCompileOptions *copts;
    uint32_t max_dim;
    int bc_textures;
    double scale;
    dispatch_semaphore_t free_slots;
    FrameSlot slot[FRAMES];
    int cur;
    id<MTLCommandBuffer> cb, upload;
    id<MTLBlitCommandEncoder> blit, upload_blit_enc;
    uint32_t cb_serial;                 /* bumps with every frame command buffer */
    uint32_t frame;
    int drawn;
    int shown_target;                   /* render target index presented at the flip, -1 none */
    const uint32_t *recent_regs;
    long committed, completed;          /* atomics */
    /* fixed pipelines and states */
    id<MTLRenderPipelineState> copy_pso, fill_pso[2][2];   /* [colour writes][depth attachment] */
    id<MTLDepthStencilState> fill_ds[2][2];                 /* [depth write][stencil replace] */
    id<MTLDepthStencilState> ds_off;
    id<MTLSamplerState> bilinear;
    id<MTLSamplerState> samplers[3 * 3 * 2 * 2 * 2 * 5];
    id<MTLTexture> blank2d, blankcube, self_copy;
    MTLRenderPassDescriptor *pass_desc;
    /* timing */
    double prev_flip_ms, fps_window_ms, hitch_window_ms, first_flip_ms;
    uint32_t fps_frames, hitch_lines;
    pthread_mutex_t gpu_lock;
    double gpu_total_ms, gpu_peak_ms;   /* under gpu_lock */
    uint32_t gpu_frames;
    void (^frame_handler[FRAMES])(id<MTLCommandBuffer>);
    void (^upload_handler[FRAMES])(id<MTLCommandBuffer>);
    void (^presented_cb)(id<MTLDrawable>);
    pthread_mutex_t pace_lock;
    MtlPace pace;                   /* under pace_lock: the render thread aims, the frames' handlers report */
    _Atomic double pace_shown;      /* when the display last showed a paced frame */
} R = { .shown_target = -1, .gpu_lock = PTHREAD_MUTEX_INITIALIZER, .pace_lock = PTHREAD_MUTEX_INITIALIZER };

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

/* Rare and one-time messages: noted on the draw path, printed at the flip. */
static struct {
    int fog_count, fog_shown;
    uint32_t fog[8][4];
    int wbuf, wbuf_shown;
    uint32_t wbuf_ctl;
    int poly, poly_shown;
    float poly_scale, poly_bias, poly_target;
    int border_count, border_shown;
    uint32_t border[16][3];
    int partial_clear, partial_shown;
    uint32_t partial_mask;
    uint32_t staging_lines;                 /* [mtl] staging lines printed (at most 20) */
    uint32_t tex_failures;
    /* RECOMP_MTL_PROBE=1 */
    uint32_t modes_seen[4], modes_shown[4];
    uint32_t partial_masks, partial_clears;
    uint32_t both_culled, both_culled_stencil;
} Note;

/* ---- statistics ---- */
static struct {
    uint32_t draws, calls, appended, passes, blit_splits, depthless, cube_faces;
    uint32_t may_discard, range_only;        /* draws that can drop a pixel; of them, only by the clip-range cull */
    uint32_t range_partial;                  /* draws whose clip range is not exactly the depth buffer's */
    double load_mb, store_mb;
} Stat;
static struct {
    uint32_t draws, uploads;
    double upload_mb, upload_ms;
    uint32_t spills, flushes, dropped;       /* staging: into a spare, GPU flush and wait, work dropped */
} FrameStat;

/* RECOMP_MTL_SKIP_FILE=<path>: a bring-up probe that finds which draw paints a wrong area. The file holds
 * "<first> <last> [trace]": draws of each frame in that index range are skipped; with "trace" each is also printed
 * once. "tex <hex address>" skips every draw that binds that texture on any stage. Read again about once a second, so a run can be bisected live. Off unless the variable is set. */
static int debug_skip_draw(uint32_t index, const Nv2aRawBatch *b)
{
    static const char *path;
    static int on = -1, trace;
    static uint32_t lo = 1, hi = 0, last_read, traced_frame, skip_tex, dump_tex;
    if (on < 0) {
        path = getenv("RECOMP_MTL_SKIP_FILE");
        on = path && *path;
    }
    if (!on)
        return 0;
    if (index == 0 && R.frame - last_read >= 30) {
        FILE *f = fopen(path, "r");
        char word[16] = "";
        last_read = R.frame;
        if (f) {
            unsigned a = 1, z = 0;
            char head[16] = "";
            if (fscanf(f, "%15s", head) == 1 && !strcmp(head, "dump")) {
                unsigned t = 0;
                if (fscanf(f, "%x", &t) == 1)
                    dump_tex = t;
                lo = 1;
                hi = 0;
            } else if (!strcmp(head, "tex")) {
                unsigned t = 0;
                lo = 0;
                hi = 0xFFFFFFFFu;
                if (fscanf(f, "%x", &t) == 1)
                    skip_tex = t;
                trace = 0;
            } else if ((skip_tex = 0, sscanf(head, "%u", &a) == 1) && fscanf(f, "%u %15s", &z, word) >= 1) {
                lo = a;
                hi = z;
                trace = !strcmp(word, "trace");
                traced_frame = 0;
            }
            fclose(f);
        }
    }
    for (int t = 0; dump_tex && t < 4; t++) {
        const uint32_t *st = &b->regs[(0x1B00u + 0x40u * (uint32_t)t) / 4];
        uint32_t fmt = st[1], w = 1u << ((fmt >> 20) & 0xF), h = 1u << ((fmt >> 24) & 0xF), *px;
        char out[700];
        if (b->tex_va[t] != dump_tex)
            continue;
        if (mu_tex_is_linear((fmt >> 8) & 0xFF)) {
            w = b->regs[(0x1B1Cu + 0x40u * (uint32_t)t) / 4] >> 16;
            h = b->regs[(0x1B1Cu + 0x40u * (uint32_t)t) / 4] & 0xFFFF;
        }
        px = calloc((size_t)w * h, 4);
        if (px) {
            Nv2aTexture desc = { dump_tex, w, h, st[4] >> 16, (fmt >> 8) & 0xFF, 1, 1 };
            int ok = nv2a_backend_decode_texture(&desc, px);
            snprintf(out, sizeof out, "%s.%08X_fmt%02X_%ux%u.bmp", path, dump_tex, (fmt >> 8) & 0xFF, w, h);
            if (ok && getenv("RECOMP_MTL_DUMP_ALPHA"))       /* dev: the alpha channel as grey */
                for (uint32_t i = 0; i < w * h; i++)
                    px[i] = (px[i] & 0xFF000000u) | ((px[i] >> 24) * 0x010101u);
            if (ok)
                mu_write_bmp(out, (const uint8_t *)px, w, h, (size_t)w * 4);
            fprintf(stderr, "[skip] dump %08X stage %d format %08X %ux%u: %s\n", dump_tex, t, fmt, w, h,
                    ok ? out : "cannot decode");
            fprintf(stderr, "[skip]   draw %u stages %08X specular-enable %08X final %08X %08X fog-enable %08X "
                    "combiners %08X\n", index, b->regs[0x1E70 / 4], b->regs[0x3B8 / 4], b->regs[0x288 / 4],
                    b->regs[0x28C / 4], b->regs[0x29C / 4], b->regs[0x1E60 / 4]);
            for (int c = 0; c < 8 && c < (int)(b->regs[0x1E60 / 4] & 0xF); c++)
                fprintf(stderr, "[skip]   comb %d rgb in %08X out %08X alpha in %08X out %08X\n", c,
                        b->regs[(0xAC0u + 4u * c) / 4], b->regs[(0x1E40u + 4u * c) / 4], b->regs[(0x260u + 4u * c) / 4],
                        b->regs[(0xAA0u + 4u * c) / 4]);
            free(px);
        }
        dump_tex = 0;
    }
    if (index < lo || index > hi)
        return 0;
    if (skip_tex) {
        int hit = 0;
        for (int t = 0; t < 4; t++)
            hit |= b->tex_va[t] == skip_tex;
        return hit;
    }
    if (trace && (traced_frame == 0 || traced_frame == R.frame)) {
        traced_frame = R.frame;
        fprintf(stderr, "[skip] frame %u draw %u prim %u verts %u surf %08X tex %08X %08X %08X %08X\n", R.frame, index,
                b->prim, b->vertex_count, b->color_va, b->tex_va[0], b->tex_va[1], b->tex_va[2], b->tex_va[3]);
        for (int t = 0; t < 4; t++) {
            const uint32_t *st = &b->regs[(0x1B00u + 0x40u * (uint32_t)t) / 4];
            fprintf(stderr, "[skip]   stage %d format %08X address %08X control0 %08X filter %08X size %08X\n", t,
                    st[1], st[2], st[3], st[5], st[7]);
        }
        fprintf(stderr, "[skip]   shader stages %08X specular-enable %08X final %08X %08X fog-enable %08X "
                "combiners %08X\n", b->regs[0x1E70 / 4], b->regs[0x3B8 / 4], b->regs[0x288 / 4], b->regs[0x28C / 4],
                b->regs[0x29C / 4], b->regs[0x1E60 / 4]);
        for (int c = 0; c < 8 && c < (int)(b->regs[0x1E60 / 4] & 0xF); c++)
            fprintf(stderr, "[skip]   comb %d rgb in %08X out %08X alpha in %08X out %08X\n", c,
                    b->regs[(0xAC0u + 4u * c) / 4], b->regs[(0x1E40u + 4u * c) / 4], b->regs[(0x260u + 4u * c) / 4],
                    b->regs[(0xAA0u + 4u * c) / 4]);
    }
    return 1;
}
static struct {
    uint32_t spills, flushes, dropped, skipped;   /* totals since the last [mtl] per-frame line */
    double worst_wait_ms;                          /* largest per-frame shader wait in that span */
} Run;

/* Refill the spare pool off the render thread. */
static void spares_refill_async(void)
{
    int want;
    pthread_mutex_lock(&Spares.lock);
    want = Spares.count + Spares.refills < 2;
    if (want)
        Spares.refills++;
    pthread_mutex_unlock(&Spares.lock);
    if (!want)
        return;
    dispatch_async(Spares.maker, ^{
        id<MTLBuffer> b = [R.dev newBufferWithLength:SPARE_BYTES
                                             options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
        pthread_mutex_lock(&Spares.lock);
        Spares.refills--;
        if (b && Spares.count < SPARES_KEPT)
            Spares.list[Spares.count++] = b;
        pthread_mutex_unlock(&Spares.lock);
    });
}

static id<MTLBuffer> spares_take(void)
{
    id<MTLBuffer> b = nil;
    pthread_mutex_lock(&Spares.lock);
    if (Spares.count > 0) {
        b = Spares.list[--Spares.count];
        Spares.list[Spares.count] = nil;
    }
    pthread_mutex_unlock(&Spares.lock);
    spares_refill_async();
    return b;
}

static void spares_give_back(id<MTLBuffer> b)
{
    pthread_mutex_lock(&Spares.lock);
    if (Spares.count < SPARES_KEPT)
        Spares.list[Spares.count++] = b;
    pthread_mutex_unlock(&Spares.lock);
}

/* Completion of a command buffer of frame slot i. */
static void slot_buffer_done(int i, id<MTLCommandBuffer> cb, int is_frame)
{
    FrameSlot *fs = &R.slot[i];
    int release;
    if (cb.status == MTLCommandBufferStatusError) {
        static int reported;
        if (__atomic_fetch_add(&reported, 1, __ATOMIC_RELAXED) < 10)
            SAY("command buffer failed: %s\n", cb.error.localizedDescription.UTF8String);
    }
    if (is_frame && Opt.fps_log) {
        double gs = cb.GPUStartTime, ge = cb.GPUEndTime;
        if (ge > gs && gs > 0) {
            double ms = nv2a_ft_gpu_done(gs, ge);
            pthread_mutex_lock(&R.gpu_lock);
            R.gpu_total_ms += ms;
            R.gpu_peak_ms = fmax(R.gpu_peak_ms, ms);
            R.gpu_frames++;
            pthread_mutex_unlock(&R.gpu_lock);
        }
    }
    __atomic_add_fetch(&R.completed, 1, __ATOMIC_RELEASE);
    pthread_mutex_lock(&fs->lock);
    release = --fs->busy_buffers == 0 && fs->sealed;
    if (release)
        fs->sealed = 0;
    pthread_mutex_unlock(&fs->lock);
    if (release)
        dispatch_semaphore_signal(R.free_slots);
}

static void submit(id<MTLCommandBuffer> cb, int last_of_frame, int is_frame)
{
    FrameSlot *fs = &R.slot[R.cur];
    pthread_mutex_lock(&fs->lock);
    fs->busy_buffers++;
    if (last_of_frame)
        fs->sealed = 1;
    pthread_mutex_unlock(&fs->lock);
    [cb addCompletedHandler:is_frame ? R.frame_handler[R.cur] : R.upload_handler[R.cur]];
    __atomic_add_fetch(&R.committed, 1, __ATOMIC_RELEASE);
    [cb commit];
}

static void next_frame_slot(void)
{
    FrameSlot *fs;
    dispatch_semaphore_wait(R.free_slots, DISPATCH_TIME_FOREVER);
    R.cur = (R.cur + 1) % FRAMES;
    fs = &R.slot[R.cur];
    /* the GPU is done with this slot: its spares go back to the pool */
    for (int i = 0; i < fs->nborrowed; i++) {
        spares_give_back(fs->borrowed[i]);
        fs->borrowed[i] = nil;
    }
    fs->nborrowed = 0;
    fs->cur = fs->home;
    fs->cpu = fs->home.contents;
    fs->size = ARENA_BYTES;
    fs->used = 0;
    R.cb = [R.queue commandBuffer];
    R.cb_serial++;
}

/* 1 while a draw is being encoded into its render pass: staging must not flush then (the
 * draw reserved its room before the pass, see reserve_staging). */
static int g_in_draw_pass;

static void flush_and_wait(void);

/* Room for n bytes in this frame's staging memory. A full arena continues in a spare buffer
 * made ahead of time off this thread. With no spare ready, the work so far is committed and
 * waited for, and the arena starts over (a hitch instead of a missing picture). NULL only
 * inside a draw's pass, which reserve_staging makes impossible, or for a request larger
 * than a spare. */
static void *stage_bytes(size_t n, size_t align, id<MTLBuffer> __strong *buf, NSUInteger *off)
{
    FrameSlot *fs = &R.slot[R.cur];
    size_t at = (fs->used + align - 1) & ~(align - 1);
    if (at + n > fs->size) {
        id<MTLBuffer> spare = (n <= SPARE_BYTES && fs->nborrowed < 8) ? spares_take() : nil;
        if (spare) {
            fs->borrowed[fs->nborrowed++] = spare;
            fs->cur = spare;
            fs->cpu = spare.contents;
            fs->size = SPARE_BYTES;
            FrameStat.spills++;
        } else if (!g_in_draw_pass && n <= ARENA_BYTES) {
            flush_and_wait();
            FrameStat.flushes++;
        } else {
            FrameStat.dropped++;
            return NULL;
        }
        at = 0;
    }
    fs->used = at + n;
    *buf = fs->cur;
    *off = at;
    return fs->cpu + at;
}

/* Make sure the next n bytes of staging fit in the current buffer without a flush (moving
 * to a spare or flushing now, before the draw's pass opens). 0 when impossible. */
static int reserve_staging(size_t n)
{
    FrameSlot *fs = &R.slot[R.cur];
    id<MTLBuffer> buf;
    NSUInteger off;
    size_t before = fs->used;
    if (((fs->used + 255) & ~(size_t)255) + n <= fs->size)
        return 1;
    if (!stage_bytes(n, 256, &buf, &off))
        return 0;
    fs->used = fs->cur == buf && off >= before ? before : off;   /* keep the room, give the bytes back */
    return 1;
}

/* ======================================================================
 * Encoders
 * ====================================================================== */

/* The open render encoder and what was last set on it. */
static struct {
    id<MTLRenderCommandEncoder> enc;
    int target, depth;                   /* the open pass's render target and depth buffer */
    void *pso, *dss;
    int cull, winding;
    uint32_t stencil_ref;
    float bias[2], blend_rgba[4];
    MTLScissorRect scissor;
    int scissor_known;
    XlVertexParams vparams;
    XlPixelParams fparams;
    XlFixedParams fxparams;
    XlFogParams fogparams;
    int vparams_known, fparams_known, fxparams_known, fogparams_known;
    void *bound_tex[4], *bound_sampler[4];
    void *const_buf;
    NSUInteger const_off;
} Enc = { .target = -1, .depth = -1 };

static void close_blit(void)
{
    if (R.blit) {
        [R.blit endEncoding];
        R.blit = nil;
    }
}

static void close_render(void)
{
    if (Enc.enc) {
        [Enc.enc endEncoding];
        Enc.enc = nil;
    }
    Enc.target = Enc.depth = -1;
}

/* The frame's blit encoder; it ends the open render pass (counted as a split). */
static id<MTLBlitCommandEncoder> frame_blit_encoder(void)
{
    if (Enc.enc) {
        close_render();
        Stat.blit_splits++;
    }
    if (!R.blit)
        R.blit = [R.cb blitCommandEncoder];
    return R.blit;
}

static id<MTLCommandBuffer> upload_buffer(void)
{
    if (!R.upload)
        R.upload = [R.queue commandBuffer];
    return R.upload;
}

static void close_upload_blit(void)
{
    if (R.upload_blit_enc) {
        [R.upload_blit_enc endEncoding];
        R.upload_blit_enc = nil;
    }
}

/* Where texture uploads go: the upload command buffer. */
static id<MTLBlitCommandEncoder> uploads_encoder(void)
{
    if (!R.upload_blit_enc)
        R.upload_blit_enc = [upload_buffer() blitCommandEncoder];
    return R.upload_blit_enc;
}

/* An empty pass in the upload command buffer that clears a new texture (every cube face,
 * or depth 1 / stencil 0) before the frame's work. */
static void clear_new_texture(id<MTLTexture> tex, MTLClearColor colour, int is_depth)
{
    MTLRenderPassDescriptor *desc = [MTLRenderPassDescriptor renderPassDescriptor];
    id<MTLCommandBuffer> cb = upload_buffer();
    close_upload_blit();
    if (is_depth) {
        desc.depthAttachment.texture = desc.stencilAttachment.texture = tex;
        desc.depthAttachment.loadAction = desc.stencilAttachment.loadAction = MTLLoadActionClear;
        desc.depthAttachment.storeAction = desc.stencilAttachment.storeAction = MTLStoreActionStore;
        desc.depthAttachment.clearDepth = 1.0;
        desc.stencilAttachment.clearStencil = 0;
        [[cb renderCommandEncoderWithDescriptor:desc] endEncoding];
        return;
    }
    {
        NSUInteger faces = tex.textureType == MTLTextureTypeCube ? 6 : 1;
        desc.colorAttachments[0].texture = tex;
        desc.colorAttachments[0].loadAction = MTLLoadActionClear;
        desc.colorAttachments[0].storeAction = MTLStoreActionStore;
        desc.colorAttachments[0].clearColor = colour;
        for (NSUInteger f = 0; f < faces; f++) {
            desc.colorAttachments[0].slice = f;
            [[cb renderCommandEncoderWithDescriptor:desc] endEncoding];
        }
    }
}

static id<MTLTexture> new_texture(MTLPixelFormat f, uint32_t w, uint32_t h, MTLTextureUsage usage)
{
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:w height:h mipmapped:NO];
    d.usage = usage;
    d.storageMode = MTLStorageModePrivate;
    return [R.dev newTextureWithDescriptor:d];
}

/* What the picture effects get from the renderer (NvPostHost). */
static id<MTLTexture> host_new_texture(MTLPixelFormat f, uint32_t w, uint32_t h, MTLTextureUsage u)
{
    return new_texture(f, w, h, u);
}
static id<MTLBlitCommandEncoder> host_blit(void) { return frame_blit_encoder(); }
static id<MTLCommandBuffer> host_cmd(void) { return R.cb; }

/* Draw `src` (uv rectangle u0, v0, u1, v1) into `area` of dst's slice; the present copies
 * can switch to the gamma / FXAA variants. A nil src only clears the target to black. */
enum { QUAD_PLAIN, QUAD_PRESENT, QUAD_PRESENT_FXAA };

static MTLRenderPassDescriptor *quad_pass(id<MTLTexture> dst, NSUInteger slice, int clear_first)
{
    MTLRenderPassDescriptor *desc = [MTLRenderPassDescriptor renderPassDescriptor];
    MTLRenderPassColorAttachmentDescriptor *out = desc.colorAttachments[0];
    out.storeAction = MTLStoreActionStore;
    out.loadAction = MTLLoadActionLoad;
    if (clear_first) {
        out.loadAction = MTLLoadActionClear;
        out.clearColor = MTLClearColorMake(0, 0, 0, 1);
    }
    out.texture = dst;
    out.slice = slice;
    return desc;
}

static void textured_quad(id<MTLTexture> src, id<MTLTexture> dst, NSUInteger slice, const float uv[4], MTLViewport area,
                          int clear_first, int variant)
{
    id<MTLRenderCommandEncoder> e;
    close_blit();
    close_render();
    e = [R.cb renderCommandEncoderWithDescriptor:quad_pass(dst, slice, clear_first)];
    if (!src) {
        [e endEncoding];
        return;
    }
    if (dst.pixelFormat != MTLPixelFormatRGBA16Float)       /* the HDR drawable: nv2a_post_bind_copy has its own */
        [e setRenderPipelineState:R.copy_pso];
    if (variant != QUAD_PLAIN)
        nv2a_post_bind_copy(e, variant == QUAD_PRESENT_FXAA, dst.pixelFormat);
    [e setFragmentTexture:src atIndex:0];
    [e setFragmentSamplerState:R.bilinear atIndex:0];
    [e setVertexBytes:uv length:16 atIndex:0];
    [e setViewport:area];
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [e endEncoding];
}

static const float kWholeUV[4] = { 0, 0, 1, 1 };

/* ======================================================================
 * Render targets (colour surfaces) and depth buffers
 * ====================================================================== */

#define TARGET_SLOTS 32
#define DEPTH_SLOTS 16

typedef struct {
    int live;
    uint32_t addr;
    uint32_t title_w, title_h;          /* title_h: the height the texture was made for */
    uint32_t store_w, store_h;
    uint32_t aa_x, aa_y;
    uint32_t version;                   /* bumped by every draw, clear and rescale */
    uint32_t used_frame;
    uint32_t guest_digest;              /* the guest bytes under the surface when it was made */
    uint32_t pitch_w;                   /* the surface pitch in pixels (0: none) */
    uint32_t grown_w, grown_h;          /* stored size before the last growth (0: never grown) */
    id<MTLTexture> tex;
} RenderTarget;

typedef struct {
    int live;
    uint32_t addr, store_w, store_h, used_frame;
    id<MTLTexture> tex;
} DepthBuf;

static RenderTarget g_targets[TARGET_SLOTS];
static DepthBuf g_depths[DEPTH_SLOTS];

/* A sample of the guest bytes under a render target. The GPU's drawing never reaches guest memory here (it stays in
 * Metal), so these bytes change only when the title's CPU code writes them: memory reused for something else. */
static const uint8_t *guest_ptr(uint32_t addr);
static uint32_t target_digest(const RenderTarget *t)
{
    size_t n = (size_t)t->title_w * t->title_h * 2u;    /* the smallest pixel size; never past the surface */
    return mu_hash_sampled(guest_ptr(t->addr), n);
}

static int target_lookup(uint32_t addr)
{
    for (int i = 0; i < TARGET_SLOTS; i++)
        if (g_targets[i].live && g_targets[i].addr == addr)
            return i;
    return -1;
}

static void stored_dims(uint32_t w, uint32_t h, uint32_t *sw, uint32_t *sh)
{
    nv2a_post_surface_dims(w, h, R.scale, R.max_dim, sw, sh);
}

/* A free slot, else the one used longest ago. */
static int oldest_slot(const int *live, const uint32_t *used, size_t stride_bytes, int n)
{
    int pick = -1;
    for (int k = 0; k < n; k++) {
        const int *l = (const int *)((const char *)live + (size_t)k * stride_bytes);
        const uint32_t *u = (const uint32_t *)((const char *)used + (size_t)k * stride_bytes);
        if (!*l)
            return k;
        if (pick < 0 || *u < *(const uint32_t *)((const char *)used + (size_t)pick * stride_bytes))
            pick = k;
    }
    return pick;
}

/* Target i at a larger extent (w, h at least its own): one surface whose clip grew within a frame (a menu drawn over
 * the scene with a taller clip). Its pixels stay where they are; the new area starts black. 0: out of memory. */
static int target_grow(int i, uint32_t w, uint32_t h, uint32_t ax, uint32_t ay)
{
    RenderTarget *t = &g_targets[i];
    uint32_t sw, sh;
    MuRect old;
    id<MTLTexture> fresh;
    w = w > t->title_w ? w : t->title_w;
    h = h > t->title_h ? h : t->title_h;
    /* keep the stored scale when it is a whole number (the pixels, and the depth buffer, stay one to one) */
    if (t->store_w % t->title_w == 0 && t->store_h % t->title_h == 0 &&
        (uint64_t)w * (t->store_w / t->title_w) <= R.max_dim && (uint64_t)h * (t->store_h / t->title_h) <= R.max_dim) {
        sw = w * (t->store_w / t->title_w);
        sh = h * (t->store_h / t->title_h);
    } else {
        stored_dims(w, h, &sw, &sh);
    }
    fresh = new_texture(MTLPixelFormatBGRA8Unorm, sw, sh, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    if (!fresh) {
        SAY("surface 0x%08X %ux%u: texture creation failed\n", t->addr, sw, sh);
        return 0;
    }
    if (Enc.target == i)
        close_render();
    clear_new_texture(fresh, MTLClearColorMake(0, 0, 0, 1), 0);
    /* where the old pixels go in the new stored size (the stored scale can differ between sizes) */
    old = mu_rect_to_stored((MuRect){ 0, 0, t->title_w, t->title_h }, w, h, sw, sh);
    if (old.x1 == t->store_w && old.y1 == t->store_h) {
        [frame_blit_encoder() copyFromTexture:t->tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                                   sourceSize:MTLSizeMake(t->store_w, t->store_h, 1) toTexture:fresh destinationSlice:0
                             destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
        close_blit();
    } else {
        textured_quad(t->tex, fresh, 0, kWholeUV, (MTLViewport){ 0, 0, old.x1, old.y1, 0, 1 }, 0, QUAD_PLAIN);
    }
    if (Opt.surf_log || Opt.log_creates)
        SAY("surface 0x%08X grows %ux%u -> %ux%u, pixels kept\n", t->addr, t->title_w, t->title_h, w, h);
    /* the depth buffer follows (depth_for) only when the pixels kept their stored positions */
    t->grown_w = old.x1 == t->store_w && old.y1 == t->store_h ? t->store_w : 0;
    t->grown_h = t->grown_w ? t->store_h : 0;
    t->tex = fresh;
    t->title_w = w;
    t->title_h = h;
    t->store_w = sw;
    t->store_h = sh;
    t->aa_x = ax;
    t->aa_y = ay;
    t->version++;
    t->used_frame = R.frame;
    t->guest_digest = target_digest(t);  /* the larger range from now on */
    return 1;
}

/* The render target a draw or clear writes; -1 when there is none. */
static int target_for(const Nv2aSurface *s, uint32_t addr)
{
    uint32_t w, h, sw, sh, ax, ay, pitch_w;
    int i, fit;
    RenderTarget *t;
    if (!addr || !s->bytes_per_pixel)
        return -1;
    w = s->pitch ? s->pitch / s->bytes_per_pixel : s->width;
    w = w < s->clip_x + s->width ? s->clip_x + s->width : w;
    h = s->clip_y + s->height;
    if (!w || !h || w > 4096 || h > 4096)
        return -1;
    ax = s->aa_sx ? s->aa_sx : 1;
    ay = s->aa_sy ? s->aa_sy : 1;
    i = target_lookup(addr);
    pitch_w = s->pitch ? s->pitch / s->bytes_per_pixel : 0;
    fit = i >= 0 ? mu_target_fit(g_targets[i].pitch_w, g_targets[i].title_w, g_targets[i].title_h, pitch_w, w, h)
                 : MU_FIT_NEW;
    if (fit == MU_FIT_GROW && target_digest(&g_targets[i]) != g_targets[i].guest_digest)
        fit = MU_FIT_NEW;                /* the memory was written since: another use, not a larger clip */
    if (fit == MU_FIT_REUSE) {
        t = &g_targets[i];
        t->aa_x = ax;
        t->aa_y = ay;
        t->used_frame = R.frame;
        return i;
    }
    if (fit == MU_FIT_GROW)
        return target_grow(i, w, h, ax, ay) ? i : -1;
    if (i < 0)
        i = oldest_slot(&g_targets[0].live, &g_targets[0].used_frame, sizeof(RenderTarget), TARGET_SLOTS);
    if (Enc.target == i)
        close_render();
    t = &g_targets[i];
    stored_dims(w, h, &sw, &sh);
    t->live = 1;
    t->addr = addr;
    t->title_w = w;
    t->title_h = h;
    t->store_w = sw;
    t->store_h = sh;
    t->aa_x = ax;
    t->aa_y = ay;
    t->pitch_w = pitch_w;
    t->grown_w = t->grown_h = 0;
    t->version++;
    t->used_frame = R.frame;
    if (Opt.surf_log) {
        static int printed;
        if (printed++ < 200)
            fprintf(stderr, "[surf] frame %u: 0x%08X %ux%u -> %ux%u (pitch %u, %u bytes a pixel, clip %u,%u %ux%u)\n",
                    R.frame, addr, w, h, sw, sh, s->pitch, s->bytes_per_pixel, s->clip_x, s->clip_y, s->width, s->height);
    }
    t->guest_digest = target_digest(t);
    t->tex = new_texture(MTLPixelFormatBGRA8Unorm, sw, sh, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    if (!t->tex) {
        SAY("surface 0x%08X %ux%u: texture creation failed\n", addr, sw, sh);
        t->live = 0;
        return -1;
    }
    if (Opt.log_creates)
        SAY("surface 0x%08X %ux%u -> %ux%u\n", addr, w, h, sw, sh);
    clear_new_texture(t->tex, MTLClearColorMake(0, 0, 0, 1), 0);
    return i;
}

static int depth_for(uint32_t addr, const RenderTarget *t)
{
    int i;
    DepthBuf *d;
    if (!addr)
        return -1;
    for (i = 0; i < DEPTH_SLOTS; i++) {
        d = &g_depths[i];
        if (d->live && d->addr == addr && d->store_w == t->store_w && d->store_h == t->store_h) {
            d->used_frame = R.frame;
            return i;
        }
    }
    /* the target grew (target_grow): its depth buffer at the old size grows with it, contents kept */
    for (i = 0; i < DEPTH_SLOTS && t->grown_w; i++) {
        d = &g_depths[i];
        if (d->live && d->addr == addr && d->store_w == t->grown_w && d->store_h == t->grown_h &&
            d->store_w <= t->store_w && d->store_h <= t->store_h)
            break;
    }
    if (t->grown_w && i < DEPTH_SLOTS) {
        id<MTLTexture> fresh = new_texture(MTLPixelFormatDepth32Float_Stencil8, t->store_w, t->store_h,
                                           MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
        if (fresh) {
            if (Enc.depth == i)
                close_render();
            clear_new_texture(fresh, MTLClearColorMake(0, 0, 0, 0), 1);
            [frame_blit_encoder() copyFromTexture:d->tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                                       sourceSize:MTLSizeMake(d->store_w, d->store_h, 1) toTexture:fresh
                                 destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
            close_blit();
            d->tex = fresh;
            d->store_w = t->store_w;
            d->store_h = t->store_h;
            d->used_frame = R.frame;
            return i;
        }
    }
    i = oldest_slot(&g_depths[0].live, &g_depths[0].used_frame, sizeof(DepthBuf), DEPTH_SLOTS);
    if (Enc.depth == i)
        close_render();
    d = &g_depths[i];
    d->live = 1;
    d->addr = addr;
    d->store_w = t->store_w;
    d->store_h = t->store_h;
    d->used_frame = R.frame;
    d->tex = new_texture(MTLPixelFormatDepth32Float_Stencil8, t->store_w, t->store_h,
                         MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
    if (!d->tex) {
        SAY("depth 0x%08X %ux%u: texture creation failed\n", addr, t->store_w, t->store_h);
        d->live = 0;
        return -1;
    }
    if (Opt.log_creates)
        SAY("depth 0x%08X %ux%u\n", addr, t->store_w, t->store_h);
    clear_new_texture(d->tex, MTLClearColorMake(0, 0, 0, 0), 1);
    return i;
}

/* ======================================================================
 * Cube maps whose faces are render targets
 * ====================================================================== */

#define TARGET_CUBES 4
typedef struct {
    int live;
    uint32_t addr, w, h, face_bytes, edge, used_frame;
    id<MTLTexture> tex;
    struct {
        int src;                        /* render target index it was copied from, -1 none */
        uint32_t src_version, src_addr;
    } face[6];
} TargetCube;
static TargetCube g_target_cubes[TARGET_CUBES];

static void refresh_face(TargetCube *c, int f, int ti)
{
    RenderTarget *t = &g_targets[ti];
    textured_quad(t->tex, c->tex, (NSUInteger)f, kWholeUV, (MTLViewport){ 0, 0, c->edge, c->edge, 0, 1 }, 0,
                  QUAD_PLAIN);
    c->face[f].src = ti;
    c->face[f].src_version = t->version;
    c->face[f].src_addr = t->addr;
    Stat.cube_faces++;
}

/* The pass on target ti ended and the next one draws elsewhere: copy its cube faces now,
 * while they are fresh, so the later bind finds them current. */
static void refresh_faces_from(int ti)
{
    const RenderTarget *t = &g_targets[ti];
    for (int k = 0; k < TARGET_CUBES; k++) {
        TargetCube *c = &g_target_cubes[k];
        if (!c->live)
            continue;
        for (int f = 0; f < 6; f++)
            if (c->face[f].src == ti && c->face[f].src_addr == t->addr && c->face[f].src_version != t->version)
                refresh_face(c, f, ti);
    }
}

static id<MTLTexture> cube_from_targets(uint32_t addr, uint32_t w, uint32_t h, uint32_t face_bytes)
{
    int src[6], found = 0, k;
    uint32_t edge = 0;
    TargetCube *c;
    for (int f = 0; f < 6; f++) {
        src[f] = target_lookup(addr + (uint32_t)f * face_bytes);
        if (src[f] >= 0) {
            found = 1;
            edge = g_targets[src[f]].store_w > edge ? g_targets[src[f]].store_w : edge;
        }
    }
    if (!found)
        return nil;
    for (k = 0; k < TARGET_CUBES; k++) {
        c = &g_target_cubes[k];
        if (c->live && c->addr == addr && c->w == w && c->h == h && c->face_bytes == face_bytes && c->edge == edge)
            break;
    }
    if (k == TARGET_CUBES) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                        size:edge mipmapped:NO];
        k = oldest_slot(&g_target_cubes[0].live, &g_target_cubes[0].used_frame, sizeof(TargetCube), TARGET_CUBES);
        c = &g_target_cubes[k];
        d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModePrivate;
        c->tex = [R.dev newTextureWithDescriptor:d];
        if (!c->tex) {
            c->live = 0;
            return nil;
        }
        if (Opt.log_creates)
            SAY("cube 0x%08X %ux%u stride %u side %u\n", addr, w, h, face_bytes, edge);
        c->live = 1;
        c->addr = addr;
        c->w = w;
        c->h = h;
        c->face_bytes = face_bytes;
        c->edge = edge;
        for (int f = 0; f < 6; f++) {
            c->face[f].src = -1;
            c->face[f].src_version = c->face[f].src_addr = 0;
        }
        clear_new_texture(c->tex, MTLClearColorMake(0, 0, 0, 0), 0);
    }
    c = &g_target_cubes[k];
    c->used_frame = R.frame;
    for (int f = 0; f < 6; f++) {
        int ti = src[f];
        if (ti >= 0 && (c->face[f].src != ti || c->face[f].src_version != g_targets[ti].version ||
                        c->face[f].src_addr != g_targets[ti].addr))
            refresh_face(c, f, ti);
    }
    return c->tex;
}

/* ======================================================================
 * Texture cache
 * ====================================================================== */

#define TEXCACHE_SLOTS 2048
#define TEXCACHE_HEADS 4096             /* hash chain heads, a power of two */

typedef struct {
    uint32_t addr, color, w, h, face_bytes, levels;       /* identity */
    uint32_t sign;                                        /* SET_TEXTURE_FILTER >> 28: signed channels (RGBA16Float) */
} TexKey;

typedef struct {
    int occupied;
    TexKey key;
    uint32_t pitch, pal_addr, pal_entries;
    uint32_t content, checked_in, used_in;                 /* content hash; frames */
    uint32_t sampled;                                      /* linear images: the sampled hash at the last check */
    int content_valid;                                     /* 0: the last upload failed, upload again */
    size_t bytes;
    int is_cube;
    int newer, older, chain;                               /* recency list, hash chain */
    id<MTLTexture> tex;
} TexSlot;

static TexSlot g_texcache[TEXCACHE_SLOTS];
static int g_tex_heads[TEXCACHE_HEADS];
static int g_tex_newest = -1, g_tex_oldest = -1, g_tex_scan_from;
static size_t g_tex_resident;

static uint32_t texkey_head(const TexKey *k)
{
    uint64_t h = (uint64_t)k->addr * 0x9E3779B1u;
    h ^= ((uint64_t)k->color << 40) ^ ((uint64_t)k->w << 20) ^ ((uint64_t)k->h << 8) ^ k->levels;
    h ^= (uint64_t)k->face_bytes * 0x85EBCA77u;
    h ^= (uint64_t)k->sign << 60;
    h ^= h >> 31;
    h *= 0xBF58476D1CE4E5B9ull;
    return (uint32_t)(h >> 40) & (TEXCACHE_HEADS - 1);
}

static void recency_remove(int i)
{
    TexSlot *s = &g_texcache[i];
    if (s->newer >= 0)
        g_texcache[s->newer].older = s->older;
    else
        g_tex_newest = s->older;
    if (s->older >= 0)
        g_texcache[s->older].newer = s->newer;
    else
        g_tex_oldest = s->newer;
    s->newer = s->older = -1;
}

static void recency_push(int i)
{
    TexSlot *s = &g_texcache[i];
    s->newer = -1;
    s->older = g_tex_newest;
    if (g_tex_newest >= 0)
        g_texcache[g_tex_newest].newer = i;
    g_tex_newest = i;
    if (g_tex_oldest < 0)
        g_tex_oldest = i;
}

static void texcache_release(int i)
{
    TexSlot *s = &g_texcache[i];
    int *link = &g_tex_heads[texkey_head(&s->key)];
    while (*link >= 0 && *link != i)
        link = &g_texcache[*link].chain;
    if (*link == i)
        *link = s->chain;
    recency_remove(i);
    g_tex_resident -= s->bytes;
    s->tex = nil;
    s->occupied = 0;
}

/* Over budget: drop the least recently used textures not used in this frame (and not `keep`). */
static void texcache_trim(int keep)
{
    int i = g_tex_oldest;
    while (g_tex_resident > Opt.tex_budget && i >= 0) {
        int newer = g_texcache[i].newer;
        if (i != keep && g_texcache[i].used_in != R.frame)
            texcache_release(i);
        i = newer;
    }
}

static void texcache_reset_tables(void)
{
    for (int i = 0; i < TEXCACHE_HEADS; i++)
        g_tex_heads[i] = -1;
    for (int i = 0; i < TEXCACHE_SLOTS; i++)
        g_texcache[i].newer = g_texcache[i].older = g_texcache[i].chain = -1;
}

static const uint8_t *guest_ptr(uint32_t addr)
{
    return (const uint8_t *)xbox_GetMemoryOffset() + addr;
}

/* The guest bytes a texture's change check covers, hashed in full or by samples (MU_CHECK_*). */
static uint32_t texcache_digest(const TexSlot *s, int how)
{
    const uint8_t *p = guest_ptr(s->key.addr);
    size_t n = 0;
    uint32_t h;
    if (s->is_cube) {
        n = (size_t)s->key.face_bytes * 6;
    } else if (mu_tex_is_linear(s->key.color)) {
        n = (size_t)s->pitch * s->key.h;
    } else {
        uint32_t lev_w = s->key.w, lev_h = s->key.h;
        uint32_t counted = mu_tex_dxt_block(s->key.color) ? s->key.levels : 1;
        for (uint32_t l = 0; l < counted; l++) {
            n += mu_tex_level_bytes(s->key.color, lev_w, lev_h);
            lev_w = lev_w > 1 ? lev_w >> 1 : 1;
            lev_h = lev_h > 1 ? lev_h >> 1 : 1;
        }
    }
    /* 8-bit palette pictures change a few bytes at a time, and so do linear images (movie frames): hash them
     * whole (mu_tex_check); the palette too, a palette-only change re-reads it */
    h = how == MU_CHECK_FULL ? mu_hash_full(p, n) : mu_hash_sampled(p, n);
    if (s->key.color == 0x0B && s->pal_addr)
        h ^= mu_hash_full(guest_ptr(s->pal_addr), (size_t)s->pal_entries * 4u) * 31u;
    return h;
}

/* A DXT texture kept compressed (BC); a signed one is decoded to RGBA16Float instead. */
static int tex_as_bc(const TexKey *k)
{
    return mu_tex_dxt_block(k->color) && R.bc_textures && !k->sign;
}

/* One face's level-0 image as BGRA8 rows. 0 if the format cannot be decoded. */
static int texcache_decode(const TexSlot *s, uint32_t addr, uint32_t *out)
{
    const uint8_t *src = guest_ptr(addr);
    if (s->key.color == 0x06 || s->key.color == 0x07) {
        mu_unswizzle32(out, src, s->key.w, s->key.h, s->key.color == 0x07);
        return 1;
    }
    if (s->key.color == 0x0B) {
        uint32_t palette[256];
        if (!s->pal_addr)
            return 0;
        memcpy(palette, guest_ptr(s->pal_addr), s->pal_entries * 4u);
        mu_unswizzle_p8(out, src, s->key.w, s->key.h, palette, s->pal_entries);
        return 1;
    }
    {
        Nv2aTexture desc = { addr, s->key.w, s->key.h, s->pitch, s->key.color, 1, 1 };
        return nv2a_backend_decode_texture(&desc, out);
    }
}

/* Copy (or decode) the guest image into staging memory and blit it into the texture.
 * 0 when staging memory ran out: the texture is incomplete and must be uploaded again. */
static int texcache_fill(TexSlot *s)
{
    double t0 = now_ms();
    uint32_t block = mu_tex_dxt_block(s->key.color);
    int as_bc = tex_as_bc(&s->key);
    int faces = s->is_cube ? 6 : 1;
    size_t moved = 0;

    for (int f = 0; f < faces; f++) {
        uint32_t addr = s->key.addr + (uint32_t)f * s->key.face_bytes;
        if (as_bc) {
            /* every level the title stored, back to back */
            const uint8_t *src = guest_ptr(addr);
            uint32_t lev_w = s->key.w, lev_h = s->key.h;
            for (uint32_t level = 0; level < s->key.levels; level++) {
                size_t row = (size_t)((lev_w + 3) / 4) * block, n = row * ((lev_h + 3) / 4);
                id<MTLBuffer> buf;
                NSUInteger off;
                uint8_t *dst = stage_bytes(n, 16, &buf, &off);
                if (!dst)
                    return 0;
                memcpy(dst, src, n);
                [uploads_encoder() copyFromBuffer:buf sourceOffset:off sourceBytesPerRow:row sourceBytesPerImage:n
                          sourceSize:MTLSizeMake(lev_w, lev_h, 1) toTexture:s->tex destinationSlice:(NSUInteger)f
                    destinationLevel:level destinationOrigin:MTLOriginMake(0, 0, 0)];
                src += n;
                moved += n;
                lev_w = lev_w > 1 ? lev_w >> 1 : 1;
                lev_h = lev_h > 1 ? lev_h >> 1 : 1;
            }
            continue;
        }
        if (s->key.sign) {                   /* signed channels: decoded, then converted to RGBA16Float */
            size_t texels = (size_t)s->key.w * s->key.h, row = (size_t)s->key.w * 8, n = row * s->key.h;
            uint32_t *argb = malloc(texels * 4);
            id<MTLBuffer> buf;
            NSUInteger off;
            uint8_t *dst = argb ? stage_bytes(n, 16, &buf, &off) : NULL;
            if (!dst) {
                free(argb);
                return 0;
            }
            if (!texcache_decode(s, addr, argb))
                for (size_t i = 0; i < texels; i++)
                    argb[i] = 0xFFFF00FFu;
            mu_tex_signed_rgba16f(argb, texels, s->key.sign, (uint16_t *)dst);
            free(argb);
            [uploads_encoder() copyFromBuffer:buf sourceOffset:off sourceBytesPerRow:row sourceBytesPerImage:n
                      sourceSize:MTLSizeMake(s->key.w, s->key.h, 1) toTexture:s->tex destinationSlice:(NSUInteger)f
                destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
            moved += n;
            continue;
        }
        {
            int as_stored = s->key.color == 0x12 && s->pitch % 4 == 0 && s->pitch >= s->key.w * 4;
            size_t row = as_stored ? s->pitch : (size_t)s->key.w * 4, n = row * s->key.h;
            id<MTLBuffer> buf;
            NSUInteger off;
            uint8_t *dst = stage_bytes(n, 16, &buf, &off);
            if (!dst)
                return 0;
            if (as_stored) {
                memcpy(dst, guest_ptr(addr), n);       /* movie frames: already BGRA rows */
            } else if (!texcache_decode(s, addr, (uint32_t *)dst)) {
                uint32_t *px = (uint32_t *)dst;
                for (size_t i = 0; i < (size_t)s->key.w * s->key.h; i++)
                    px[i] = 0xFFFF00FFu;
                if (Opt.log_creates)
                    SAY("texture 0x%08X format 0x%02X not decodable\n", s->key.addr, s->key.color);
            }
            [uploads_encoder() copyFromBuffer:buf sourceOffset:off sourceBytesPerRow:row sourceBytesPerImage:n
                      sourceSize:MTLSizeMake(s->key.w, s->key.h, 1) toTexture:s->tex destinationSlice:(NSUInteger)f
                destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
            moved += n;
        }
    }
    if (s->key.levels > 1 && !s->is_cube && !as_bc)
        [uploads_encoder() generateMipmapsForTexture:s->tex];
    FrameStat.uploads++;
    FrameStat.upload_mb += moved / 1048576.0;
    FrameStat.upload_ms += now_ms() - t0;
    return 1;
}

/* Upload; the content hash is recorded only when the upload went through, else the next
 * lookup uploads again. */
static void texcache_refresh(TexSlot *s, uint32_t digest)
{
    s->content_valid = texcache_fill(s);
    if (s->content_valid)
        s->content = digest;
    else
        Note.tex_failures++;
}

static id<MTLTexture> texcache_new_texture(const TexKey *key, int is_cube)
{
    int as_bc = tex_as_bc(key);
    MTLPixelFormat pf = key->sign ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm;
    MTLTextureDescriptor *d;
    if (as_bc)
        pf = key->color == 0x0C ? MTLPixelFormatBC1_RGBA : key->color == 0x0E ? MTLPixelFormatBC2_RGBA
                                                                               : MTLPixelFormatBC3_RGBA;
    d = is_cube ? [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:pf size:key->w mipmapped:NO]
                : [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf width:key->w height:key->h mipmapped:NO];
    d.mipmapLevelCount = key->levels;
    d.usage = MTLTextureUsageShaderRead | (key->levels > 1 && !as_bc ? MTLTextureUsageRenderTarget : 0);
    d.storageMode = MTLStorageModePrivate;
    return [R.dev newTextureWithDescriptor:d];
}

static id<MTLTexture> texcache_lookup(const TexKey *key, uint32_t pitch, uint32_t pal_addr, uint32_t pal_entries,
                                      int is_cube)
{
    uint32_t head = texkey_head(key);
    int i;
    TexSlot *s;
    for (i = g_tex_heads[head]; i >= 0; i = g_texcache[i].chain)
        if (!memcmp(&g_texcache[i].key, key, sizeof *key))
            break;
    if (i >= 0 && (g_texcache[i].pitch != pitch || g_texcache[i].is_cube != is_cube)) {
        texcache_release(i);
        i = -1;
    }
    if (i >= 0) {
        s = &g_texcache[i];
        s->pal_addr = pal_addr;
        s->pal_entries = pal_entries;
        /* one content check per texture per frame; linear images also by samples at later uses in the frame */
        if (s->checked_in != R.frame || !s->content_valid) {
            uint32_t digest = texcache_digest(s, mu_tex_check(key->color, is_cube, 1));
            s->checked_in = R.frame;
            s->sampled = texcache_digest(s, MU_CHECK_SAMPLED);
            if (digest != s->content || !s->content_valid) {
                if (Opt.log_tex_changes && s->content_valid)
                    fprintf(stderr, "[tex] frame %u: %08X format %02X %ux%u changed\n", R.frame, key->addr, key->color,
                            key->w, key->h);
                texcache_refresh(s, digest);
            }
        } else if (mu_tex_check(key->color, is_cube, 0) == MU_CHECK_SAMPLED) {
            uint32_t sampled = texcache_digest(s, MU_CHECK_SAMPLED);
            if (sampled != s->sampled) {
                /* uploads run before the frame's draws: the draws so far keep the texture they bound */
                id<MTLTexture> fresh = texcache_new_texture(key, is_cube), old = s->tex;
                uint32_t content = s->content;
                if (fresh) {
                    s->tex = fresh;
                    texcache_refresh(s, texcache_digest(s, MU_CHECK_FULL));
                    if (s->content_valid) {
                        s->sampled = sampled;
                    } else {             /* not filled: keep the texture the frame already has */
                        s->tex = old;
                        s->content = content;
                        s->content_valid = 1;
                    }
                }
            }
        }
        if (s->used_in != R.frame) {
            s->used_in = R.frame;
            recency_remove(i);
            recency_push(i);
        }
        return s->tex;
    }
    /* a new entry: a free slot, else the least recently used */
    for (int k = 0; k < TEXCACHE_SLOTS && i < 0; k++) {
        int j = (g_tex_scan_from + k) % TEXCACHE_SLOTS;
        if (!g_texcache[j].occupied)
            i = j;
    }
    if (i < 0) {
        i = g_tex_oldest;
        texcache_release(i);
    }
    g_tex_scan_from = (i + 1) % TEXCACHE_SLOTS;
    s = &g_texcache[i];
    s->occupied = 1;
    s->key = *key;
    s->pitch = pitch;
    s->pal_addr = pal_addr;
    s->pal_entries = pal_entries;
    s->is_cube = is_cube;
    s->checked_in = s->used_in = R.frame;
    {
        int as_bc = tex_as_bc(key);
        s->tex = texcache_new_texture(key, is_cube);
        s->bytes = as_bc ? mu_tex_level_bytes(key->color, key->w, key->h) : (size_t)key->w * key->h * (key->sign ? 8 : 4);
        s->bytes += key->levels > 1 ? s->bytes / 3 : 0;
        s->bytes *= is_cube ? 6 : 1;
        if (Opt.log_creates)
            SAY("texture 0x%08X format 0x%02X %ux%u levels %u%s\n", key->addr, key->color, key->w, key->h, key->levels,
                is_cube ? " cube" : "");
    }
    s->chain = g_tex_heads[head];
    g_tex_heads[head] = i;
    recency_push(i);
    g_tex_resident += s->bytes;
    if (!s->tex) {
        Note.tex_failures++;
        texcache_release(i);
        return nil;
    }
    s->sampled = texcache_digest(s, MU_CHECK_SAMPLED);
    texcache_refresh(s, texcache_digest(s, mu_tex_check(key->color, is_cube, 1)));
    texcache_trim(i);
    return s->tex;
}

/* ======================================================================
 * Sampler and depth-stencil states
 * ====================================================================== */

/* NV2A address mode -> 0 repeat, 1 mirror, 2 clamp to edge (border clamps too; the shader
 * paints the border colour). */
static int wrap_class(uint32_t m)
{
    if (m == 2)
        return 1;
    return (m == 3 || m == 4 || m == 5) ? 2 : 0;
}

static id<MTLSamplerState> sampler_for(int wrap_u, int wrap_v, int mag_point, int min_point, int mipmapped, int aniso_log2)
{
    int idx = ((((wrap_u * 3 + wrap_v) * 2 + mag_point) * 2 + min_point) * 2 + mipmapped) * 5 + aniso_log2;
    if (!R.samplers[idx]) {
        static const MTLSamplerAddressMode modes[3] = { MTLSamplerAddressModeRepeat, MTLSamplerAddressModeMirrorRepeat,
                                                         MTLSamplerAddressModeClampToEdge };
        MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
        d.sAddressMode = modes[wrap_u];
        d.tAddressMode = modes[wrap_v];
        d.rAddressMode = MTLSamplerAddressModeRepeat;
        d.magFilter = mag_point ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
        d.minFilter = min_point ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
        d.mipFilter = mipmapped ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNotMipmapped;
        d.maxAnisotropy = (NSUInteger)1 << aniso_log2;
        R.samplers[idx] = [R.dev newSamplerStateWithDescriptor:d];
    }
    return R.samplers[idx];
}

/* NV2A compare enum (GL_NEVER 0x200 .. GL_ALWAYS 0x207) -> Metal (same order). */
static MTLCompareFunction compare_of(uint32_t v, MTLCompareFunction otherwise)
{
    if (v < 0x200 || v > 0x207)
        return otherwise;
    return (MTLCompareFunction)(v - 0x200);
}

static MTLStencilOperation nv2a_stencil_to_mtl(uint32_t v)
{
    if (v == 0)
        return Opt.stencil_op_zero ? MTLStencilOperationZero : MTLStencilOperationKeep;
    if (v == 0x1E01) return MTLStencilOperationReplace;
    if (v == 0x1E02) return MTLStencilOperationIncrementClamp;
    if (v == 0x1E03) return MTLStencilOperationDecrementClamp;
    if (v == 0x150A) return MTLStencilOperationInvert;
    if (v == 0x8507) return MTLStencilOperationIncrementWrap;
    if (v == 0x8508) return MTLStencilOperationDecrementWrap;
    return MTLStencilOperationKeep;
}

/* Depth-stencil states by key; the table doubles when half full, so a busy title never
 * re-creates states. */
static struct {
    uint64_t *keys;
    __strong id<MTLDepthStencilState> *states;
    uint32_t size, used;
} DsCache;

static void dscache_put(uint64_t key, id<MTLDepthStencilState> st);

static void dscache_grow(void)
{
    uint64_t *old_keys = DsCache.keys;
    __strong id<MTLDepthStencilState> *old_states = DsCache.states;
    uint32_t old_size = DsCache.size;
    DsCache.size = old_size ? old_size * 2 : 256;
    DsCache.keys = calloc(DsCache.size, sizeof *DsCache.keys);
    DsCache.states = (__strong id<MTLDepthStencilState> *)calloc(DsCache.size, sizeof(id));
    DsCache.used = 0;
    for (uint32_t i = 0; i < old_size; i++)
        if (old_states[i]) {
            dscache_put(old_keys[i], old_states[i]);
            old_states[i] = nil;
        }
    free(old_keys);
    free(old_states);
}

static uint32_t dscache_home(uint64_t key) { return (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 32) & (DsCache.size - 1); }

static void dscache_put(uint64_t key, id<MTLDepthStencilState> st)
{
    uint32_t i;
    if (2 * (DsCache.used + 1) > DsCache.size)
        dscache_grow();
    for (i = dscache_home(key); DsCache.states[i]; i = (i + 1) & (DsCache.size - 1))
        ;
    DsCache.keys[i] = key;
    DsCache.states[i] = st;
    DsCache.used++;
}

static id<MTLDepthStencilState> depth_stencil_for(const uint32_t *regs)
{
    int test = regs[0x30C / 4] != 0, write = test && regs[0x35C / 4] != 0, stencil = regs[0x32C / 4] != 0;
    MTLCompareFunction zf = compare_of(regs[0x354 / 4], MTLCompareFunctionLessEqual);
    uint64_t key = (uint64_t)test | (uint64_t)write << 1 | (uint64_t)zf << 2;
    MTLDepthStencilDescriptor *d;
    id<MTLDepthStencilState> st;
    if (stencil)
        key |= 1ull << 5 | (uint64_t)compare_of(regs[0x364 / 4], MTLCompareFunctionAlways) << 6 |
               (uint64_t)(regs[0x36C / 4] & 0xFF) << 9 | (uint64_t)(regs[0x360 / 4] & 0xFF) << 17 |
               (uint64_t)nv2a_stencil_to_mtl(regs[0x370 / 4]) << 25 | (uint64_t)nv2a_stencil_to_mtl(regs[0x374 / 4]) << 29 |
               (uint64_t)nv2a_stencil_to_mtl(regs[0x378 / 4]) << 33;
    if (DsCache.size)
        for (uint32_t i = dscache_home(key); DsCache.states[i]; i = (i + 1) & (DsCache.size - 1))
            if (DsCache.keys[i] == key)
                return DsCache.states[i];
    d = [MTLDepthStencilDescriptor new];
    d.depthCompareFunction = test ? zf : MTLCompareFunctionAlways;
    d.depthWriteEnabled = write;
    if (stencil) {
        MTLStencilDescriptor *sd = [MTLStencilDescriptor new];
        sd.stencilCompareFunction = compare_of(regs[0x364 / 4], MTLCompareFunctionAlways);
        sd.readMask = regs[0x36C / 4] & 0xFF;
        sd.writeMask = regs[0x360 / 4] & 0xFF;
        sd.stencilFailureOperation = nv2a_stencil_to_mtl(regs[0x370 / 4]);
        sd.depthFailureOperation = nv2a_stencil_to_mtl(regs[0x374 / 4]);
        sd.depthStencilPassOperation = nv2a_stencil_to_mtl(regs[0x378 / 4]);
        d.frontFaceStencil = d.backFaceStencil = sd;
    }
    st = [R.dev newDepthStencilStateWithDescriptor:d];
    if (st)
        dscache_put(key, st);
    return st;
}

/* ======================================================================
 * Render passes
 * ====================================================================== */

static int pass_traced(void)
{
    return Opt.pass_trace_from >= 0 &&
           (R.frame == (uint32_t)Opt.pass_trace_from || R.frame == (uint32_t)Opt.pass_trace_from + 1);
}

static void count_pass(int ti, int di)
{
    const RenderTarget *t = &g_targets[ti];
    double px = (double)t->store_w * t->store_h, bytes = px * (di >= 0 ? 9 : 4) / 1048576.0;
    Stat.passes++;
    Stat.depthless += di < 0;
    Stat.load_mb += bytes;
    Stat.store_mb += bytes;
    if (pass_traced())
        fprintf(stderr, "[pass] f%u surf %08X %ux%u -> %ux%u depth %08X %ux%u\n", R.frame, t->addr, t->title_w,
                t->title_h, t->store_w, t->store_h, di >= 0 ? g_depths[di].addr : 0, di >= 0 ? g_depths[di].store_w : 0,
                di >= 0 ? g_depths[di].store_h : 0);
}

static void forget_bound_state(void)
{
    Enc.pso = Enc.dss = NULL;
    Enc.cull = Enc.winding = -1;
    Enc.stencil_ref = 0xFFFFFFFFu;
    Enc.bias[0] = Enc.bias[1] = NAN;
    Enc.blend_rgba[0] = NAN;
    Enc.scissor_known = 0;
    Enc.vparams_known = Enc.fparams_known = Enc.fxparams_known = Enc.fogparams_known = 0;
    memset(Enc.bound_tex, 0, sizeof Enc.bound_tex);
    memset(Enc.bound_sampler, 0, sizeof Enc.bound_sampler);
    Enc.const_buf = NULL;
}

/* The render pass for target ti and depth buffer di; a new one when either differs from the
 * open pass or when `clears` asks for load-action clears (0x1 depth, 0x2 stencil, 0xF0 colour). */
static void open_target_pass(int ti, int di, uint32_t clears, MTLClearColor colour, double depth, uint32_t stencil)
{
    RenderTarget *t = &g_targets[ti];
    MTLRenderPassDescriptor *desc = R.pass_desc;
    MTLRenderPassColorAttachmentDescriptor *ca = desc.colorAttachments[0];
    if (Enc.enc && Enc.target == ti && Enc.depth == di && !clears)
        return;
    if (Enc.enc) {
        int ended = Enc.target;
        close_render();
        if (Opt.early_cubes && ended >= 0 && ended != ti)
            refresh_faces_from(ended);
    }
    close_blit();
    ca.texture = t->tex;
    ca.loadAction = (clears & 0xF0) ? MTLLoadActionClear : MTLLoadActionLoad;
    ca.clearColor = colour;
    ca.storeAction = MTLStoreActionStore;
    if (di >= 0) {
        MTLRenderPassDepthAttachmentDescriptor *za = desc.depthAttachment;
        MTLRenderPassStencilAttachmentDescriptor *sa = desc.stencilAttachment;
        za.texture = sa.texture = g_depths[di].tex;
        za.loadAction = (clears & 1) ? MTLLoadActionClear : MTLLoadActionLoad;
        sa.loadAction = (clears & 2) ? MTLLoadActionClear : MTLLoadActionLoad;
        za.storeAction = sa.storeAction = MTLStoreActionStore;
        za.clearDepth = depth;
        sa.clearStencil = stencil;
    } else {
        desc.depthAttachment.texture = nil;
        desc.stencilAttachment.texture = nil;
    }
    Enc.enc = [R.cb renderCommandEncoderWithDescriptor:desc];
    Enc.target = ti;
    Enc.depth = di;
    [Enc.enc setDepthClipMode:MTLDepthClipModeClamp];     /* the NV2A clamps depth instead of clipping */
    [Enc.enc setViewport:(MTLViewport){ 0, 0, t->store_w, t->store_h, 0, 1 }];
    forget_bound_state();
    count_pass(ti, di);
}

/* ======================================================================
 * Draw: register helpers and state mapping
 * ====================================================================== */

static float byte_unit(uint32_t v, int shift) { return (float)((v >> shift) & 0xFF) / 255.0f; }

/* 0xAARRGGBB -> rgba */
static void argb_to_rgba(float *out, uint32_t v)
{
    out[0] = byte_unit(v, 16);
    out[1] = byte_unit(v, 8);
    out[2] = byte_unit(v, 0);
    out[3] = byte_unit(v, 24);
}

static float reg_float(const uint32_t *regs, uint32_t method)
{
    float f;
    memcpy(&f, &regs[method / 4], 4);
    return f;
}

static MTLBlendFactor nv2a_blend_to_mtl(uint32_t v)
{
    static const struct { uint32_t gl; MTLBlendFactor mtl; } table[] = {
        { 0, MTLBlendFactorZero },
        { 1, MTLBlendFactorOne },
        { 0x300, MTLBlendFactorSourceColor },
        { 0x301, MTLBlendFactorOneMinusSourceColor },
        { 0x302, MTLBlendFactorSourceAlpha },
        { 0x303, MTLBlendFactorOneMinusSourceAlpha },
        { 0x304, MTLBlendFactorDestinationAlpha },
        { 0x305, MTLBlendFactorOneMinusDestinationAlpha },
        { 0x306, MTLBlendFactorDestinationColor },
        { 0x307, MTLBlendFactorOneMinusDestinationColor },
        { 0x308, MTLBlendFactorSourceAlphaSaturated },
        { 0x8001, MTLBlendFactorBlendColor },
        { 0x8002, MTLBlendFactorOneMinusBlendColor },
        { 0x8003, MTLBlendFactorBlendAlpha },
        { 0x8004, MTLBlendFactorOneMinusBlendAlpha },
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
        if (table[i].gl == v)
            return table[i].mtl;
    return MTLBlendFactorOne;
}

static MTLBlendOperation nv2a_blend_eq_to_mtl(uint32_t v)
{
    if (v == 0x800A) return MTLBlendOperationSubtract;
    if (v == 0x800B) return MTLBlendOperationReverseSubtract;
    if (v == 0x8007) return MTLBlendOperationMin;
    if (v == 0x8008) return MTLBlendOperationMax;
    return MTLBlendOperationAdd;    /* FUNC_ADD and anything else (signed adds included) */
}

/* ======================================================================
 * Draw: texture stages
 * ====================================================================== */

typedef struct {
    id<MTLTexture> tex[4];
    id<MTLSamplerState> sampler[4];
    int self_sample[4];                 /* samples the target it draws into: gets the copy */
    int src_target[4];                  /* the render target a 2D stage samples, -1 none */
    int no_alpha[4];                    /* a render target read through a format without alpha */
    unsigned sign[4];                   /* SET_TEXTURE_FILTER >> 28 where the upload made those channels signed */
} StageSet;

/* A render target read through a format without alpha reads alpha 1 (mu_tex_no_alpha): a view of it with alpha
 * swizzled to one, made at its first such read in a frame. A view holds its parent texture, so the cache is emptied at
 * every flip (opaque_views_forget): kept, it held up to 16 retired targets' textures alive (the weak key never cleared). */
static struct {
    __weak id<MTLTexture> src;
    __strong id<MTLTexture> view;
} g_opaque[16];

static void opaque_views_forget(void)
{
    for (int i = 0; i < 16; i++) {
        g_opaque[i].src = nil;
        g_opaque[i].view = nil;
    }
}

volatile int nv2a_mtl_quad_clamp;      /* mtl_renderer.h */

/* nv2a_mtl_quad_clamp's screen quad (see mtl_renderer.h). */
static int screen_quad_uv(const Nv2aRawBatch *b)
{
    const uint32_t *regs = b->regs;
    uint32_t n = b->vertex_count;
    float uv[12];
    if (regs[0x30C / 4] || n < 3 || n > 6)
        return 0;
    for (int a = 1; a < 16; a++) {
        if (!((b->attr_present >> a) & 1))
            continue;
        if ((b->attr_direct >> a) & 1) {
            if (b->direct[a].type != 2 || b->direct[a].size != 2)
                continue;
            for (uint32_t i = 0; i < n; i++)
                memcpy(&uv[2 * i], b->direct[a].ptr + (size_t)i * b->direct[a].stride, 8);
        } else {
            uint32_t f = regs[0x1760 / 4 + a];        /* SET_VERTEX_DATA_ARRAY_FORMAT: type, size */
            if ((f & 0xF) != 2 || ((f >> 4) & 0xF) != 2 || !b->attrs)
                continue;
            for (uint32_t i = 0; i < n; i++)
                memcpy(&uv[2 * i], &b->attrs[((size_t)i * 16 + (size_t)a) * 4], 8);
        }
        if (mu_unit_span_uv(uv, n))
            return 1;
    }
    return 0;
}

static id<MTLTexture> opaque_view(id<MTLTexture> src)
{
    static unsigned next;
    int free_slot = -1;
    id<MTLTexture> v;
    for (int i = 0; i < 16; i++) {
        id<MTLTexture> s = g_opaque[i].src;
        if (s == src)
            return g_opaque[i].view;
        if (!s && free_slot < 0)
            free_slot = i;
    }
    v = [src newTextureViewWithPixelFormat:src.pixelFormat textureType:MTLTextureType2D levels:NSMakeRange(0, 1)
                                    slices:NSMakeRange(0, 1)
                                   swizzle:MTLTextureSwizzleChannelsMake(MTLTextureSwizzleRed, MTLTextureSwizzleGreen,
                                                                         MTLTextureSwizzleBlue, MTLTextureSwizzleOne)];
    if (!v)
        return src;
    if (free_slot < 0)
        free_slot = (int)(next++ % 16u);
    g_opaque[free_slot].src = src;
    g_opaque[free_slot].view = v;
    return v;
}

static id<MTLSamplerState> plain_sampler(void) { return sampler_for(0, 0, 0, 0, 0, 0); }

static void note_border(int t, uint32_t axes, uint32_t colour)
{
    if (Note.border_count >= 16)
        return;
    for (int k = 0; k < Note.border_count; k++)
        if (Note.border[k][0] == (uint32_t)t && Note.border[k][1] == axes && Note.border[k][2] == colour)
            return;
    Note.border[Note.border_count][0] = (uint32_t)t;
    Note.border[Note.border_count][1] = axes;
    Note.border[Note.border_count][2] = colour;
    Note.border_count++;
}

/* The signed channels (SET_TEXTURE_FILTER bits 28..31: A, R, G, B) a texture is uploaded with (RGBA16Float). Not for
 * DXT (kept compressed with the title's mips) or images over 2048 x 1024 (the staging limit): those read unsigned. */
static void note_sign_ignored(const char *why, uint32_t color, uint32_t w, uint32_t h, uint32_t filter)
{
    static int said;
    if (said < 8) {                          /* the first few: none in HP1's replays (play5, play6; PORTING 3w) */
        said++;
        SAY("signed channels 0x%X of a %ux%u format 0x%02X texture read unsigned: %s\n", filter >> 28, w, h, color,
            why);
    }
}

static unsigned tex_sign(uint32_t color, uint32_t w, uint32_t h, uint32_t filter)
{
    if (filter >> 28 && (mu_tex_dxt_block(color) || (size_t)w * h > 2048u * 1024u))
        note_sign_ignored(mu_tex_dxt_block(color) ? "DXT" : "over 2048x1024", color, w, h, filter);
    if (mu_tex_dxt_block(color) || (size_t)w * h > 2048u * 1024u)
        return 0;
    return filter >> 28;
}

/* Texture stage t of a draw: find or upload its texture, pick its sampler, and fill its
 * coordinate scale and border entries of the pixel parameters. */
static void prepare_stage(const Nv2aRawBatch *b, const XlCombState *cs, int t, int draw_target, XlPixelParams *pp,
                          StageSet *set)
{
    const uint32_t *regs = b->regs;
    const uint32_t *st = &regs[(0x1B00u + 0x40u * (uint32_t)t) / 4];   /* the stage's register block */
    uint32_t fmt = st[1], addr_mode = st[2], filter = st[5], color = (fmt >> 8) & 0xFF;
    int kind = xl_stage_kind(cs, t);
    int linear, from_target = 0, levels = 1;
    uint32_t w, h, pitch = 0;
    id<MTLTexture> tex = nil;
    id<MTLTexture> blank;

    pp->coord[t][0] = pp->coord[t][1] = 1.0f;
    pp->coord[t][2] = pp->coord[t][3] = 0.0f;
    set->tex[t] = nil;
    set->sampler[t] = nil;
    set->self_sample[t] = 0;
    set->src_target[t] = -1;
    set->no_alpha[t] = 0;
    set->sign[t] = 0;
    if (Opt.probe)
        Note.modes_seen[t] |= 1u << xl_stage_mode(cs, t);
    if (kind == XL_SAMPLE_NONE)
        return;
    blank = kind == XL_SAMPLE_CUBE ? R.blankcube : R.blank2d;
    if (!((st[3] >> 30) & 1) || !st[0]) {           /* CONTROL0 enable bit, OFFSET */
        set->tex[t] = blank;
        set->sampler[t] = plain_sampler();
        return;
    }
    linear = mu_tex_is_linear(color);
    if (linear) {
        w = st[7] >> 16;
        h = st[7] & 0xFFFF;
        pitch = st[4] >> 16;
    } else {
        w = 1u << ((fmt >> 20) & 0xF);
        h = 1u << ((fmt >> 24) & 0xF);
    }
    if (!w || !h || w > 4096 || h > 4096) {
        set->tex[t] = blank;
        set->sampler[t] = plain_sampler();
        return;
    }
    if (linear) {                                    /* coordinates come in texels */
        pp->coord[t][0] = 1.0f / (float)w;
        pp->coord[t][1] = 1.0f / (float)h;
    }
    if (kind == XL_SAMPLE_2D) {
        int ti = mu_tex_never_target(color) ? -1 : target_lookup(b->tex_va[t]);   /* P8 / DXT: the guest bytes */
        if (ti >= 0) {
            const RenderTarget *rt = &g_targets[ti];
            float logical_w = (float)rt->title_w / (float)rt->aa_x, logical_h = (float)rt->title_h / (float)rt->aa_y;
            from_target = 1;
            set->src_target[t] = ti;
            set->no_alpha[t] = Opt.no_alpha_one && mu_tex_no_alpha(color);
            /* the title samples a sub-rectangle of a larger target */
            if ((float)w < logical_w)
                pp->coord[t][0] *= (float)w / logical_w;
            if ((float)h < logical_h)
                pp->coord[t][1] *= (float)h / logical_h;
            if (ti == draw_target) {
                if (!xl_stage_read(cs, t)) {
                    set->tex[t] = R.blank2d;
                    set->sampler[t] = plain_sampler();
                    return;
                }
                set->self_sample[t] = 1;             /* filled with the copy after all stages */
            } else {
                tex = rt->tex;
            }
            if (filter >> 28)                        /* after the no-reader return: only stages that sample */
                note_sign_ignored("a render target", color, w, h, filter);
        } else {
            uint32_t pal = st[8];
            TexKey key;
            if (!linear && Opt.mip_chains)
                levels = (int)mu_tex_levels(w, h, (fmt >> 16) & 0xF);
            key = (TexKey){ b->tex_va[t], color, w, h, 0, (uint32_t)levels, tex_sign(color, w, h, filter) };
            set->sign[t] = key.sign;
            tex = texcache_lookup(&key, pitch, (pal & ~0x3Fu) ? b->pal_va[t] : 0, 256u >> ((pal >> 2) & 3), 0);
        }
        if (!from_target && !tex)
            tex = R.blank2d;
        pp->coord[t][2] = (addr_mode & 0xF) == 4 ? 1.0f : 0.0f;
        pp->coord[t][3] = ((addr_mode >> 8) & 0xF) == 4 ? 1.0f : 0.0f;
        if (pp->coord[t][2] != 0 || pp->coord[t][3] != 0) {
            argb_to_rgba(pp->edge[t], st[9]);
            note_border(t, (pp->coord[t][2] != 0 ? 1u : 0u) | (pp->coord[t][3] != 0 ? 2u : 0u), st[9]);
        }
    } else {
        if (Opt.cube_maps && nv2a_vk_cube_maps && (fmt & 4)) {
            uint32_t face_bytes = (uint32_t)mu_tex_face_stride(color, w, h, (fmt >> 16) & 0xF);
            tex = mu_tex_never_target(color) ? nil : cube_from_targets(b->tex_va[t], w, h, face_bytes);
            if (tex) {
                from_target = 1;
                if (filter >> 28)
                    note_sign_ignored("cube faces from render targets", color, w, h, filter);
            } else if (w == h) {                     /* Metal cubes are square */
                uint32_t pal = st[8];
                TexKey key = { b->tex_va[t], color, w, h, face_bytes, 1, tex_sign(color, w, h, filter) };
                set->sign[t] = key.sign;
                tex = texcache_lookup(&key, 0, (pal & ~0x3Fu) ? b->pal_va[t] : 0, 256u >> ((pal >> 2) & 3), 1);
            }
        }
        if (!tex)
            tex = R.blankcube;
    }
    set->tex[t] = tex;
    {
        uint32_t min_field = (filter >> 16) & 0xFF;
        int mag_point = ((filter >> 24) & 0xF) == 1, min_point = min_field == 1;
        int title_filter = Opt.keep_title_filter && min_field <= 2 && !from_target && levels > 1;
        int aniso = 0;
        if (!mag_point && !min_point && !from_target && levels > 1) {
            int a = nv2a_vk_aniso;
            aniso = a >= 16 ? 4 : a >= 8 ? 3 : a >= 4 ? 2 : a >= 2 ? 1 : 0;
        }
        int wu = wrap_class(addr_mode & 0xF), wv = wrap_class((addr_mode >> 8) & 0xF);
        if (t == 0 && nv2a_mtl_quad_clamp && (addr_mode & 0xF) == 1 && ((addr_mode >> 8) & 0xF) == 1 &&
            kind == XL_SAMPLE_2D && screen_quad_uv(b)) {
            static int said;
            if (!said++)
                fprintf(stderr, "[metal] 2D screen quad: stage 0 WRAP sampled clamp-to-edge (game layer switch)\n");
            wu = wv = 2;
        }
        set->sampler[t] = sampler_for(wu, wv, mag_point, min_point, !title_filter, aniso);
    }
}

/* A copy of the draw's own target for the stages that sample it (Metal cannot sample an
 * attachment of the pass that writes it). Ends the open pass. */
static id<MTLTexture> self_sample_copy(int ti)
{
    const RenderTarget *t = &g_targets[ti];
    if (!R.self_copy || R.self_copy.width != t->store_w || R.self_copy.height != t->store_h)
        R.self_copy = new_texture(MTLPixelFormatBGRA8Unorm, t->store_w, t->store_h, MTLTextureUsageShaderRead);
    [frame_blit_encoder() copyFromTexture:t->tex toTexture:R.self_copy];
    close_blit();
    if (pass_traced())
        fprintf(stderr, "[pass] f%u feedback copy %08X %ux%u\n", R.frame, t->addr, t->store_w, t->store_h);
    return R.self_copy;
}

/* ======================================================================
 * NFSU2's speed blur (Settings > Motion Blur)
 *
 * At speed the title lays a 320x240 copy of its picture over the full-size picture with a
 * constant-alpha blend (source factor CONSTANT_ALPHA, destination ONE_MINUS_CONSTANT_ALPHA):
 * the composite. Motion Blur Off drops exactly that draw: into a target at least 640 wide,
 * sampling a 320x240 render target, with that blend. The small picture is still drawn, so
 * turning the row back on shows the blur at the next frame. The title's other uses of its
 * 320x240 targets (opaque 3D draws, an additive constant-alpha pass) do not match.
 * RECOMP_MTL_BLUR_LOG=1: the first composites, and every 300 frames how many frames had one
 * plus every draw from a 320x240 target into a 640-wide one, by target pair and blend.
 * ====================================================================== */

#define BLEND_CONSTANT_ALPHA           0x8003u
#define BLEND_ONE_MINUS_CONSTANT_ALPHA 0x8004u

volatile int nv2a_mtl_no_speed_blur;           /* 0 the title's blur (Original), 1 its composite dropped */

static struct {
    int log;                              /* -1 not read yet */
    uint32_t printed, seen_frame, frames, draws, dropped, window_start, alpha_lo, alpha_hi;
    struct { uint32_t dst, src, blend, draws; } pair[8];   /* this window, by target pair and blend */
    int npairs;
} Blur = { .log = -1 };

static int is_small_target(int ti)
{
    return ti >= 0 && g_targets[ti].title_w == 320 && g_targets[ti].title_h == 240;
}

static void blur_note_pair(const Nv2aRawBatch *b, int ti, int src_ti)
{
    uint32_t src = g_targets[src_ti].addr, dst = g_targets[ti].addr, blend = 0;
    int k;
    if (b->regs[0x304 / 4])
        blend = (b->regs[0x344 / 4] & 0xFFFFu) << 16 | (b->regs[0x348 / 4] & 0xFFFFu);
    for (k = 0; k < Blur.npairs; k++)
        if (Blur.pair[k].dst == dst && Blur.pair[k].src == src && Blur.pair[k].blend == blend)
            break;
    if (k == Blur.npairs && k < 8)
        Blur.pair[Blur.npairs++] = (typeof(Blur.pair[0])){ dst, src, blend, 0 };
    if (k < 8)
        Blur.pair[k].draws++;
}

static void blur_note_composite(const Nv2aRawBatch *b, int ti, int src_ti)
{
    if (Blur.seen_frame != R.frame) {
        Blur.frames++;
        Blur.seen_frame = R.frame;
    }
    Blur.draws++;
    Blur.dropped += nv2a_mtl_no_speed_blur != 0;
    {
        uint32_t a = b->regs[0x34C / 4] >> 24;
        Blur.alpha_lo = Blur.draws == 1 || a < Blur.alpha_lo ? a : Blur.alpha_lo;
        Blur.alpha_hi = Blur.draws == 1 || a > Blur.alpha_hi ? a : Blur.alpha_hi;
    }
    if (Blur.printed < 16) {
        Blur.printed++;
        fprintf(stderr, "[blur] frame %u: composite %08X %ux%u -> %08X %ux%u, constant alpha %u/255%s\n", R.frame,
                g_targets[src_ti].addr, g_targets[src_ti].title_w, g_targets[src_ti].title_h, g_targets[ti].addr,
                g_targets[ti].title_w, g_targets[ti].title_h, b->regs[0x34C / 4] >> 24,
                nv2a_mtl_no_speed_blur ? " (dropped)" : "");
    }
}

static void blur_window(void)
{
    if (Blur.log != 1 || R.frame - Blur.window_start < 300)
        return;
    fprintf(stderr, "[blur] frames %u-%u: %u with the composite (%u draws, %u dropped", Blur.window_start, R.frame - 1,
            Blur.frames, Blur.draws, Blur.dropped);
    if (Blur.draws)
        fprintf(stderr, ", constant alpha %u-%u", Blur.alpha_lo, Blur.alpha_hi);
    fprintf(stderr, ")");
    for (int k = 0; k < Blur.npairs; k++)
        fprintf(stderr, "; %08X<-%08X blend %08X x%u", Blur.pair[k].dst, Blur.pair[k].src, Blur.pair[k].blend,
                Blur.pair[k].draws);
    fprintf(stderr, "\n");
    Blur.window_start = R.frame;
    Blur.frames = Blur.draws = Blur.dropped = 0;
    Blur.npairs = 0;
}

/* The draw into target ti with these stages is the blur composite. */
static int speed_blur_composite(const Nv2aRawBatch *b, int ti, const StageSet *set)
{
    int src_ti = -1, hit;
    if (g_targets[ti].title_w < 640)
        return 0;
    for (int s = 0; s < 4 && src_ti < 0; s++)
        if (is_small_target(set->src_target[s]))
            src_ti = set->src_target[s];
    if (src_ti < 0)
        return 0;
    hit = b->regs[0x304 / 4] && (b->regs[0x344 / 4] & 0xFFFFu) == BLEND_CONSTANT_ALPHA &&
          (b->regs[0x348 / 4] & 0xFFFFu) == BLEND_ONE_MINUS_CONSTANT_ALPHA;
    if (Blur.log < 0)
        Blur.log = env_flag("RECOMP_MTL_BLUR_LOG", 0);
    if (Blur.log) {
        blur_note_pair(b, ti, src_ti);
        if (hit)
            blur_note_composite(b, ti, src_ti);
    }
    return hit;
}

/* ======================================================================
 * Draw: vertices
 * ====================================================================== */

/* How an attribute reaches the vertex shader. */
enum { FEED_CONSTANT, FEED_STORED, FEED_FLOAT4 };

/* Metal vertex format for an attribute as the title stored it; 0 = convert on the CPU. */
static uint8_t stored_format(uint32_t type, uint32_t size)
{
    static const uint8_t s1_fmt[4] = { MTLVertexFormatShortNormalized, MTLVertexFormatShort2Normalized,
                                       MTLVertexFormatShort3Normalized, MTLVertexFormatShort4Normalized };
    static const uint8_t f_fmt[4] = { MTLVertexFormatFloat, MTLVertexFormatFloat2, MTLVertexFormatFloat3,
                                      MTLVertexFormatFloat4 };
    static const uint8_t ub_fmt[4] = { MTLVertexFormatUCharNormalized, MTLVertexFormatUChar2Normalized,
                                       MTLVertexFormatUChar3Normalized, MTLVertexFormatUChar4Normalized };
    if (size < 1 || size > 4)
        return 0;
    if (type == 0)
        return size == 4 ? MTLVertexFormatUChar4Normalized_BGRA : 0;
    if (type == 1)
        return s1_fmt[size - 1];
    if (type == 2)
        return f_fmt[size - 1];
    if (type == 4)
        return ub_fmt[size - 1];
    return 0;                                        /* S32K: no scaled formats in Metal */
}

static void plan_attributes(const Nv2aRawBatch *b, uint8_t feed[16], uint8_t fmts[16])
{
    for (int a = 0; a < 16; a++) {
        uint16_t bit = (uint16_t)(1u << a);
        feed[a] = FEED_FLOAT4;
        fmts[a] = MTLVertexFormatFloat4;
        if (!(b->attr_present & bit)) {
            feed[a] = FEED_CONSTANT;
            fmts[a] = MP_FMT_CONSTANT;
        } else if (b->attr_direct & bit) {
            uint8_t f = stored_format(b->direct[a].type, b->direct[a].size);
            uint32_t stride = b->direct[a].stride;
            if (f && stride && stride % 4 == 0 && ((uintptr_t)b->direct[a].ptr & 3) == 0) {
                feed[a] = FEED_STORED;
                fmts[a] = f;
            }
        }
    }
}

static struct {
    uint32_t gen, serial;
    __strong id<MTLBuffer> buf;
    NSUInteger off;
} g_absent;                              /* the absent attributes' values, staged per change */

/* Stage the draw's vertex data and bind all 16 vertex buffers. 0 = out of staging memory. */
static int stage_vertices(id<MTLRenderCommandEncoder> e, const Nv2aRawBatch *b, const uint8_t feed[16])
{
    typedef struct {
        uintptr_t first, end;
        NSUInteger at;
        __unsafe_unretained id<MTLBuffer> buf;
    } Span;
    __unsafe_unretained id<MTLBuffer> bufs[16];
    NSUInteger offs[16], strides[16];
    Span span[16];
    int nspan = 0, packed[16], npacked = 0;
    uint32_t count = b->vertex_count;

    /* absent attributes: one 16 x float4 block per command buffer and change, constant step */
    if (g_absent.gen != b->attr_const_gen || g_absent.serial != R.cb_serial || !g_absent.buf) {
        id<MTLBuffer> buf;
        NSUInteger off;
        float *dst = stage_bytes(sizeof b->attr_const, 16, &buf, &off);
        if (!dst)
            return 0;
        memcpy(dst, b->attr_const, sizeof b->attr_const);
        g_absent.buf = buf;
        g_absent.off = off;
        g_absent.gen = b->attr_const_gen;
        g_absent.serial = R.cb_serial;
    }
    /* stored attributes: their byte spans, sorted by start, overlapping ones merged
     * (interleaved arrays become one span), each staged once */
    for (int a = 0; a < 16; a++) {
        Span s;
        int k;
        if (feed[a] == FEED_FLOAT4)
            packed[npacked++] = a;
        if (feed[a] != FEED_STORED)
            continue;
        s.first = (uintptr_t)b->direct[a].ptr;
        s.end = s.first + (uintptr_t)(count - 1) * b->direct[a].stride + mu_attr_span(b->direct[a].type, b->direct[a].size);
        for (k = nspan; k > 0 && span[k - 1].first > s.first; k--)
            span[k] = span[k - 1];
        span[k] = s;
        nspan++;
    }
    if (nspan) {
        int merged = 1;
        for (int k = 1; k < nspan; k++) {
            Span *last = &span[merged - 1];
            if (span[k].first <= last->end)
                last->end = span[k].end > last->end ? span[k].end : last->end;
            else
                span[merged++] = span[k];
        }
        nspan = merged;
    }
    for (int k = 0; k < nspan; k++) {
        id<MTLBuffer> buf;
        uint8_t *dst = stage_bytes(span[k].end - span[k].first, 16, &buf, &span[k].at);
        if (!dst)
            return 0;
        memcpy(dst, (const void *)span[k].first, span[k].end - span[k].first);
        span[k].buf = buf;
    }
    for (int a = 0; a < 16; a++) {
        if (feed[a] == FEED_CONSTANT) {
            bufs[a] = g_absent.buf;
            offs[a] = g_absent.off + 16u * (NSUInteger)a;
            strides[a] = MTLAttributeStrideStatic;
        } else if (feed[a] == FEED_STORED) {
            uintptr_t p = (uintptr_t)b->direct[a].ptr;
            int k = 0;
            while (k < nspan - 1 && !(p >= span[k].first && p < span[k].end))
                k++;
            bufs[a] = span[k].buf;
            offs[a] = span[k].at + (p - span[k].first);
            strides[a] = b->direct[a].stride;
        }
    }
    /* converted attributes: interleaved float4 per vertex */
    if (npacked) {
        id<MTLBuffer> buf;
        NSUInteger off;
        size_t row_bytes = 16u * (size_t)npacked;
        float *dst = stage_bytes(row_bytes * count, 16, &buf, &off);
        if (!dst)
            return 0;
        for (uint32_t v = 0; v < count; v++)
            for (int k = 0; k < npacked; k++) {
                int a = packed[k];
                float *o = dst + ((size_t)v * npacked + k) * 4;
                if (b->attr_direct & (1u << a))
                    mu_attr_value(b->direct[a].ptr + (size_t)v * b->direct[a].stride, b->direct[a].type,
                                  b->direct[a].size, o);
                else
                    memcpy(o, b->attrs + ((size_t)v * NV2A_RAW_ATTRS + a) * 4, 16);
            }
        for (int k = 0; k < npacked; k++) {
            bufs[packed[k]] = buf;
            offs[packed[k]] = off + 16u * (NSUInteger)k;
            strides[packed[k]] = row_bytes;
        }
    }
    [e setVertexBuffers:bufs offsets:offs attributeStrides:strides withRange:NSMakeRange(0, 16)];
    return 1;
}

/* ======================================================================
 * Draw: instancing (repeated draws that differ only in their constants)
 * ====================================================================== */

#define MAX_INSTANCES 16
#define CONST_BYTES (192 * 16)

static struct {
    int active;                          /* a draw is held */
    Nv2aRawBatch batch;                  /* its description (pointers compared, not followed) */
    uint32_t *indices;                   /* its index list, copied */
    size_t index_cap;
    uint32_t regs[0x2000 / 4];           /* the register file at the hold */
    uint32_t serial;                     /* command buffer it was encoded in */
    int count;                           /* instances so far */
    id<MTLBuffer> const_buf;             /* MAX_INSTANCES x 192 constants, contiguous */
    NSUInteger const_off;
    uint8_t *const_cpu;
    id<MTLBuffer> index_buf;
    NSUInteger index_off;
    uint32_t index_count;
    int wide, prim;
} Held;

/* Registers whose writes do not change what a draw renders (cursor and upload methods,
 * inline vertex data, semaphores): skipped when comparing register files. */
static int method_ignored(uint32_t m)
{
    return m == 0x100 || m == 0x17FC || (m >= 0x1800 && m <= 0x181F) || m == 0x1D6C || m == 0x1D70 || m == 0x1E9C ||
           m == 0x1EA4 || (m >= 0xB00 && m <= 0xBFF);
}

/* Look at the executor's dirty marks (one per 64-byte block) and clear them: 1 when a
 * register outside the ignored set holds another value than at the hold. */
static int regs_moved_since_hold(const uint32_t *regs)
{
    uint8_t *dirty = nv2a_pb_reg_dirty();
    int moved = 0;
    for (uint32_t blk = 0; blk < 0x2000 / 64; blk++) {
        if (!dirty[blk])
            continue;
        dirty[blk] = 0;
        if (!Held.active || moved)
            continue;
        for (uint32_t w = blk * 16; w < blk * 16 + 16; w++)
            if (!method_ignored(w * 4) && regs[w] != Held.regs[w]) {
                moved = 1;
                break;
            }
    }
    return moved;
}

static int same_draw_as_held(const Nv2aRawBatch *b)
{
    const Nv2aRawBatch *h = &Held.batch;
    if (b->prim != h->prim || b->vertex_count != h->vertex_count || b->index_count != h->index_count ||
        b->attr_present != h->attr_present || b->attr_direct != h->attr_direct || b->vp_prog_gen != h->vp_prog_gen ||
        b->vp_start != h->vp_start || b->attr_const_gen != h->attr_const_gen || b->vtx_epoch != h->vtx_epoch ||
        b->color_va != h->color_va || b->zeta_va != h->zeta_va || b->aa_sx != h->aa_sx || b->aa_sy != h->aa_sy ||
        b->xform != h->xform || memcmp(b->tex_va, h->tex_va, sizeof b->tex_va) ||
        memcmp(b->pal_va, h->pal_va, sizeof b->pal_va) || memcmp(&b->surface, &h->surface, sizeof b->surface))
        return 0;
    for (int a = 0; a < 16; a++)
        if ((b->attr_present >> a) & 1)
            if (b->direct[a].ptr != h->direct[a].ptr || b->direct[a].type != h->direct[a].type ||
                b->direct[a].size != h->direct[a].size || b->direct[a].stride != h->direct[a].stride)
                return 0;
    return !memcmp(b->indices, Held.indices, (size_t)b->index_count * 4);
}

static const MTLPrimitiveType kMetalPrim[] = { MTLPrimitiveTypeTriangle, MTLPrimitiveTypePoint, MTLPrimitiveTypeLine,
                                               MTLPrimitiveTypeLineStrip, MTLPrimitiveTypeTriangle,
                                               MTLPrimitiveTypeTriangleStrip };

/* Issue the held draw with all its instances. */
static void release_held(void)
{
    id<MTLRenderCommandEncoder> e = Enc.enc;
    if (!Held.active)
        return;
    Held.active = 0;
    if (!e || Held.serial != R.cb_serial)
        return;                          /* cannot happen: everything that ends the pass releases first */
    [e setVertexBuffer:Held.const_buf offset:Held.const_off atIndex:17];
    Enc.const_buf = (__bridge void *)Held.const_buf;
    Enc.const_off = Held.const_off;
    [e drawIndexedPrimitives:kMetalPrim[Held.prim] indexCount:Held.index_count
                   indexType:Held.wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                 indexBuffer:Held.index_buf indexBufferOffset:Held.index_off
               instanceCount:(NSUInteger)Held.count];
    Stat.calls++;
    Stat.appended += (uint32_t)Held.count - 1;
}

/* The held draw's constants are the last thing staged and one more set fits right after
 * them: an appended instance only extends them. */
static int held_can_grow(void)
{
    FrameSlot *fs = &R.slot[R.cur];
    size_t end = Held.const_off + (size_t)Held.count * CONST_BYTES;
    return fs->cur == Held.const_buf && fs->used == end && end + CONST_BYTES <= fs->size;
}

/* Commit what the frame has so far, wait for the GPU, and start the staging arena over
 * (staging overflow with no spare buffer ready). Never inside a draw's pass. */
static void flush_and_wait(void)
{
    FrameSlot *fs = &R.slot[R.cur];
    id<MTLCommandBuffer> up = R.upload, cb = R.cb;
    release_held();
    close_render();
    close_blit();
    if (up) {
        close_upload_blit();
        submit(up, 0, 0);
        R.upload = nil;
    }
    submit(cb, 0, 1);
    [cb waitUntilCompleted];
    if (up)
        [up waitUntilCompleted];
    for (int i = 0; i < fs->nborrowed; i++) {
        spares_give_back(fs->borrowed[i]);
        fs->borrowed[i] = nil;
    }
    fs->nborrowed = 0;
    fs->cur = fs->home;
    fs->cpu = fs->home.contents;
    fs->size = ARENA_BYTES;
    fs->used = 0;
    R.cb = [R.queue commandBuffer];
    R.cb_serial++;
}

/* Upper bound of the staging bytes a draw uses once its pass is open. */
static size_t draw_staging_bound(const Nv2aRawBatch *b, const uint8_t feed[16], uint32_t nidx)
{
    size_t n = sizeof b->attr_const + CONST_BYTES + (size_t)nidx * 4 + 2048;   /* + alignment slack */
    int packed = 0;
    for (int a = 0; a < 16; a++) {
        if (feed[a] == FEED_FLOAT4)
            packed++;
        else if (feed[a] == FEED_STORED)
            n += (size_t)(b->vertex_count - 1) * b->direct[a].stride +
                 mu_attr_span(b->direct[a].type, b->direct[a].size) + 16;
    }
    return n + (size_t)packed * 16 * b->vertex_count;
}

static int instancing_now(void)
{
    return Opt.instancing == 1 || (Opt.instancing == 2 && (R.frame & 1));
}

/* A draw that can join instancing: vertex program, every present attribute fetched as stored,
 * and no stage sampling the target it draws into (that needs a copy before each draw). */
static int can_instance(const Nv2aRawBatch *b, const uint8_t feed[16], int samples_own_target)
{
    if (!instancing_now() || b->xform != 2 || samples_own_target)
        return 0;
    for (int a = 0; a < 16; a++)
        if (((b->attr_present >> a) & 1) && feed[a] != FEED_STORED)
            return 0;
    return 1;
}

/* ======================================================================
 * Draw
 * ====================================================================== */

/* First-time notes of state the renderer does not emulate (printed at the flip). */
static void note_unemulated(const uint32_t *regs)
{
    if (regs[0x2A4 / 4] && Note.fog_count < 8) {
        uint32_t f[4] = { regs[0x29C / 4], regs[0x2A0 / 4], regs[0x9C0 / 4], regs[0x9C4 / 4] };
        int seen = 0;
        for (int i = 0; i < Note.fog_count && !seen; i++)
            seen = !memcmp(Note.fog[i], f, sizeof f);
        if (!seen)
            memcpy(Note.fog[Note.fog_count++], f, sizeof f);
    }
    if (!Note.wbuf && ((regs[0x290 / 4] >> 16) & 1)) {
        Note.wbuf = 1;
        Note.wbuf_ctl = regs[0x290 / 4];
    }
}

/* RECOMP_MTL_BUMP_LOG=1 (dev): the full state of each new draw set-up that has a bump-environment, BRDF or dot-product
 * stage, or that samples the target the last such draw wrote (at most 48 set-ups): per stage the format, address,
 * control, filter, size, bump matrix / scale / offset, target; the combiners, the texgen and texture matrix words. */
static void log_bump_draw(const Nv2aRawBatch *b, const XlCombState *cs)
{
    static uint64_t seen[48];
    static int nseen;
    static uint32_t bump_surf;           /* the target the last bump draw wrote: its readers are logged too */
    const uint32_t *regs = b->regs;
    uint64_t key = 1469598103934665603ull;
    int any = 0, reads = 0;
    for (int t = 0; t < 4; t++) {
        unsigned m = xl_stage_mode(cs, t);
        any |= (m >= 6 && m <= 14) || m == 17 || m == 18;
        reads |= m && bump_surf && b->tex_va[t] == bump_surf;
    }
    if (any)
        bump_surf = b->color_va;
    any |= reads;
    if (!any || nseen >= 48)
        return;
    for (int i = 0; i < XL_CS_COUNT; i++)
        key = (key ^ cs->w[i]) * 1099511628211ull;
    for (int t = 0; t < 4; t++)
        key = (key ^ regs[(0x1B04u + 0x40u * (uint32_t)t) / 4] ^ ((uint64_t)b->tex_va[t] << 32)) * 1099511628211ull;
    for (int i = 0; i < nseen; i++)
        if (seen[i] == key)
            return;
    seen[nseen++] = key;
    fprintf(stderr, "[bump] frame %u prim %u verts %u xform %u surf %08X stages %08X stage-input %08X control %08X "
            "final %08X %08X\n", R.frame, b->prim, b->vertex_count, b->xform, b->color_va, cs->w[XL_CS_STAGES],
            cs->w[XL_CS_STAGE_INPUT], cs->w[XL_CS_CONTROL], cs->w[XL_CS_FINAL0], cs->w[XL_CS_FINAL1]);
    for (int t = 0; t < 4; t++) {
        const uint32_t *st = &regs[(0x1B00u + 0x40u * (uint32_t)t) / 4];
        float mat[4], sc, off;
        memcpy(mat, &st[10], sizeof mat);
        memcpy(&sc, &st[14], sizeof sc);
        memcpy(&off, &st[15], sizeof off);
        fprintf(stderr, "[bump]   stage %d mode %u tex %08X fmt %08X addr %08X ctl0 %08X ctl1 %08X filter %08X size %08X "
                "pal %08X border %08X mat %g %g %g %g scale %g offset %g target %d\n", t, xl_stage_mode(cs, t),
                b->tex_va[t], st[1], st[2], st[3], st[4], st[5], st[7], st[8], st[9], mat[0], mat[1], mat[2], mat[3],
                sc, off, target_lookup(b->tex_va[t]));
    }
    for (unsigned c = 0; c < 8 && c < (cs->w[XL_CS_CONTROL] & 0xF); c++)
        fprintf(stderr, "[bump]   comb %u rgb in %08X out %08X alpha in %08X out %08X\n", c, cs->w[XL_CS_COLOR_IN(c)],
                cs->w[XL_CS_COLOR_OUT(c)], cs->w[XL_CS_ALPHA_IN(c)], cs->w[XL_CS_ALPHA_OUT(c)]);
    for (int t = 0; t < 4; t++)
        fprintf(stderr, "[bump]   texgen-%d %X %X %X %X tm-enable %u\n", t, regs[(0x3C0u + 16u * (uint32_t)t) / 4],
                regs[(0x3C4u + 16u * (uint32_t)t) / 4], regs[(0x3C8u + 16u * (uint32_t)t) / 4],
                regs[(0x3CCu + 16u * (uint32_t)t) / 4], regs[(0x420u + 4u * (uint32_t)t) / 4]);
    fprintf(stderr, "[bump]   blend %u %X/%X\n", regs[0x304 / 4], regs[0x344 / 4], regs[0x348 / 4]);
}

static struct {
    uint32_t gen, start;
    uint64_t id;
    unsigned count;
    unsigned q_one;                      /* xl_prog_q_one: the texture coordinates whose q it leaves at 1 */
} g_vprog;                               /* the current vertex program's identity */

static struct {
    uint32_t gen, serial;
    __strong id<MTLBuffer> buf;
    NSUInteger off;
} g_consts;                              /* the last staged transform constants */

static int ensure_ready(void);
static void repeat_switch_frame(void);

/* Dynamic encoder state of a draw (set only when it changed in this pass). */
static void apply_fixed_state(id<MTLRenderCommandEncoder> e, const uint32_t *regs, int di, int cls, int blending,
                              const RenderTarget *t, uint32_t zmax)
{
    int cull = 0, winding = regs[0x3A0 / 4] == 0x901;
    id<MTLDepthStencilState> dss = di >= 0 ? depth_stencil_for(regs) : R.ds_off;
    float bias = 0, slope = 0;
    if (regs[0x308 / 4] && regs[0x39C / 4] != 0x408)
        cull = regs[0x39C / 4] == 0x404 ? 1 : 2;
    if (cull != Enc.cull) {
        [e setCullMode:cull == 1 ? MTLCullModeFront : cull == 2 ? MTLCullModeBack : MTLCullModeNone];
        Enc.cull = cull;
    }
    if (winding != Enc.winding) {
        [e setFrontFacingWinding:winding ? MTLWindingCounterClockwise : MTLWindingClockwise];
        Enc.winding = winding;
    }
    if ((__bridge void *)dss != Enc.dss) {
        [e setDepthStencilState:dss];
        Enc.dss = (__bridge void *)dss;
    }
    if (di >= 0 && regs[0x32C / 4] && (regs[0x368 / 4] & 0xFF) != Enc.stencil_ref) {
        Enc.stencil_ref = regs[0x368 / 4] & 0xFF;
        [e setStencilReferenceValue:Enc.stencil_ref];
    }
    if (Opt.poly_offset && di >= 0 && cls == MU_CLASS_TRIANGLES && regs[0x338 / 4]) {
        float target_scale = t->title_w ? (float)t->store_w / (float)t->title_w : 1.0f;
        bias = reg_float(regs, 0x388) * (zmax == 0xFFFFu ? 256.0f : 1.0f);
        slope = reg_float(regs, 0x384) * (Opt.slope_by_scale ? target_scale : 1.0f);
        if (!Note.poly_shown) {
            Note.poly = 1;
            Note.poly_scale = reg_float(regs, 0x384);
            Note.poly_bias = reg_float(regs, 0x388);
            Note.poly_target = target_scale;
        }
    }
    if (bias != Enc.bias[0] || slope != Enc.bias[1]) {
        [e setDepthBias:bias slopeScale:slope clamp:0];
        Enc.bias[0] = bias;
        Enc.bias[1] = slope;
    }
    if (blending) {
        float rgba[4];
        argb_to_rgba(rgba, regs[0x34C / 4]);
        if (memcmp(rgba, Enc.blend_rgba, sizeof rgba)) {
            [e setBlendColorRed:rgba[0] green:rgba[1] blue:rgba[2] alpha:rgba[3]];
            memcpy(Enc.blend_rgba, rgba, sizeof rgba);
        }
    }
    {
        MuRect r = mu_rect_to_stored(mu_scissor_rect(regs[0x200 / 4], regs[0x204 / 4], t->aa_x, t->aa_y, t->title_w,
                                                     t->title_h),
                                     t->title_w, t->title_h, t->store_w, t->store_h);
        MTLScissorRect sc;
        if (r.x1 <= r.x0 || r.y1 <= r.y0)
            r = (MuRect){ 0, 0, t->store_w, t->store_h };
        sc = (MTLScissorRect){ r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0 };
        if (!Enc.scissor_known || memcmp(&sc, &Enc.scissor, sizeof sc)) {
            [e setScissorRect:sc];
            Enc.scissor = sc;
            Enc.scissor_known = 1;
        }
    }
}

static void fill_pixel_params(XlPixelParams *pp, const uint32_t *regs, uint32_t zmax, int wdepth)
{
    uint32_t fog = regs[0x2A8 / 4];                  /* stored ABGR */
    for (int i = 0; i < 8; i++) {
        argb_to_rgba(pp->k0[i], regs[0xA60 / 4 + i]);
        argb_to_rgba(pp->k1[i], regs[0xA80 / 4 + i]);
    }
    argb_to_rgba(pp->kf0, regs[0x1E20 / 4]);
    argb_to_rgba(pp->kf1, regs[0x1E24 / 4]);
    pp->fogc[0] = byte_unit(fog, 0);
    pp->fogc[1] = byte_unit(fog, 8);
    pp->fogc[2] = byte_unit(fog, 16);
    pp->fogc[3] = byte_unit(fog, 24);
    pp->test[0] = (float)xl_alpha_func(regs);
    pp->test[1] = (float)(regs[0x340 / 4] & 0xFF);
    if (Opt.clip_cull && xl_clip_cull(regs)) {
        pp->test[2] = 1.0f;
        pp->zrange[0] = reg_float(regs, 0x394) / (float)zmax;
        pp->zrange[1] = reg_float(regs, 0x398) / (float)zmax;
    }
    if (wdepth) {                        /* depth is w: the clip range (window z) does not compare */
        pp->test[2] = 0.0f;
        pp->zrange[0] = pp->zrange[1] = 0.0f;
        pp->zrange[2] = 1.0f / (float)zmax;
    }
}

static void fill_vertex_params(XlVertexParams *vp, const Nv2aRawBatch *b, const RenderTarget *t, uint32_t zmax)
{
    memset(vp, 0, sizeof *vp);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            vp->xf[i][j] = b->composite[4 * i + j];
    memcpy(vp->xf_off, b->vp_offset, sizeof vp->xf_off);
    vp->target[0] = 2.0f / (float)t->title_w;
    vp->target[1] = 2.0f / (float)t->title_h;
    vp->target[2] = 1.0f / (float)zmax;
    vp->target[3] = b->xform == 2 ? XL_PATH_PROGRAM : b->xform == 1 ? XL_PATH_FIXED : XL_PATH_PRETRANSFORMED;
    vp->pix[0] = b->aa_sx;
    vp->pix[1] = b->aa_sy;
    vp->pix[2] = mu_snap_half(t->title_w, t->store_w);
    vp->pix[3] = mu_snap_half(t->title_h, t->store_h);
    vp->opts[0] = Opt.depth_clamp_pixel ? 0.0f : 1.0f;
}

static atomic_int g_repeat_on;           /* the switch as latched at the last frame boundary (repeat_switch_frame) */

/* Once a frame (and at start): latch nv2a_mtl_set_repeat_layer_fix's value with RECOMP_REPEAT_LAYER. A change lets go of a held
 * instance batch, so no batch drawn with the old state carries over. Render thread. */
static void repeat_switch_frame(void)
{
    int on = atomic_load(&g_repeat_on);
    if (mr_switch_frame(&on, mr_repeat_layer_requested(), Opt.repeat_layer))
        release_held();
    atomic_store(&g_repeat_on, on);
}

/* nv2a_mtl_set_repeat_layer_fix: a later stage that repeats stage 0's layer passes r0 through (mtl_repeat.h). */
static void repeat_layer_fix(const Nv2aRawBatch *b, XlCombState *cs)
{
    static int said;
    int s = mr_repeat_layer_find(cs, b, nv2a_mtl_quad_clamp && screen_quad_uv(b));
    if (!s)
        return;
    if (said < 4) {
        said++;
        SAY("repeated layer: stage %d (texture %08X) passes r0 (was colour in %08X out %08X, alpha in %08X out "
            "%08X)\n", s, b->tex_va[s], cs->w[XL_CS_COLOR_IN(s)], cs->w[XL_CS_COLOR_OUT(s)], cs->w[XL_CS_ALPHA_IN(s)],
            cs->w[XL_CS_ALPHA_OUT(s)]);
    }
    mr_repeat_layer_apply(cs, s);
}

/* Stage the indices (converted for Metal's primitive set). */
static int stage_indices(const Nv2aRawBatch *b, uint32_t count, int *wide, __strong id<MTLBuffer> *buf, NSUInteger *off)
{
    void *dst;
    *wide = b->vertex_count > 65536;
    dst = stage_bytes((size_t)count * (*wide ? 4 : 2), 4, buf, off);
    if (!dst)
        return 0;
    if (*wide)
        mu_prim_indices32(b->prim, b->indices, b->index_count, dst);
    else
        mu_prim_indices16(b->prim, b->indices, b->index_count, dst);
    return 1;
}

static void draw_one(const Nv2aRawBatch *b)
{
    @autoreleasepool {
    const uint32_t *regs = b->regs;
    XlCombState cs;
    int metal_prim, ti, di, cls, self_sampled = 0, blending;
    uint32_t nidx, zmax;
    MpProgram *prog;
    MpPipeKey pk;
    id<MTLRenderPipelineState> pso;
    StageSet stages;
    XlPixelParams pp;
    XlVertexParams vp;
    uint8_t fmts[16], feed[16];
    uint64_t prog_id = 0;
    unsigned prog_len = 0;
    XlFixedState fx = { 0 };             /* lighting, texgen, texture matrix of a fixed-function batch */
    unsigned var = 0;                    /* XL_VAR_* */
    RenderTarget *t;
    id<MTLRenderCommandEncoder> e;
    int moved;

    if (!ensure_ready())
        return;
    R.recent_regs = regs;
    Stat.draws++;
    FrameStat.draws++;
    if (debug_skip_draw(FrameStat.draws - 1, b))
        return;
    if (Opt.trace_budget > 0) {
        Opt.trace_budget--;
        fprintf(stderr, "  [MTLT] draw prim %u verts %u idx %u xform %u surf %08X zeta %08X tex %08X %08X\n", b->prim,
                b->vertex_count, b->index_count, b->xform, b->color_va, b->zeta_va, b->tex_va[0], b->tex_va[1]);
    }

    /* instancing: the same draw again with other constants joins the held one */
    moved = regs_moved_since_hold(regs);
    if (Held.active) {
        if (!moved && Held.serial == R.cb_serial && Held.count < MAX_INSTANCES && Enc.enc && held_can_grow() &&
            same_draw_as_held(b)) {
            FrameSlot *fs = &R.slot[R.cur];
            memcpy(Held.const_cpu + (size_t)Held.count * CONST_BYTES, b->vp_consts, CONST_BYTES);
            fs->used += CONST_BYTES;
            Held.count++;
            g_targets[Enc.target].version++;
            return;
        }
        release_held();
    }

    if (!b->vertex_count || !mu_prim_plan(b->prim, b->index_count, &metal_prim, &nidx))
        return;
    cls = mu_prim_class(b->prim);
    ti = target_for(&b->surface, b->color_va);
    if (ti < 0)
        return;
    di = depth_for(b->zeta_va, &g_targets[ti]);
    R.drawn = 1;
    R.shown_target = ti;
    note_unemulated(regs);

    zmax = ((regs[0x208 / 4] >> 4) & 0xF) == 1 ? 0xFFFFu : 0xFFFFFFu;

    /* program: the vertex program's identity changes with its generation or its start slot */
    xl_comb_capture(regs, &cs);
    if (Opt.bump_log)
        log_bump_draw(b, &cs);
    if (b->xform == 2) {
        if (b->vp_prog_gen != g_vprog.gen || b->vp_start != g_vprog.start || !g_vprog.id) {
            g_vprog.gen = b->vp_prog_gen;
            g_vprog.start = b->vp_start;
            g_vprog.count = xl_prog_length(b->vp_program, b->vp_start, b->vp_slots);
            g_vprog.id = g_vprog.count ? xl_prog_key(b->vp_program + b->vp_start, g_vprog.count) : 1;
            g_vprog.q_one = xl_prog_q_one(b->vp_program + b->vp_start, g_vprog.count);
        }
        prog_id = g_vprog.id;
        prog_len = g_vprog.count;
        if (!prog_len)
            return;
    } else if (b->xform == 1) {
        unsigned used = 0;
        for (int t = 0; t < 4; t++)
            if (xl_stage_mode(&cs, t))
                used |= 1u << t;
        if (xl_fixed_capture(regs, used, &fx))
            var |= XL_VAR_PROJECTED(xl_fixed_projected(&fx, &cs));
    }
    if (atomic_load_explicit(&g_repeat_on, memory_order_relaxed))
        repeat_layer_fix(b, &cs);        /* before the program: the rewritten state is its own program key */
    if (Opt.fog && regs[0x2A4 / 4])
        var |= XL_VAR_FOG;
    if (Opt.wdepth && di >= 0 && regs[0x30C / 4] && ((regs[0x290 / 4] >> 16) & 1)) {
        var |= XL_VAR_WDEPTH;
    }
    {
        int cull = Opt.clip_cull && !(var & XL_VAR_WDEPTH);
        unsigned drops = xl_discard_var(regs, cull ? zmax : 0);
        Stat.may_discard += drops != 0;
        Stat.range_only += drops && !xl_discard_var(regs, 0);
        Stat.range_partial += cull && xl_clip_cull(regs) && !(drops & XL_VAR_CLIP_FULL);
        if (Opt.plain_pixel)
            var |= XL_VAR_PLAIN;
        else
            var |= (Opt.no_discard ? drops : XL_VAR_DISCARD) | xl_border_var(regs, &cs) |
                   (b->xform == 2 ? xl_q_one_var(g_vprog.q_one, &cs) : 0);
    }
    prog = mp_program(&cs, prog_id, prog_len ? b->vp_program + b->vp_start : NULL, prog_len, var);
    if (!prog)
        return;

    /* textures (uploads and copies happen here, before the draw's pass) */
    memset(&pp, 0, sizeof pp);
    for (int s = 0; s < 4; s++) {
        prepare_stage(b, &cs, s, ti, &pp, &stages);
        self_sampled |= stages.self_sample[s];
    }
    if (speed_blur_composite(b, ti, &stages) && nv2a_mtl_no_speed_blur)
        return;                           /* Motion Blur Off: the composite is not drawn */
    if (self_sampled) {
        id<MTLTexture> copy = self_sample_copy(ti);
        for (int s = 0; s < 4; s++)
            if (stages.self_sample[s])
                stages.tex[s] = copy;
    }
    for (int s = 0; s < 4; s++)
        if (stages.no_alpha[s] && stages.tex[s] && stages.tex[s] != R.blank2d) {
            static int said;
            if (!said++)
                fprintf(stderr, "[metal] render target read through a format without alpha (stage %d, format %02X): "
                                "alpha 1\n", s, (regs[(0x1B04u + 0x40u * (uint32_t)s) / 4] >> 8) & 0xFF);
            stages.tex[s] = opaque_view(stages.tex[s]);
        }

    plan_attributes(b, feed, fmts);

    /* pipeline */
    memset(&pk, 0, sizeof pk);
    pk.prog = prog;
    blending = regs[0x304 / 4] != 0;
    if (blending) {
        pk.blend = 1;
        pk.src = (uint8_t)nv2a_blend_to_mtl(regs[0x344 / 4]);
        pk.dst = (uint8_t)nv2a_blend_to_mtl(regs[0x348 / 4]);
        pk.op = (uint8_t)nv2a_blend_eq_to_mtl(regs[0x350 / 4]);
    }
    {
        uint32_t m = regs[0x358 / 4];
        pk.mask = (uint8_t)(((m >> 16) & 1 ? MTLColorWriteMaskRed : 0) | ((m >> 8) & 1 ? MTLColorWriteMaskGreen : 0) |
                            (m & 1 ? MTLColorWriteMaskBlue : 0) | ((m >> 24) & 1 ? MTLColorWriteMaskAlpha : 0));
    }
    pk.depth = di >= 0;
    memcpy(pk.fmt, fmts, 16);
    pso = mp_pipeline(&pk);
    if (!pso)
        return;

    /* front-and-back culling: Metal has no such mode, triangles draw nothing */
    if (regs[0x308 / 4] && regs[0x39C / 4] == 0x408 && cls == MU_CLASS_TRIANGLES) {
        if (Opt.probe) {
            Note.both_culled++;
            Note.both_culled_stencil += regs[0x32C / 4] != 0;
        }
        return;
    }

    /* scene effects look at every draw before its pass */
    if (nv2a_post_scene_active()) {
        RenderTarget *st = &g_targets[ti];
        NvPostSurf ps = { st, st->tex, st->store_w, st->store_h, &st->version };
        NvPostDepth pd = { di >= 0 ? g_depths[di].tex : nil, di >= 0 ? g_depths[di].store_w : 0,
                           di >= 0 ? g_depths[di].store_h : 0, (var & XL_VAR_WDEPTH) != 0 };
        nv2a_post_scene_draw(&ps, di >= 0 ? &pd : NULL, regs);
    }

    /* all the staging this draw does from here on fits without a flush (a flush now, before the
     * pass, is safe; inside it the draw would lose memory it already uses) */
    if (!reserve_staging(draw_staging_bound(b, feed, nidx))) {
        FrameStat.dropped++;
        return;
    }
    open_target_pass(ti, di, 0, MTLClearColorMake(0, 0, 0, 0), 1.0, 0);
    g_in_draw_pass = 1;
    e = Enc.enc;
    t = &g_targets[ti];
    apply_fixed_state(e, regs, di, cls, blending, t, zmax);
    t->version++;
    if ((__bridge void *)pso != Enc.pso) {
        [e setRenderPipelineState:pso];
        Enc.pso = (__bridge void *)pso;
    }
    fill_vertex_params(&vp, b, t, zmax);
    if (!Enc.vparams_known || memcmp(&vp, &Enc.vparams, sizeof vp)) {
        [e setVertexBytes:&vp length:sizeof vp atIndex:16];
        Enc.vparams = vp;
        Enc.vparams_known = 1;
    }
    if (b->xform != 2) {                  /* the fixed-function / pre-transformed shader reads its state here */
        XlFixedParams fp;
        xl_fixed_fill(regs, &fx, &fp);
        if (!Enc.fxparams_known || memcmp(&fp, &Enc.fxparams, sizeof fp)) {
            [e setVertexBytes:&fp length:sizeof fp atIndex:18];
            Enc.fxparams = fp;
            Enc.fxparams_known = 1;
        }
    }
    if (var & XL_VAR_FOG) {
        XlFogParams gp;
        xl_fog_fill(regs, &gp);
        if (!Enc.fogparams_known || memcmp(&gp, &Enc.fogparams, sizeof gp)) {
            [e setVertexBytes:&gp length:sizeof gp atIndex:19];
            Enc.fogparams = gp;
            Enc.fogparams_known = 1;
        }
    }
    fill_pixel_params(&pp, regs, zmax, (var & XL_VAR_WDEPTH) != 0);
    if (!Enc.fparams_known || memcmp(&pp, &Enc.fparams, sizeof pp)) {
        [e setFragmentBytes:&pp length:sizeof pp atIndex:0];
        Enc.fparams = pp;
        Enc.fparams_known = 1;
    }
    if (xl_uses_bump(&cs)) {                /* bump-environment stages: their matrices at fragment buffer 1 */
        XlBumpParams bp;
        xl_bump_fill(regs, &cs, stages.sign, &bp);
        [e setFragmentBytes:&bp length:sizeof bp atIndex:1];
    }
    for (int s = 0; s < 4; s++) {
        if (!stages.tex[s])
            continue;
        if ((__bridge void *)stages.tex[s] != Enc.bound_tex[s]) {
            [e setFragmentTexture:stages.tex[s] atIndex:(NSUInteger)s];
            Enc.bound_tex[s] = (__bridge void *)stages.tex[s];
        }
        if ((__bridge void *)stages.sampler[s] != Enc.bound_sampler[s]) {
            [e setFragmentSamplerState:stages.sampler[s] atIndex:(NSUInteger)s];
            Enc.bound_sampler[s] = (__bridge void *)stages.sampler[s];
        }
    }
    if (!stage_vertices(e, b, feed))
        return;

    /* a draw that can be instanced is held: the next identical draws add instances */
    if (can_instance(b, feed, self_sampled)) {
        id<MTLBuffer> kbuf, ibuf;
        NSUInteger koff, ioff;
        uint8_t *k;
        int wide;
        /* indices first: the constants are last, so later instances can grow them in place */
        if (!stage_indices(b, nidx, &wide, &ibuf, &ioff))
            return;
        if (!(k = stage_bytes(CONST_BYTES, 256, &kbuf, &koff)))
            return;
        memcpy(k, b->vp_consts, CONST_BYTES);
        if (Held.index_cap < b->index_count) {
            free(Held.indices);
            Held.index_cap = b->index_count + 1024;
            Held.indices = malloc(Held.index_cap * 4);
            if (!Held.indices) {
                Held.index_cap = 0;
                return;
            }
        }
        memcpy(Held.indices, b->indices, (size_t)b->index_count * 4);
        Held.batch = *b;
        memcpy(Held.regs, regs, sizeof Held.regs);
        Held.serial = R.cb_serial;
        Held.count = 1;
        Held.const_buf = kbuf;
        Held.const_off = koff;
        Held.const_cpu = k;
        Held.index_buf = ibuf;
        Held.index_off = ioff;
        Held.index_count = nidx;
        Held.wide = wide;
        Held.prim = metal_prim;
        Held.active = 1;
        g_consts.buf = nil;               /* the constants binding changes at the release */
        return;
    }

    /* transform constants: reused while their generation and the command buffer stay */
    if (b->xform == 2) {
        if (g_consts.gen != b->vp_const_gen || g_consts.serial != R.cb_serial || !g_consts.buf) {
            id<MTLBuffer> kbuf;
            NSUInteger koff;
            float *k = stage_bytes(CONST_BYTES, 256, &kbuf, &koff);
            if (!k)
                return;
            memcpy(k, b->vp_consts, CONST_BYTES);
            g_consts.buf = kbuf;
            g_consts.off = koff;
            g_consts.gen = b->vp_const_gen;
            g_consts.serial = R.cb_serial;
        }
        if ((__bridge void *)g_consts.buf != Enc.const_buf || g_consts.off != Enc.const_off) {
            [e setVertexBuffer:g_consts.buf offset:g_consts.off atIndex:17];
            Enc.const_buf = (__bridge void *)g_consts.buf;
            Enc.const_off = g_consts.off;
        }
    }
    {
        id<MTLBuffer> ibuf;
        NSUInteger ioff;
        int wide;
        if (!stage_indices(b, nidx, &wide, &ibuf, &ioff))
            return;
        [e drawIndexedPrimitives:kMetalPrim[metal_prim] indexCount:nidx
                       indexType:wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                     indexBuffer:ibuf indexBufferOffset:ioff];
        Stat.calls++;
    }
    }
}

static void draw_raw(const Nv2aRawBatch *b)
{
    draw_one(b);
    g_in_draw_pass = 0;
}

/* ======================================================================
 * Clear
 * ====================================================================== */

static void clear(const Nv2aSurface *s, const Nv2aRenderState *rs, uint32_t flags, uint32_t argb, uint32_t zs)
{
    @autoreleasepool {
    int ti, di, colour, planes;
    RenderTarget *t;
    MuRect area;
    if (!ensure_ready())
        return;
    release_held();
    if (Opt.trace_budget > 0) {
        Opt.trace_budget--;
        fprintf(stderr, "  [MTLT] clear flags %02X argb %08X zs %08X surf %08X zeta %08X\n", flags, argb, zs,
                s->color_va, rs->zeta_va);
    }
    ti = target_for(s, s->color_va);
    if (ti < 0)
        return;
    t = &g_targets[ti];
    di = depth_for(rs->zeta_va, t);
    area = R.recent_regs ? mu_clear_rect(R.recent_regs[0x1D98 / 4], R.recent_regs[0x1D9C / 4], t->aa_x, t->aa_y,
                                         t->title_w, t->title_h)
                         : (MuRect){ 0, 0, t->title_w, t->title_h };
    area = mu_rect_to_stored(area, t->title_w, t->title_h, t->store_w, t->store_h);
    if (di >= 0) {
        area.x1 = area.x1 > g_depths[di].store_w ? g_depths[di].store_w : area.x1;
        area.y1 = area.y1 > g_depths[di].store_h ? g_depths[di].store_h : area.y1;
    }
    if (area.x1 <= area.x0 || area.y1 <= area.y0)
        return;
    colour = (flags & 0xF0) == 0xF0;
    if ((flags & 0xF0) && !colour) {
        Note.partial_clear = 1;
        Note.partial_mask = (flags >> 4) & 0xF;
        if (Opt.probe) {
            Note.partial_masks |= 1u << ((flags >> 4) & 0xF);
            Note.partial_clears++;
        }
    }
    planes = di >= 0 ? (int)(flags & 3) : 0;
    if (!colour && !planes)
        return;
    {
        int z16 = R.recent_regs && ((R.recent_regs[0x208 / 4] >> 4) & 0xF) == 1;
        double depth = z16 ? (zs & 0xFFFF) / 65535.0 : (zs >> 8) / 16777215.0;
        uint32_t stencil = zs & 0xFF;
        float rgba[4];
        MTLClearColor cc;
        int whole = area.x0 == 0 && area.y0 == 0 && area.x1 == t->store_w && area.y1 == t->store_h &&
                    (di < 0 || (g_depths[di].store_w == t->store_w && g_depths[di].store_h == t->store_h));
        argb_to_rgba(rgba, argb);
        cc = MTLClearColorMake(rgba[0], rgba[1], rgba[2], rgba[3]);
        if (whole && Enc.target != ti) {
            /* a new pass anyway: let its load actions clear */
            open_target_pass(ti, di, (colour ? 0xF0u : 0) | (uint32_t)planes, cc, depth, stencil);
        } else {
            id<MTLRenderCommandEncoder> e;
            float z = (float)depth;
            MTLViewport vp = { area.x0, area.y0, area.x1 - area.x0, area.y1 - area.y0, 0, 1 };
            open_target_pass(ti, di, 0, cc, 1.0, 0);
            e = Enc.enc;
            [e setRenderPipelineState:R.fill_pso[colour][di >= 0]];
            [e setCullMode:MTLCullModeNone];
            [e setDepthStencilState:di >= 0 ? R.fill_ds[(planes & 1) != 0][(planes & 2) != 0] : R.ds_off];
            [e setStencilReferenceValue:stencil];
            [e setDepthBias:0 slopeScale:0 clamp:0];
            [e setViewport:vp];
            [e setScissorRect:(MTLScissorRect){ area.x0, area.y0, area.x1 - area.x0, area.y1 - area.y0 }];
            [e setVertexBytes:&z length:4 atIndex:0];
            [e setFragmentBytes:rgba length:16 atIndex:0];
            [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
            [e setViewport:(MTLViewport){ 0, 0, t->store_w, t->store_h, 0, 1 }];
            forget_bound_state();
        }
        t->version++;
        R.shown_target = ti;
    }
    }
}

/* ======================================================================
 * Setup
 * ====================================================================== */

/* The fixed shaders: a textured quad over the viewport (uv rectangle u0 v0 u1 v1, first
 * corner at the top left) and a solid quad at a given depth. */
static const char kFixedShaders[] =
    "#include <metal_stdlib>\nusing namespace metal;\n"
    "struct CopyVary { float4 at [[position]]; float2 uv; };\n"
    "vertex CopyVary blit_quad_vs(uint corner [[vertex_id]], constant float4 &uvr [[buffer(0)]]) {\n"
    "    float2 side = float2(corner & 1u, (corner >> 1) & 1u);\n"
    "    CopyVary out;\n"
    "    out.at = float4(side.x * 2.0 - 1.0, 1.0 - side.y * 2.0, 0.0, 1.0);\n"
    "    out.uv = select(uvr.xy, uvr.zw, side > 0.5);\n"
    "    return out;\n"
    "}\n"
    "fragment float4 blit_quad_fs(CopyVary in [[stage_in]], texture2d<float> src [[texture(0)]],\n"
    "                             sampler filt [[sampler(0)]]) {\n"
    "    return src.sample(filt, in.uv);\n"
    "}\n"
    "struct FillVary { float4 at [[position]]; };\n"
    "vertex FillVary fill_quad_vs(uint corner [[vertex_id]], constant float &depth [[buffer(0)]]) {\n"
    "    FillVary out;\n"
    "    out.at = float4((corner & 1u) ? 1.0 : -1.0, (corner & 2u) ? -1.0 : 1.0, depth, 1.0);\n"
    "    return out;\n"
    "}\n"
    "fragment float4 fill_quad_fs(FillVary in [[stage_in]], constant float4 &rgba [[buffer(0)]]) { return rgba; }\n";


static int build_fixed_pipelines(void)
{
    NSError *err = nil;
    id<MTLLibrary> lib = [R.dev newLibraryWithSource:@(kFixedShaders) options:R.copts error:&err];
    MTLRenderPipelineDescriptor *d;
    if (!lib) {
        SAY("fixed shaders: %s\n", err.localizedDescription.UTF8String);
        return 0;
    }
    d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"blit_quad_vs"];
    d.fragmentFunction = [lib newFunctionWithName:@"blit_quad_fs"];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    R.copy_pso = [R.dev newRenderPipelineStateWithDescriptor:d error:&err];
    if (!R.copy_pso) {
        SAY("copy pipeline: %s\n", err.localizedDescription.UTF8String);
        return 0;
    }
    for (int writes = 0; writes < 2; writes++)
        for (int with_depth = 0; with_depth < 2; with_depth++) {
            d = [MTLRenderPipelineDescriptor new];
            d.vertexFunction = [lib newFunctionWithName:@"fill_quad_vs"];
            d.fragmentFunction = [lib newFunctionWithName:@"fill_quad_fs"];
            d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
            d.colorAttachments[0].writeMask = writes ? MTLColorWriteMaskAll : MTLColorWriteMaskNone;
            if (with_depth)
                d.depthAttachmentPixelFormat = d.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
            R.fill_pso[writes][with_depth] = [R.dev newRenderPipelineStateWithDescriptor:d error:&err];
            if (!R.fill_pso[writes][with_depth]) {
                SAY("clear pipeline: %s\n", err.localizedDescription.UTF8String);
                return 0;
            }
        }
    for (int zw = 0; zw < 2; zw++)
        for (int sr = 0; sr < 2; sr++) {
            MTLDepthStencilDescriptor *ds = [MTLDepthStencilDescriptor new];
            ds.depthCompareFunction = MTLCompareFunctionAlways;
            ds.depthWriteEnabled = zw;
            if (sr) {
                MTLStencilDescriptor *sd = [MTLStencilDescriptor new];
                sd.stencilCompareFunction = MTLCompareFunctionAlways;
                sd.stencilFailureOperation = sd.depthFailureOperation = sd.depthStencilPassOperation =
                    MTLStencilOperationReplace;
                sd.readMask = sd.writeMask = 0xFF;
                ds.frontFaceStencil = ds.backFaceStencil = sd;
            }
            R.fill_ds[zw][sr] = [R.dev newDepthStencilStateWithDescriptor:ds];
        }
    {
        MTLDepthStencilDescriptor *ds = [MTLDepthStencilDescriptor new];
        ds.depthCompareFunction = MTLCompareFunctionAlways;
        R.ds_off = [R.dev newDepthStencilStateWithDescriptor:ds];
    }
    {
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
        sd.sAddressMode = sd.tAddressMode = sd.rAddressMode = MTLSamplerAddressModeClampToEdge;
        R.bilinear = [R.dev newSamplerStateWithDescriptor:sd];
    }
    return 1;
}

static void set_compile_options(void)
{
    const char *lang = getenv("RECOMP_MTL_LANG");
    int major = 3, minor = 0, os_default = lang && !strcmp(lang, "0");
    R.copts = [MTLCompileOptions new];
    if (@available(macOS 15.0, *))
        R.copts.mathMode = MTLMathModeSafe;
    if (lang && *lang && !os_default && sscanf(lang, "%d.%d", &major, &minor) < 1)
        major = 3;
    if (!os_default)
        R.copts.languageVersion = (MTLLanguageVersion)((major << 16) | minor);
    SAY("shader language %s\n", os_default ? "default" : (major == 3 && minor == 0) ? "3.0" : lang);
    if (Opt.invariant) {
        R.copts.preserveInvariance = YES;
        R.copts.preprocessorMacros = @{ @"XL_POS_INVARIANT" : @"[[invariant]]" };
    }
    SAY("invariant positions %s\n", Opt.invariant ? "on" : "off");
    /* RECOMP_MTL_COLD=1: compile as on a Mac that never ran the game (macOS keeps one cache of compiled shaders for all
     * unbundled programs, so a new HOME alone is not a first session). For measurements only.
     * Always with a new HOME and no XDG_CACHE_HOME or RECOMP_PROG_CACHE: a record file from before is still prewarmed. */
    if (env_flag("RECOMP_MTL_COLD", 0)) {
        uint32_t nonce = 1 + arc4random_uniform(0xFFFFFFu);
        xl_set_cold_nonce(nonce);
        SAY("cold shaders: nothing compiled before fits this run (%u)\n", nonce);
    }
}

static int setup(void)
{
    load_options();
    R.layer = (__bridge CAMetalLayer *)nv2a_mtl_host_layer();
    R.headless = R.layer == nil;
    R.dev = R.layer.device ? R.layer.device : MTLCreateSystemDefaultDevice();
    if (!R.dev) {
        SAY("no Metal device\n");
        return 0;
    }
    if (R.layer) {
        R.layer.device = R.dev;
        R.layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        R.layer.framebufferOnly = !(Opt.overlay_shot || Opt.shot_presented);
        R.layer.maximumDrawableCount = 3;
        R.layer.displaySyncEnabled = nv2a_post_pace_mode() != 0;
    }
    R.queue = [R.dev newCommandQueue];
    R.free_slots = dispatch_semaphore_create(FRAMES);
    set_compile_options();
    R.max_dim = [R.dev supportsFamily:MTLGPUFamilyApple3] ? 16384 : 8192;
    R.bc_textures = R.dev.supportsBCTextureCompression && Opt.want_bc;
    R.scale = nv2a_post_scale_start(R.layer ? R.layer.drawableSize.height : 0, R.max_dim);
    SAY("%s\n", R.dev.name.UTF8String);
    if (!build_fixed_pipelines())
        return 0;
    {
        NvPostHost h = { R.dev, R.copts, R.bilinear, host_new_texture, close_render, close_blit, host_blit, host_cmd };
        nv2a_post_init(&h);
        if (Opt.overlay_shot || Opt.shot_presented)
            SAY("HDR stays off if it was chosen: these shots need 8 bits a colour\n");
        else if (nv2a_post_hdr_start(R.layer) && nv2a_mtl_overlay_warm)
            nv2a_mtl_overlay_warm((__bridge void *)R.queue, MTLPixelFormatRGBA16Float);
        if (R.layer && nv2a_mtl_overlay_warm)
            nv2a_mtl_overlay_warm((__bridge void *)R.queue, MTLPixelFormatBGRA8Unorm);
    }
    /* staging: one arena per frame, plus one spare made now (more are made off this thread) */
    Spares.maker = dispatch_queue_create("nv2a.mtl.spares", DISPATCH_QUEUE_SERIAL);
    for (int i = 0; i < FRAMES; i++) {
        FrameSlot *fs = &R.slot[i];
        int idx = i;
        fs->home = [R.dev newBufferWithLength:ARENA_BYTES
                                      options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
        if (!fs->home) {
            SAY("frame ring allocation failed\n");
            return 0;
        }
        pthread_mutex_init(&fs->lock, NULL);
        R.frame_handler[i] = ^(id<MTLCommandBuffer> cb) { slot_buffer_done(idx, cb, 1); };
        R.upload_handler[i] = ^(id<MTLCommandBuffer> cb) { slot_buffer_done(idx, cb, 0); };
    }
    {
        id<MTLBuffer> first = [R.dev newBufferWithLength:SPARE_BYTES
                                                 options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
        if (first)
            spares_give_back(first);
        spares_refill_async();
    }
    R.presented_cb = ^(id<MTLDrawable> d) {
        double when = d.presentedTime;
        if (nv2a_post_pace_mode() != 0)
            nv2a_post_pace_shown(when);
        if (Opt.fps_log)
            nv2a_ft_presented(when);
    };
    R.pass_desc = [MTLRenderPassDescriptor renderPassDescriptor];
    R.cur = FRAMES - 1;
    next_frame_slot();
    texcache_reset_tables();
    R.blank2d = new_texture(MTLPixelFormatBGRA8Unorm, 1, 1, MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
    {
        MTLTextureDescriptor *d = [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                        size:1 mipmapped:NO];
        d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
        d.storageMode = MTLStorageModePrivate;
        R.blankcube = [R.dev newTextureWithDescriptor:d];
    }
    clear_new_texture(R.blank2d, MTLClearColorMake(0, 0, 0, 0), 0);
    clear_new_texture(R.blankcube, MTLClearColorMake(0, 0, 0, 0), 0);
    SAY("ready%s: BC %s, surfaces up to %u, vertex strides dynamic\n", R.headless ? " (headless)" : "",
        R.bc_textures ? "yes" : "no", R.max_dim);
    {
        MpConfig mc = { R.dev, R.copts, Opt.atest_round, Opt.record_file[0] ? Opt.record_file : NULL, Opt.log_creates,
                        Opt.compile_wait_ms };
        mp_init(&mc);
    }
    mp_prewarm();
    SAY("instancing %s\n", Opt.instancing == 0 ? "off" : Opt.instancing == 2 ? "on (every other frame)" : "on");
    if (Opt.compile_wait_ms <= 0)
        SAY("draws are skipped while their shader compiles (RECOMP_MTL_COMPILE_WAIT=0)\n");
    fprintf(stderr, "[mtl] depth clamped %s\n", Opt.depth_clamp_pixel ? "per pixel" : "per vertex (RECOMP_MTL_ZCLAMP_PIXEL=0)");
    return 1;
}

static int ensure_ready(void)
{
    if (R.state == 0) {
        @autoreleasepool {
            R.state = setup() ? 1 : -1;
        }
        if (R.state == 1)
            repeat_switch_frame();       /* the game set it before boot */
    }
    return R.state == 1;
}

/* ======================================================================
 * Flip: dumps, present, commit
 * ====================================================================== */

/* Read a texture back (waits for the GPU): BGRA rows in a malloc'd block. */
static uint8_t *read_texture(id<MTLTexture> tex, uint32_t *w, uint32_t *h)
{
    id<MTLBuffer> buf;
    uint8_t *out;
    size_t row;
    *w = (uint32_t)tex.width;
    *h = (uint32_t)tex.height;
    row = (size_t)*w * 4;
    buf = [R.dev newBufferWithLength:row * *h options:MTLResourceStorageModeShared];
    if (!buf)
        return NULL;
    [frame_blit_encoder() copyFromTexture:tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                               sourceSize:MTLSizeMake(*w, *h, 1) toBuffer:buf destinationOffset:0
                  destinationBytesPerRow:row destinationBytesPerImage:row * *h];
    close_blit();
    close_render();
    if (R.upload) {
        close_upload_blit();
        submit(R.upload, 0, 0);
        R.upload = nil;
    }
    {
        id<MTLCommandBuffer> cb = R.cb;
        submit(cb, 0, 1);
        [cb waitUntilCompleted];
        R.cb = [R.queue commandBuffer];
        R.cb_serial++;
    }
    out = malloc(row * *h);
    if (out)
        memcpy(out, buf.contents, row * *h);
    return out;
}

static int write_texture_bmp(id<MTLTexture> tex, const char *path)
{
    uint32_t w, h;
    uint8_t *px = read_texture(tex, &w, &h);
    int ok = px && mu_write_bmp(path, px, w, h, (size_t)w * 4);
    free(px);
    return ok;
}

static id<MTLTexture> g_fxaa_target;
static int overlay_on(void);
static void dump_composed(const char *path);

/* The presented target as the game drew it (with the video overlay over it while one shows), plus (FXAA on) its
 * FXAA + gamma copy. */
static void dump_shown(const char *stem)
{
    char path[700];
    RenderTarget *t = &g_targets[R.shown_target];
    snprintf(path, sizeof path, "%s.bmp", stem);
    if (overlay_on())
        dump_composed(path);
    else
        write_texture_bmp(t->tex, path);
    if (nv2a_post_fxaa_on()) {
        if (!g_fxaa_target || g_fxaa_target.width != t->store_w || g_fxaa_target.height != t->store_h)
            g_fxaa_target = new_texture(MTLPixelFormatBGRA8Unorm, t->store_w, t->store_h,
                                        MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
        textured_quad(t->tex, g_fxaa_target, 0, kWholeUV, (MTLViewport){ 0, 0, t->store_w, t->store_h, 0, 1 }, 1,
                      QUAD_PRESENT_FXAA);
        snprintf(path, sizeof path, "%s%cfxaa.bmp", stem, '_');
        write_texture_bmp(g_fxaa_target, path);
    }
}

/* RECOMP_GL_DUMP_SURF: each listed live target as <stem>_AAAAAAAA.bmp. */
static void dump_listed_targets(const char *stem)
{
    const char *p = Opt.dump_targets;
    while (*p) {
        char *end;
        unsigned long addr = strtoul(p, &end, 16);
        int ti;
        if (end == p)
            break;
        if ((ti = target_lookup((uint32_t)addr)) >= 0) {
            char path[700];
            snprintf(path, sizeof path, "%s_%08X.bmp", stem, (uint32_t)addr);
            write_texture_bmp(g_targets[ti].tex, path);
        }
        p = *end == ',' ? end + 1 : end;
    }
}

/* Pictures asked for by the title side (a proof tool: frames at fixed race steps) wait here for their flip
 * (mtl_shot.h). At it: the presented target and the RECOMP_GL_DUMP_SURF targets, or with RECOMP_SHOT_PRESENTED the
 * composed frame (compose_frame). A flip with no picture yet leaves them waiting. */
static pthread_mutex_t g_shot_lock = PTHREAD_MUTEX_INITIALIZER;
static MtlShotQueue g_shots;

static void shot_add(const char *stem, int by_fence, uint32_t fence)
{
    MtlShot s = { .by_fence = by_fence, .fence = fence, .asked = __atomic_load_n(&R.frame, __ATOMIC_RELAXED) };
    int ok;
    snprintf(s.stem, sizeof s.stem, "%s", stem);
    pthread_mutex_lock(&g_shot_lock);
    ok = mtl_shot_add(&g_shots, &s);
    pthread_mutex_unlock(&g_shot_lock);
    if (!ok)
        fprintf(stderr, "[shot] no memory for the request: %s\n", stem);
}

void nv2a_mtl_shot(const char *stem) { shot_add(stem, 0, 0); }
void nv2a_mtl_shot_after(const char *stem, uint32_t next_fence) { shot_add(stem, 1, next_fence); }

static int shot_take(int at_flip, MtlShot *out)
{
    int got;
    pthread_mutex_lock(&g_shot_lock);
    got = mtl_shot_take(&g_shots, at_flip, nv2a_pb_swap_fence(), out);
    pthread_mutex_unlock(&g_shot_lock);
    return got;
}

/* Headless runs compose no frame: there a shot is always of the title's render target. */
static int shots_composed(void) { return Opt.shot_presented && !R.headless; }

/* A flip's shots are taken from its composed frame, and one is due. */
static int composed_shot_waits(void)
{
    int waits;
    if (!shots_composed() || !R.drawn || R.shown_target < 0)
        return 0;
    pthread_mutex_lock(&g_shot_lock);
    waits = mtl_shot_waits(&g_shots, nv2a_pb_swap_fence());
    pthread_mutex_unlock(&g_shot_lock);
    return waits;
}

/* Two runs are compared by the frames between two shots: each is the flip of the step it was asked at, so the
 * distance is the same whenever the game presented the same frames. */
static void write_shot(const MtlShot *s, id<MTLTexture> tex, const char *what)
{
    char path[700], from[96] = "the next picture", late[64] = "";
    snprintf(path, sizeof path, "%s.bmp", s->stem);
    if (s->by_fence)
        snprintf(from, sizeof from, "D3D fence %u, its flip's %u", s->fence, nv2a_pb_swap_fence());
    if (s->late)
        snprintf(late, sizeof late, "; LATE by %u flips without a game picture", s->late);
    if (write_texture_bmp(tex, path))
        fprintf(stderr, "[shot] frame %u%s: %s (%s; asked at frame %u%s)\n", R.frame, what, path, from, s->asked, late);
    else
        fprintf(stderr, "[shot] frame %u%s: could not write %s\n", R.frame, what, path);
    nv2a_ft_dump_written();
}

static void write_dumps(void)
{
    char stem[600];
    int have = R.drawn && R.shown_target >= 0;
    if (!have)
        return;
    if (!shots_composed()) {
        MtlShot s;
        while (shot_take(1, &s)) {
            write_shot(&s, g_targets[R.shown_target].tex, "");
            if (Opt.dump_targets[0])
                dump_listed_targets(s.stem);
        }
    }
    if (Opt.dump_at_count > 0 && R.first_flip_ms > 0 && (now_ms() - R.first_flip_ms) / 1000.0 >= Opt.dump_at_secs) {
        char path[700];
        snprintf(stem, sizeof stem, "%sat%05u", Opt.dump_stem[0] ? Opt.dump_stem : "f", R.frame);
        snprintf(path, sizeof path, "%s.bmp", stem);
        write_texture_bmp(g_targets[R.shown_target].tex, path);
        if (Opt.dump_targets[0])
            dump_listed_targets(stem);
        nv2a_ft_dump_written();
        Opt.dump_at_count--;
    }
    if (Opt.dump_stem[0]) {
        if (R.frame % (uint32_t)Opt.dump_period == 0) {
            snprintf(stem, sizeof stem, "%s%05u", Opt.dump_stem, R.frame);
            dump_shown(stem);
            nv2a_ft_dump_written();
        }
    }
}

/* Render scale or square pixels changed: every target re-made at its new size (contents
 * copied), every depth buffer dropped (re-made at the next draw). */
static void resize_targets(double k)
{
    close_render();
    R.scale = k;
    SAY("rendering at %gx\n", k);
    for (int i = 0; i < TARGET_SLOTS; i++) {
        RenderTarget *t = &g_targets[i];
        uint32_t sw, sh;
        id<MTLTexture> fresh;
        if (!t->live)
            continue;
        stored_dims(t->title_w, t->title_h, &sw, &sh);
        if (sw == t->store_w && sh == t->store_h)
            continue;
        fresh = new_texture(MTLPixelFormatBGRA8Unorm, sw, sh, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead);
        if (!fresh)
            continue;
        textured_quad(t->tex, fresh, 0, kWholeUV, (MTLViewport){ 0, 0, sw, sh, 0, 1 }, 1, QUAD_PLAIN);
        t->tex = fresh;
        t->store_w = sw;
        t->store_h = sh;
        t->version++;
    }
    for (int i = 0; i < DEPTH_SLOTS; i++) {
        g_depths[i].live = 0;
        g_depths[i].tex = nil;
    }
}

/* RECOMP_PRESENT_LOG=<file>: one line per drawable once it is shown: when it was handed to Metal and when the display
 * showed it (both CACurrentMediaTime seconds), the emulated vblank due then (CLOCK_MONOTONIC us, with the same moment
 * on that clock to convert) and the refresh it was aimed at (0: none). For measuring the pacing; off by default. */
static void present_log(id<CAMetalDrawable> drawable, double target)
{
    static FILE *f;
    static int init;
    double submit;
    long long next_us, mono_us;
    struct timespec ts;
    if (!init) {
        const char *e = getenv("RECOMP_PRESENT_LOG");
        init = 1;
        if (e && *e && (f = fopen(e, "w")))
            setvbuf(f, NULL, _IOLBF, 0);
    }
    if (!f)
        return;
    submit = CACurrentMediaTime();
    clock_gettime(CLOCK_MONOTONIC, &ts);
    mono_us = (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
    next_us = xbox_vblank_next_us();
    [drawable addPresentedHandler:^(id<MTLDrawable> d) {
        fprintf(f, "%.6f %.6f %lld %lld %.6f\n", submit, d.presentedTime, next_us, mono_us, target);
    }];
}

/* ======================================================================
 * The video overlay (PVIDEO, ../kernel/pvideo.h)
 *
 * XDK D3D shows XMV movies through the overlay: a packed 4:2:2 surface the
 * display scans out over the picture, with no 3D draws and, while a movie
 * plays, no flips. It is converted to BGRA on the CPU (one 720x480 frame is
 * under a millisecond) into one texture per frame slot, and drawn over the
 * presented picture; with no flips the register thread presents it itself
 * (nv2a_mtl_overlay_tick).
 * ====================================================================== */

static struct {
    volatile uint32_t *regs;          /* the NV2A register block, from the register thread */
    id<MTLTexture> tex[FRAMES];
    uint8_t *rows;                    /* the last converted frame, BGRA */
    uint32_t w, h;
    double last_ms;
    int was_showing;                  /* shown at the last overlay tick */
    int said_key, said_in, said_fmt, said_span, said_on, said_this;   /* said_this: this showing was logged */
    uint32_t presents;                /* presents by overlay_tick (no flips): they number the frame dumps then */
} Ov;

static int overlay_on(void)
{
    return Ov.regs && pvideo_showing(Ov.regs);
}

#define PVIDEO_RAM_BYTES 0x04000000u  /* 64 MB: the retail console's RAM */

/* Convert the overlay surface into this frame slot's texture; 0 if there is nothing to show. */
static int overlay_upload(void)
{
    volatile uint32_t *r = Ov.regs;
    uint32_t in, w, h, fmt, pitch, phys, y;
    const uint8_t *src;
    id<MTLTexture> tex;

    if (!r || !pvideo_showing(r))
        return 0;
    in = PVIDEO_REG(r, PVIDEO_SIZE_IN);
    w = in & 0x7FEu;                                 /* 4:2:2: whole pixel pairs */
    h = (in >> 16) & 0x7FFu;
    fmt = PVIDEO_REG(r, PVIDEO_FORMAT);
    pitch = fmt & 0x1FFFu;
    if (w < 2 || !h || pitch < w * 2)
        return 0;
    if (((fmt >> 16) & 3u) != 1u) {                 /* 1: LE_CR8YB8CB8YA8 (YUY2), the one D3D uses */
        if (!Ov.said_fmt++)
            SAY("video overlay: colour format %u not handled\n", (fmt >> 16) & 3u);
        return 0;
    }
    /* The surface is a physical address; the contiguous window at 0x80000000 is that view. */
    phys = (PVIDEO_REG(r, PVIDEO_BASE) + PVIDEO_REG(r, PVIDEO_OFFSET)) & 0x0FFFFFFFu;
    if ((uint64_t)phys + (uint64_t)(h - 1) * pitch + (uint64_t)w * 2 > PVIDEO_RAM_BYTES) {
        if (!Ov.said_span++)
            SAY("video overlay: surface %08X (%ux%u, pitch %u) runs past RAM; not shown\n", phys, w, h, pitch);
        return 0;
    }
    if (w != Ov.w || h != Ov.h || !Ov.rows) {
        free(Ov.rows);
        Ov.rows = malloc((size_t)w * h * 4);
        for (int i = 0; i < FRAMES; i++)
            Ov.tex[i] = nil;
        Ov.w = w;
        Ov.h = h;
        if (!Ov.rows)
            return 0;
    }
    if ((fmt >> 20) & 1u && !Ov.said_key++)
        SAY("video overlay: colour-key display (key %08X) not emulated; drawn over the picture\n",
            PVIDEO_REG(r, PVIDEO_COLOR_KEY));
    if (PVIDEO_REG(r, PVIDEO_POINT_IN) && !Ov.said_in++)
        SAY("video overlay: source origin %08X ignored\n", PVIDEO_REG(r, PVIDEO_POINT_IN));
    src = guest_ptr(0x80000000u | phys);
    for (y = 0; y < h; y++)
        pvideo_row_to_bgra(src + (size_t)y * pitch, Ov.rows + (size_t)y * w * 4, w, PVIDEO_YUY2);
    tex = Ov.tex[R.cur];
    if (!tex) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                      width:w height:h mipmapped:NO];
        d.usage = MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModeShared;
        tex = Ov.tex[R.cur] = [R.dev newTextureWithDescriptor:d];
        if (!tex)
            return 0;
    }
    [tex replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:Ov.rows bytesPerRow:(NSUInteger)w * 4];
    if (!Ov.said_this && Ov.said_on < 20) {
        Ov.said_this = 1;
        Ov.said_on++;
        SAY("video overlay: showing %ux%u (surface %08X)\n", w, h, phys);
    }
    return 1;
}

volatile int nv2a_mtl_overlay_43;        /* mtl_renderer.h */

/* Draw the overlay over the picture: `area` is where the title's frame of frame_w x frame_h is shown. */
static int overlay_draw(id<MTLTexture> dst, MTLViewport area, double frame_w, double frame_h)
{
    volatile uint32_t *r = Ov.regs;
    uint32_t pt, sz;
    double ow, oh, used_w, used_h, sx, sy;
    float uv[4];
    MTLViewport at;

    if (!overlay_upload())
        return 0;
    pt = PVIDEO_REG(r, PVIDEO_POINT_OUT);
    sz = PVIDEO_REG(r, PVIDEO_SIZE_OUT);
    ow = sz & 0xFFFu;
    oh = (sz >> 16) & 0xFFFu;
    if (ow < 1 || oh < 1 || frame_w < 1 || frame_h < 1)
        return 0;
    /* DS_DX / DT_DY: source pixels per screen pixel, 12.20 fixed point */
    used_w = round((ow - 1) * PVIDEO_REG(r, PVIDEO_DS_DX) / 1048576.0) + 1;   /* last pixel sampled, plus one */
    used_h = round((oh - 1) * PVIDEO_REG(r, PVIDEO_DT_DY) / 1048576.0) + 1;
    uv[0] = 0;
    uv[1] = 0;
    uv[2] = (float)fmin(1.0, used_w / Ov.w);
    uv[3] = (float)fmin(1.0, used_h / Ov.h);
    sx = area.width / frame_w;
    sy = area.height / frame_h;
    if (nv2a_mtl_overlay_43 && frame_w > frame_h * 4.0 / 3.0) {   /* the title's 4:3 display in the wider picture */
        area.originX += (frame_w - frame_h * 4.0 / 3.0) / 2.0 * sx;
        frame_w = frame_h * 4.0 / 3.0;
    }
    at = (MTLViewport){ area.originX + (pt & 0xFFFu) * sx, area.originY + ((pt >> 16) & 0xFFFu) * sy, ow * sx, oh * sy,
                        0, 1 };
    textured_quad(Ov.tex[R.cur], dst, 0, uv, at, 0, QUAD_PRESENT);
    return 1;
}

/* A frame dump as the player sees it: the shown target (black 640x480 before the first one) with the video overlay
 * drawn over it, at the target's stored size. */
static void dump_composed(const char *path)
{
    static id<MTLTexture> out;
    RenderTarget *t = R.drawn && R.shown_target >= 0 ? &g_targets[R.shown_target] : NULL;
    uint32_t w = t ? t->store_w : 640, h = t ? t->store_h : 480;
    MTLViewport all = { 0, 0, w, h, 0, 1 };
    if (!out || out.width != w || out.height != h)
        out = new_texture(MTLPixelFormatBGRA8Unorm, w, h, MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
    if (!out)
        return;
    textured_quad(t ? t->tex : nil, out, 0, kWholeUV, all, 1, QUAD_PLAIN);
    overlay_draw(out, all, t ? (double)t->title_w / t->aa_x : 640, t ? (double)t->title_h / t->aa_y : 480);
    write_texture_bmp(out, path);
}

static atomic_uint g_movie_frames;       /* nv2a_mtl_movie_frame calls since the last present */
static unsigned g_movie_hold;            /* render thread: presents still laid out at 4:3 */

void nv2a_mtl_movie_frame(void)
{
    atomic_fetch_add_explicit(&g_movie_frames, 1, memory_order_relaxed);
}

/* Compose the frame as the player sees it into dst (the drawable's texture, or the offscreen one): the shown picture
 * with the present pass's effects, the video overlay, the FPS counter (count_fps: this frame counts as presented),
 * the presented shots due (take_shots), the host's overlay hook. from_flip: the title's frame, shown at the shape it was
 * drawn for; a movie on the video overlay without flips has no frame and follows the Picture row at once. 1, or 2 with
 * the video overlay. */
static int compose_frame(id<MTLTexture> dst, int from_flip, int count_fps, int take_shots)
{
    int shown = 1;
    double win_w = (double)dst.width, win_h = (double)dst.height;
    close_render();
    close_blit();
    if (R.drawn && R.shown_target >= 0) {
        RenderTarget *t = &g_targets[R.shown_target];
        double pic_w = (double)t->title_w / t->aa_x, pic_h = (double)t->title_h / t->aa_y;
        MTLViewport area = { 0, 0, 0, 0, 0, 1 };
        if (xbox_video_widescreen()) {
            if (g_movie_hold)
                pic_w = pic_h * 4.0 / 3.0;               /* a movie drawn over the whole frame: at its 4:3 shape */
            else if (pic_w < 1.5 * pic_h)
                pic_w = pic_h * (from_flip ? xbox_video_shown_aspect() : xbox_video_aspect());   /* the whole picture, at its shape: never cut */
        }
        nv2a_post_present_area(win_w, win_h, pic_w, pic_h, &area.originX, &area.originY, &area.width, &area.height);
        textured_quad(t->tex, dst, 0, kWholeUV, area, 1, QUAD_PRESENT);
        shown += overlay_draw(dst, area, pic_w, pic_h);
    } else {
        MTLViewport area = { 0, 0, 0, 0, 0, 1 };
        textured_quad(nil, dst, 0, NULL, (MTLViewport){ 0 }, 1, QUAD_PLAIN);
        nv2a_post_present_area(win_w, win_h, 640, 480, &area.originX, &area.originY, &area.width, &area.height);
        shown += overlay_draw(dst, area, 640, 480);
    }
    nv2a_post_fps_counter(R.cb, dst, count_fps);
    if (take_shots) {
        MtlShot s;
        while (shot_take(1, &s))
            write_shot(&s, dst, " (presented)");
    }
    if (nv2a_mtl_overlay_hook)
        nv2a_mtl_overlay_hook((__bridge void *)R.cb, (__bridge void *)dst);
    return shown;
}

/* With no drawable (display asleep, lid shut) or no drawable size, and the overlay's shot on: a private texture to
 * compose into, so scripted shots still come. Its size: the drawable's, else the shown picture's stored size, else
 * 640x480 (mu_offscreen_size); made at the first use and again when the size changes. */
static id<MTLTexture> offscreen_frame(CGSize size)
{
    static id<MTLTexture> tex;
    RenderTarget *t = R.drawn && R.shown_target >= 0 ? &g_targets[R.shown_target] : NULL;
    uint32_t w, h;
    mu_offscreen_size(size.width, size.height, t ? t->store_w : 0, t ? t->store_h : 0, &w, &h);
    if (!tex || tex.width != w || tex.height != h) {
        tex = new_texture(MTLPixelFormatBGRA8Unorm, w, h, MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget);
        if (tex)
            SAY("present: no drawable; composing offscreen at %ux%u for the shots\n", w, h);
    }
    return tex;
}

/* Present the shown picture (and the video overlay over it). 0: not shown on screen; 1: presented; 2: with the
 * overlay. With no drawable (or no drawable size) and the overlay shot on, the frame is composed offscreen and not
 * presented: it does not count for the FPS counter and returns 0, so the idle overlay path keeps a pending shot as
 * before. The same for a flip a presented shot waits for: it is taken from its own frame, seen or not. from_flip: called from the title's flip (else the idle video-overlay path). Headless runs
 * (RECOMP_VK_HEADLESS: no layer) never get here (flip), as before. */
static int present(int from_flip)
{
    int shown, plan, size_ok, shots = from_flip && composed_shot_waits();
    id<CAMetalDrawable> drawable = nil;
    id<MTLTexture> dst;
    CGSize size;
    double refresh, target = 0.0;
    nv2a_mtl_host_gate();
    size = R.layer.drawableSize;
    size_ok = size.width >= 1 && size.height >= 1;
    if (size_ok) {
        nv2a_post_before_drawable();
        drawable = [R.layer nextDrawable];
        /* lay out in the drawable's own pixels: right after a full-screen switch the layer can still report the
         * window's size while the drawable is already the screen's (the picture filled only its top-left part) */
        if (drawable && (drawable.texture.width < 1 || drawable.texture.height < 1))
            drawable = nil;
    }
    plan = mu_present_plan(size_ok, drawable != nil, Opt.overlay_shot || shots);
    if (plan == MU_PRESENT_SKIP)
        return 0;                        /* nothing shown: the movie hold and its pending calls stay */
    dst = plan == MU_PRESENT_DRAWABLE ? drawable.texture : offscreen_frame(size);
    if (!dst)
        return 0;
    if (mu_present_shows(plan))
        g_movie_hold = mu_movie_hold(g_movie_hold, atomic_exchange(&g_movie_frames, 0) != 0, Opt.movie43_hold);
    shown = compose_frame(dst, from_flip, mu_present_counts_fps(plan), shots);
    if (plan != MU_PRESENT_DRAWABLE)
        return mu_present_result(plan, shown);
    if (nv2a_post_pace_mode() != 0 || Opt.fps_log)
        [drawable addPresentedHandler:R.presented_cb];
    refresh = nv2a_post_pace_mode() == 2 ? nv2a_post_refresh() : 0.0;
    if (refresh > 0.0) {
        /* paced (mtl_pace.h): at a set number of refreshes after the vblank that retired this flip, the last one */
        struct timespec ts;
        long long mono_us;
        double vblank;
        unsigned gen;
        int lead;
        static int said = MTL_PACE_LEAD_START;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        mono_us = (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
        vblank = CACurrentMediaTime() + (double)(xbox_vblank_next_us() - xbox_vblank_period_us() - mono_us) * 1e-6;
        pthread_mutex_lock(&R.pace_lock);
        target = mtl_pace_target(&R.pace, vblank, refresh, atomic_load(&R.pace_shown));
        gen = R.pace.gen;
        lead = R.pace.lead;
        pthread_mutex_unlock(&R.pace_lock);
        if (lead != said)
            SAY("present: %d refreshes after the vblank\n", lead);
        said = lead;
        [R.cb addCompletedHandler:^(id<MTLCommandBuffer> cb) {
            int ok = cb.status == MTLCommandBufferStatusCompleted && cb.GPUEndTime > 0.0;
            pthread_mutex_lock(&R.pace_lock);
            mtl_pace_ready(&R.pace, gen, ok ? target - cb.GPUEndTime : -1.0, refresh);
            pthread_mutex_unlock(&R.pace_lock);
        }];
        [drawable addPresentedHandler:^(id<MTLDrawable> d) {
            if (d.presentedTime <= 0.0)
                return;
            atomic_store(&R.pace_shown, d.presentedTime);
            pthread_mutex_lock(&R.pace_lock);
            mtl_pace_shown(&R.pace, gen, target, d.presentedTime, refresh);
            pthread_mutex_unlock(&R.pace_lock);
        }];
    }
    present_log(drawable, target);
    if (refresh > 0.0)
        [R.cb presentDrawable:drawable atTime:target - 0.0005];
    else if (nv2a_post_pace_mode() == 2)
        [R.cb presentDrawable:drawable afterMinimumDuration:nv2a_post_pace_hold()];
    else
        [R.cb presentDrawable:drawable];
    return shown;
}

static void print_notes(void)
{
    for (; Note.fog_shown < Note.fog_count; Note.fog_shown++) {
        const uint32_t *f = Note.fog[Note.fog_shown];
        fprintf(stderr, "[metal] fog unit enabled (mode %X gen %X params %X %X)%s\n", f[0], f[1], f[2], f[3],
                Opt.fog ? "" : ": not emulated (RECOMP_MTL_FOG=0)");
    }
    if (Note.wbuf && !Note.wbuf_shown) {
        Note.wbuf_shown = 1;
        fprintf(stderr, "[metal] W-buffer depth in use (CONTROL0 %08X): depth is %s\n", Note.wbuf_ctl,
                Opt.wdepth ? "w / zmax" : "stored as z/w (RECOMP_MTL_WDEPTH=0)");
    }
    if (Note.poly && !Note.poly_shown) {
        Note.poly_shown = 1;
        fprintf(stderr, "[mtl] polygon offset in use (scale %g, bias %g; target scale %g)\n", Note.poly_scale,
                Note.poly_bias, Note.poly_target);
    }
    for (; Note.border_shown < Note.border_count; Note.border_shown++)
        fprintf(stderr, "[metal] border addressing: stage %u s/t %u colour %08X\n", Note.border[Note.border_shown][0],
                Note.border[Note.border_shown][1], Note.border[Note.border_shown][2]);
    if (Note.partial_clear && !Note.partial_shown) {
        Note.partial_shown = 1;
        SAY("clear with a partial colour mask (0x%X) not done yet\n", Note.partial_mask);
    }
    if (Opt.probe) {
        for (int t = 0; t < 4; t++) {
            uint32_t fresh = Note.modes_seen[t] & ~Note.modes_shown[t];
            for (int m = 0; m < 32; m++)
                if (fresh & (1u << m))
                    fprintf(stderr, "[probe] frame %u: stage %d uses texture mode %d%s\n", R.frame, t, m,
                            m >= 6 && m <= 18 && m != 15 && m != 16 ? " (bump/BRDF/dot: sampled as 2D)" : "");
            Note.modes_shown[t] |= fresh;
        }
        if (R.frame % 600 == 0 && (Note.partial_clears || Note.both_culled))
            fprintf(stderr, "[probe] frame %u: partial colour clears %u (masks %04X), front-and-back culled draws %u "
                    "(%u with stencil)\n", R.frame, Note.partial_clears, Note.partial_masks, Note.both_culled,
                    Note.both_culled_stencil);
    }
}

/* A render target whose guest memory the title has written since the target was made is memory freed and reused
 * (a texture loaded, a movie frame decoded): it is no longer that target. Kept, it stood in for the new texture at
 * that address -- after a FlatOut 2 stunt the menu's backdrop and video sampled the stunt's white-cleared shadow
 * targets instead (play test 4, 2026-12-18). A later draw into the address makes a fresh target. */
static void retire_overwritten_targets(void)
{
    static int said;
    for (int i = 0; i < TARGET_SLOTS; i++) {
        RenderTarget *t = &g_targets[i];
        if (!t->live || i == R.shown_target || i == Enc.target || target_digest(t) == t->guest_digest)
            continue;
        if (said++ < 20)
            fprintf(stderr, "[mtl] frame %u: surface 0x%08X (%ux%u) overwritten by the title; no longer a render "
                    "target\n", R.frame, t->addr, t->title_w, t->title_h);
        t->live = 0;
        t->tex = nil;
    }
}

/* RECOMP_MTL_PROBE: does guest code write into memory the GPU renders to? */
static void probe_target_memory(void)
{
    static uint32_t digest[TARGET_SLOTS], at_addr[TARGET_SLOTS];
    if (R.frame % 60)
        return;
    for (int i = 0; i < TARGET_SLOTS; i++) {
        RenderTarget *t = &g_targets[i];
        uint32_t d;
        if (!t->live)
            continue;
        d = mu_hash_full(guest_ptr(t->addr), 4096);
        if (at_addr[i] == t->addr && digest[i] != d)
            fprintf(stderr, "[probe] frame %u: guest memory under surface 0x%08X (%ux%u) changed\n", R.frame, t->addr,
                    t->title_w, t->title_h);
        at_addr[i] = t->addr;
        digest[i] = d;
    }
}

static void frame_logs(double now)
{
    double interval = R.prev_flip_ms > 0 ? now - R.prev_flip_ms : 0;
    MpFrameStats ps;
    mp_take_frame_stats(&ps);
    /* staging: a line for each frame whose ring was full (first 20), totals in the stats line */
    if ((FrameStat.spills || FrameStat.flushes || FrameStat.dropped) && Note.staging_lines < 20) {
        Note.staging_lines++;
        fprintf(stderr, "[mtl] frame %u: staging ring (%u MB) full: %u spare buffers, %u GPU flushes, %u dropped\n",
                R.frame, ARENA_BYTES >> 20, FrameStat.spills, FrameStat.flushes, FrameStat.dropped);
    }
    Run.spills += FrameStat.spills;
    Run.flushes += FrameStat.flushes;
    Run.dropped += FrameStat.dropped;
    Run.skipped += ps.skipped;
    Run.worst_wait_ms = fmax(Run.worst_wait_ms, ps.wait_ms);
    if (Opt.fps_log && R.prev_flip_ms > 0)
        nv2a_ft_flip(interval);
    if (now - R.hitch_window_ms > 10000.0) {
        R.hitch_window_ms = now;
        R.hitch_lines = 0;
    }
    if (interval > 50.0 && R.hitch_lines < 30) {
        R.hitch_lines++;
        fprintf(stderr, "[hitch] frame %u: %.0f ms -- %u programs compiled (%.0f ms), %u textures %.1f MB (%.0f ms), "
                "%u draws, %u pipelines (%.0f ms); %u waits for shaders (%.0f ms), %u draws skipped\n", R.frame,
                interval, ps.programs, ps.program_ms, FrameStat.uploads, FrameStat.upload_mb, FrameStat.upload_ms,
                FrameStat.draws, ps.pipelines, ps.pipeline_ms, ps.waited, ps.wait_ms, ps.skipped);
    }
    R.fps_frames++;
    if (Opt.fps_log) {
        if (R.fps_window_ms <= 0) {
            R.fps_window_ms = now;
        } else if (now - R.fps_window_ms >= 10000.0) {
            double secs = (now - R.fps_window_ms) / 1000.0;
            char vb[128];
            xbox_vblank_report(secs, vb, sizeof vb);
            fprintf(stderr, "[fps] %.1f fps (frame %u), %s\n", R.fps_frames / secs, R.frame, vb);
            pthread_mutex_lock(&R.gpu_lock);
            fprintf(stderr, "[gpu] command buffers: %.2f ms average, %.2f ms maximum, %u completed (GPU execution, "
                    "excludes queue wait); %.0f MB in use\n", R.gpu_frames ? R.gpu_total_ms / R.gpu_frames : 0.0,
                    R.gpu_peak_ms, R.gpu_frames, R.dev.currentAllocatedSize / 1048576.0);
            R.gpu_total_ms = R.gpu_peak_ms = 0;
            R.gpu_frames = 0;
            pthread_mutex_unlock(&R.gpu_lock);
            nv2a_ft_report(secs);
            R.fps_window_ms = now;
            R.fps_frames = 0;
        }
    }
    if (Opt.draw_stats && R.frame % 300 == 0) {
        static uint32_t since;
        uint32_t n = R.frame - since ? R.frame - since : 1;
        fprintf(stderr, "[mtl] per frame: %u draws -> %u draw calls (%u instances appended), %u passes (%u split by "
                "blits, %u without depth), load %.1f MB store %.1f MB, %.2f cube faces copied\n", Stat.draws / n,
                Stat.calls / n, Stat.appended / n, Stat.passes / n, Stat.blit_splits / n, Stat.depthless / n,
                Stat.load_mb / n, Stat.store_mb / n, (double)Stat.cube_faces / n);
        fprintf(stderr, "[mtl] last %u frames: staging %u spare buffers, %u GPU flushes, %u dropped; shader waits "
                "worst %.0f ms in a frame, %u draws skipped\n", n, Run.spills, Run.flushes, Run.dropped,
                Run.worst_wait_ms, Run.skipped);
        fprintf(stderr, "[mtl] per frame: %u draws may discard a pixel, %u of them only by the clip range; "
                "%u with a clip range other than the full one\n", Stat.may_discard / n, Stat.range_only / n,
                Stat.range_partial / n);
        memset(&Stat, 0, sizeof Stat);
        memset(&Run, 0, sizeof Run);
        since = R.frame;
    }
    memset(&FrameStat, 0, sizeof FrameStat);
}

static void hold_frame_cap(void)
{
    static double last;
    double gap;
    if (!Opt.fps_cap)
        return;
    gap = 1000.0 / Opt.fps_cap;
    for (;;) {
        double left = last + gap - now_ms();
        struct timespec ts;
        if (last <= 0 || left <= 0)
            break;
        ts.tv_sec = (time_t)(left / 1000.0);
        ts.tv_nsec = (long)((left - ts.tv_sec * 1000.0) * 1e6);
        nanosleep(&ts, NULL);
    }
    last = now_ms();
}

static void flip(void)
{
    @autoreleasepool {
    double now, k;
    if (!ensure_ready())
        return;
    hold_frame_cap();
    release_held();
    repeat_switch_frame();
    __atomic_store_n(&R.frame, R.frame + 1, __ATOMIC_RELAXED);   /* shot_add reads it on other threads */
    now = now_ms();
    if (R.first_flip_ms <= 0)
        R.first_flip_ms = now;
    if (Opt.trace_budget > 0) {
        Opt.trace_budget--;
        fprintf(stderr, "  [MTLT] flip %u\n", R.frame);
    }
    frame_logs(now);
    blur_window();
    R.prev_flip_ms = now;
    close_render();
    close_blit();
    xbox_video_flip(nv2a_pb_swap_fence());   /* this frame's shape, for the surfaces' size and the present */
    if (nv2a_post_scale_flip(R.scale, R.layer ? R.layer.drawableSize.height : 0, &k))
        resize_targets(k);
    write_dumps();
    if (!R.headless)                     /* headless (RECOMP_VK_HEADLESS): no present, no offscreen frame */
        present(1);
    pthread_mutex_lock(&g_shot_lock);
    mtl_shot_missed(&g_shots, nv2a_pb_swap_fence());
    pthread_mutex_unlock(&g_shot_lock);
    {
        NvPostSurf ps = { 0 };
        if (R.shown_target >= 0) {
            RenderTarget *t = &g_targets[R.shown_target];
            ps = (NvPostSurf){ t, t->tex, t->store_w, t->store_h, &t->version };
        }
        nv2a_post_flip(R.shown_target >= 0 ? &ps : NULL);
    }
    mp_flip();
    retire_overwritten_targets();
    opaque_views_forget();
    if (Opt.probe)
        probe_target_memory();
    print_notes();
    close_render();
    close_blit();
    nv2a_mtl_host_gate();
    if (R.upload) {
        close_upload_blit();
        submit(R.upload, 0, 0);
        R.upload = nil;
    }
    submit(R.cb, 1, 1);
    R.cb = nil;
    next_frame_slot();
    }
}

/* The register thread, every pass: a movie on the overlay with no flips from the title is presented here, once a
 * refresh. While the title flips, present() draws the overlay with its frames. */
static void overlay_tick(volatile uint32_t *regs)
{
    double now;
    int showing, shown;
    MtlShot shot;

    Ov.regs = regs;
    showing = pvideo_showing(regs);
    if (!showing)
        Ov.said_this = 0;
    if (R.headless || (!showing && !Ov.was_showing))
        return;
    now = now_ms();
    /* The title flips: present() draws the overlay with its frames. */
    if (now - R.prev_flip_ms < 100.0 || now - Ov.last_ms < 1000.0 / 60.0)
        return;
    if (!ensure_ready())
        return;
    Ov.was_showing = showing;           /* stopped: present once more, the picture without it */
    Ov.last_ms = now;
    @autoreleasepool {
        release_held();
        close_render();
        close_blit();
        /* RECOMP_GL_DUMP: with no flips R.frame stands still, so these dumps are numbered by the frame and the
         * overlay's presents since (<stem><frame>_ov<present>) */
        if (showing && Opt.dump_stem[0] && ++Ov.presents % (uint32_t)Opt.dump_period == 0) {
            char path[700];
            snprintf(path, sizeof path, "%s%05u_ov%05u.bmp", Opt.dump_stem, R.frame, Ov.presents);
            dump_composed(path);
            nv2a_ft_dump_written();
        }
        shown = present(0);
        /* a shot of the next picture is the movie frame on screen; one of a step's flip waits for that flip */
        while (shown == 2 && Ov.rows && shot_take(0, &shot)) {
            char path[700];
            snprintf(path, sizeof path, "%s.bmp", shot.stem);
            fprintf(stderr, "[shot] overlay: %s%s\n", path,
                    mu_write_bmp(path, Ov.rows, Ov.w, Ov.h, (size_t)Ov.w * 4) ? "" : " could not be written");
        }
        if (R.upload) {
            close_upload_blit();
            submit(R.upload, 0, 0);
            R.upload = nil;
        }
        submit(R.cb, 1, 1);
        R.cb = nil;
        next_frame_slot();
    }
}

/* ======================================================================
 * Registration, quit
 * ====================================================================== */

static void draw_cpu_unused(const Nv2aSurface *s, const Nv2aBatch *b) { (void)s; (void)b; }

/* A 2D copy (CopyRects) out of a render target: its pixels exist only here. The destination becomes a render target
 * at its address (grown or made as a draw would), so the title's later bind of that memory as a texture samples the
 * copied pixels. 0 when the source is no render target (the executor copies the guest bytes). */
static int copy_rect(const Nv2aCopyRect *c)
{
    @autoreleasepool {
    Nv2aSurface ds;
    RenderTarget *src, *dst;
    MuRect from, to;
    id<MTLTexture> src_tex;
    uint32_t w = c->w, h = c->h;
    int si, di, dst_known;
    if (!c->bpp || !c->dst_pitch || !ensure_ready() || (si = target_lookup(c->src_va)) < 0)
        return 0;
    /* A new destination target starts black: only make one when the copy fills every row it spans from the
     * left edge (a whole-surface copy); a part copy into plain memory keeps the guest's bytes (CPU copy). */
    dst_known = target_lookup(c->dst_va) >= 0;
    /* the part of the source the target holds; the destination shrinks by the same amount (one to one) */
    if (c->sx >= g_targets[si].title_w || c->sy >= g_targets[si].title_h)
        return 0;
    if (w > g_targets[si].title_w - c->sx)
        w = g_targets[si].title_w - c->sx;
    if (h > g_targets[si].title_h - c->sy)
        h = g_targets[si].title_h - c->sy;
    if (!dst_known && (c->dx || c->dy || (uint64_t)w * c->bpp < c->dst_pitch))
        return 0;
    release_held();
    g_targets[si].used_frame = R.frame;  /* not the slot the destination takes */
    memset(&ds, 0, sizeof ds);
    ds.color_va = c->dst_va;
    ds.width = c->dx + w;
    ds.height = c->dy + h;
    ds.pitch = c->dst_pitch;
    ds.bytes_per_pixel = c->bpp;
    ds.aa_sx = ds.aa_sy = 1;
    di = c->dst_va == c->src_va ? si : target_for(&ds, c->dst_va);   /* within one surface: as it is */
    if (di < 0)
        return 0;
    if (!g_targets[si].live || g_targets[si].addr != c->src_va) {   /* the source's slot went to the destination */
        if (!dst_known)
            g_targets[di].live = 0;      /* not filled: the guest's bytes stay what the destination shows */
        return 0;
    }
    src = &g_targets[si];
    dst = &g_targets[di];
    from = mu_rect_to_stored((MuRect){ c->sx, c->sy, c->sx + w, c->sy + h }, src->title_w, src->title_h,
                             src->store_w, src->store_h);
    to = mu_rect_to_stored((MuRect){ c->dx, c->dy, c->dx + w, c->dy + h }, dst->title_w, dst->title_h,
                           dst->store_w, dst->store_h);
    if (from.x1 <= from.x0 || from.y1 <= from.y0 || to.x1 <= to.x0 || to.y1 <= to.y0)
        return 1;
    src_tex = si == di ? self_sample_copy(si) : src->tex;   /* within one surface: from a copy */
    if (Enc.target == di)
        close_render();
    if (from.x1 - from.x0 == to.x1 - to.x0 && from.y1 - from.y0 == to.y1 - to.y0) {
        [frame_blit_encoder() copyFromTexture:src_tex sourceSlice:0 sourceLevel:0
                                 sourceOrigin:MTLOriginMake(from.x0, from.y0, 0)
                                   sourceSize:MTLSizeMake(from.x1 - from.x0, from.y1 - from.y0, 1)
                                    toTexture:dst->tex destinationSlice:0 destinationLevel:0
                            destinationOrigin:MTLOriginMake(to.x0, to.y0, 0)];
        close_blit();
    } else {
        const float uv[4] = { (float)from.x0 / src->store_w, (float)from.y0 / src->store_h,
                              (float)from.x1 / src->store_w, (float)from.y1 / src->store_h };
        textured_quad(src_tex, dst->tex, 0, uv, (MTLViewport){ to.x0, to.y0, to.x1 - to.x0, to.y1 - to.y0, 0, 1 }, 0,
                      QUAD_PLAIN);
    }
    dst->version++;
    dst->used_frame = R.frame;
    if (Opt.surf_log || Opt.log_creates)
        SAY("copy %ux%u from surface 0x%08X (%u,%u) to 0x%08X (%u,%u)\n", c->w, c->h, c->src_va, c->sx, c->sy,
            c->dst_va, c->dx, c->dy);
    return 1;
    }
}

static const Nv2aBackend kMetalBackend = { clear, draw_cpu_unused, flip, draw_raw, NV2A_BACKEND_RAW_DIRECT, copy_rect };

void nv2a_mtl_install(void)
{
    nv2a_backend_register(&kMetalBackend);
    __atomic_store_n(&nv2a_idle_hook, overlay_tick, __ATOMIC_RELEASE);
    fprintf(stderr, "[BOOT] NV2A Metal renderer registered\n");
}

void nv2a_mtl_wait_gpu(int timeout_ms)
{
    double t0 = now_ms();
    while (__atomic_load_n(&R.completed, __ATOMIC_ACQUIRE) < __atomic_load_n(&R.committed, __ATOMIC_ACQUIRE) &&
           now_ms() - t0 < timeout_ms) {
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    pthread_mutex_lock(&g_shot_lock);
    for (unsigned i = 0; i < g_shots.n; i++)
        fprintf(stderr, "[shot] not taken, the game quit before its flip: %s\n", g_shots.item[i].stem);
    pthread_mutex_unlock(&g_shot_lock);
    mp_finish(2000);
}
