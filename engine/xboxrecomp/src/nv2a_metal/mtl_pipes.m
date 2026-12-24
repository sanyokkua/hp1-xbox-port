/*
 * mtl_pipes.m -- shader programs and render pipelines (see mtl_pipes.h).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * A program is a vertex library and a pixel library. Each library is compiled once per
 * distinct source text, so programs that share a vertex program or a combiner state share
 * that half. A pipeline asked for while its libraries compile starts when both have finished,
 * whatever the render thread does meanwhile: a draw that ran out of budget loses one compile's
 * time, not two. Handlers only publish a result (an atomic state) and signal one semaphore; the
 * render thread picks results up at its next lookup, or while it waits. The tables, the records
 * and the statistics are the render thread's alone.
 *
 * Record payloads (little endian, inside mtl_cachefile records):
 *   PROG  u32 instruction count (0: fixed function) | shader variant (XL_VAR_*) << 16, u32 combiner state[37],
 *         u32 ins[count][4]
 *   A variant's program id is the plain one mixed with the variant (variant_pid).
 *   PIPE  u64 program id, u32 combiner state[37], u8 blend, src, dst, op, mask, depth, fmt[16], u8 0, 0
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mtl_cachefile.h"
#include "mtl_pipes.h"

#define SAY(...) fprintf(stderr, "  [MTL] " __VA_ARGS__)

enum { JOB_RUNNING = 1, JOB_DONE = 2, JOB_BROKEN = 3 };

@interface MpLibrary : NSObject {
@public
    int state;                       /* atomic: JOB_* */
    id<MTLFunction> fn;              /* its entry point, once JOB_DONE */
    dispatch_group_t finished;       /* empty once state has left JOB_RUNNING */
}
@end
@implementation MpLibrary
@end

@interface MpProgramObj : NSObject {
@public
    XlCombState cs;
    uint64_t id_;
    uint32_t count;
    uint32_t *ins;
    uint32_t var;                    /* XL_VAR_* */
    MpLibrary *vert, *frag;          /* nil: the text could not be generated */
}
@end
@implementation MpProgramObj
- (void)dealloc { free(ins); }
@end

@interface MpPipelineObj : NSObject {
@public
    MpPipeKey key;
    int state;                       /* atomic: JOB_* */
    id<MTLRenderPipelineState> pso;
}
@end
@implementation MpPipelineObj
@end

/* ======================================================================
 * Hash table: 64-bit key -> object pointer, linear probing, doubles at half load
 * ====================================================================== */

typedef struct {
    uint64_t *keys;
    void **vals;
    uint32_t size, used;
} Table;

static void table_insert(Table *tb, uint64_t key, void *val);

static void table_resize(Table *tb)
{
    Table old = *tb;
    tb->size = old.size ? old.size * 2 : 1024;
    tb->keys = calloc(tb->size, sizeof *tb->keys);
    tb->vals = calloc(tb->size, sizeof *tb->vals);
    tb->used = 0;
    for (uint32_t i = 0; i < old.size; i++)
        if (old.vals[i])
            table_insert(tb, old.keys[i], old.vals[i]);
    free(old.keys);
    free(old.vals);
}

static void table_insert(Table *tb, uint64_t key, void *val)
{
    uint32_t i;
    if (2 * (tb->used + 1) > tb->size)
        table_resize(tb);
    i = (uint32_t)key & (tb->size - 1);
    while (tb->vals[i])
        i = (i + 1) & (tb->size - 1);
    tb->keys[i] = key;
    tb->vals[i] = val;
    tb->used++;
}

/* Every entry with this key, in turn: pass *pos = -1 first. */
static void *table_next(const Table *tb, uint64_t key, int64_t *pos)
{
    uint32_t i;
    if (!tb->size)
        return NULL;
    i = *pos < 0 ? (uint32_t)key & (tb->size - 1) : ((uint32_t)*pos + 1) & (tb->size - 1);
    for (; tb->vals[i]; i = (i + 1) & (tb->size - 1))
        if (tb->keys[i] == key) {
            *pos = i;
            return tb->vals[i];
        }
    return NULL;
}

static uint64_t mix_bytes(uint64_t seed, const void *data, size_t n)
{
    const uint8_t *p = data;
    uint64_t h = seed ^ 0x6a09e667f3bcc908ull;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001b3ull;
    }
    return h ^ (h >> 29);
}

/* ======================================================================
 * State
 * ====================================================================== */

static struct {
    MpConfig cfg;
    NSMutableArray *keep;               /* owns every object */
    Table libraries, programs, pipelines;
    MpProgramObj *recent_program;
    MpPipelineObj *recent_pipeline;
    dispatch_semaphore_t progress;      /* signalled by every finished job */
    int jobs;                           /* atomic: jobs running */
    int prewarming;
    double waited_this_frame;           /* ms of the frame's compile-wait budget used */
    uint32_t hundreds_logged;
    MpFrameStats frame;
    /* record file: opened on the render thread at start; after that only the writer queue
     * touches `file`. The pending bytes are shared, under `pending_lock`. */
    CacheFile file;
    int have_file;
    dispatch_queue_t writer;
    pthread_mutex_t pending_lock;
    uint8_t *pending;
    size_t pending_len, pending_cap;
} G = { .pending_lock = PTHREAD_MUTEX_INITIALIZER };

static double clock_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void job_started(void) { __atomic_add_fetch(&G.jobs, 1, __ATOMIC_ACQ_REL); }

static void job_finished(void)
{
    __atomic_sub_fetch(&G.jobs, 1, __ATOMIC_ACQ_REL);
    dispatch_semaphore_signal(G.progress);
}

/* ======================================================================
 * Records
 * ====================================================================== */

static void note_record(uint32_t tag, const void *head, size_t head_len, const void *tail, size_t tail_len)
{
    uint8_t stack[1024], *tmp = stack;
    size_t n = head_len + tail_len;
    if (!G.have_file || G.prewarming)
        return;
    if (n > sizeof stack && !(tmp = malloc(n)))
        return;
    memcpy(tmp, head, head_len);
    if (tail_len)
        memcpy(tmp + head_len, tail, tail_len);
    pthread_mutex_lock(&G.pending_lock);
    cf_pack(&G.pending, &G.pending_len, &G.pending_cap, tag, tmp, (uint32_t)n);
    pthread_mutex_unlock(&G.pending_lock);
    if (tmp != stack)
        free(tmp);
}

/* On the writer queue: write whatever is pending. */
static void drain_pending(void)
{
    uint8_t *buf;
    size_t len;
    pthread_mutex_lock(&G.pending_lock);
    buf = G.pending;
    len = G.pending_len;
    G.pending = NULL;
    G.pending_len = G.pending_cap = 0;
    pthread_mutex_unlock(&G.pending_lock);
    if (len)
        cf_write(&G.file, buf, len);
    free(buf);
}

/* ======================================================================
 * Waiting for a compile within the frame's budget
 * ====================================================================== */

/* 1 when *state left JOB_RUNNING before the frame's wait budget ran out. All draws of a
 * frame share one budget (cfg.wait_ms, given back at the flip); once it is used up a
 * miss is skipped at once until the next frame. */
static int wait_for(const int *state)
{
    double t0, now, until;
    if (__atomic_load_n(state, __ATOMIC_ACQUIRE) != JOB_RUNNING)
        return 1;
    if (G.waited_this_frame >= G.cfg.wait_ms)
        return 0;
    t0 = now = clock_ms();
    until = t0 + (G.cfg.wait_ms - G.waited_this_frame);
    while (__atomic_load_n(state, __ATOMIC_ACQUIRE) == JOB_RUNNING && now < until) {
        dispatch_semaphore_wait(G.progress, dispatch_time(DISPATCH_TIME_NOW, (int64_t)((until - now) * 1e6)));
        now = clock_ms();
    }
    G.waited_this_frame += now - t0;
    G.frame.wait_ms += now - t0;
    return __atomic_load_n(state, __ATOMIC_ACQUIRE) != JOB_RUNNING;
}

/* ======================================================================
 * Libraries and programs
 * ====================================================================== */

static MpLibrary *library_for(const XlText *src, NSString *entry)
{
    uint64_t key = mix_bytes(0, src->buf, src->len);
    int64_t pos = -1;
    MpLibrary *l = (__bridge MpLibrary *)table_next(&G.libraries, key, &pos);
    NSString *text;
    int trace = G.cfg.trace;
    if (l)
        return l;
    l = [MpLibrary new];
    l->state = JOB_RUNNING;
    l->finished = dispatch_group_create();
    dispatch_group_enter(l->finished);
    [G.keep addObject:l];
    table_insert(&G.libraries, key, (__bridge void *)l);
    text = [[NSString alloc] initWithBytes:src->buf length:src->len encoding:NSUTF8StringEncoding];
    job_started();
    [G.cfg.dev newLibraryWithSource:text options:G.cfg.opts completionHandler:^(id<MTLLibrary> lib, NSError *err) {
        id<MTLFunction> fn = [lib newFunctionWithName:entry];
        if (fn) {
            l->fn = fn;
            __atomic_store_n(&l->state, JOB_DONE, __ATOMIC_RELEASE);
        } else {
            SAY("%s shader failed: %s\n", [entry isEqualToString:@"xl_pixel"] ? "fragment" : "vertex",
                lib ? "no entry point" : err.localizedDescription.UTF8String);
            if (trace)
                fprintf(stderr, "%s\n", text.UTF8String);
            __atomic_store_n(&l->state, JOB_BROKEN, __ATOMIC_RELEASE);
        }
        dispatch_group_leave(l->finished);
        job_finished();
    }];
    return l;
}

static uint64_t program_slot(const XlCombState *cs, uint64_t pid)
{
    return mix_bytes(pid * 0x9E3779B97F4A7C15ull, cs, sizeof *cs);
}

static MpProgramObj *program_find(const XlCombState *cs, uint64_t pid)
{
    int64_t pos = -1;
    void *v;
    uint64_t key = program_slot(cs, pid);
    while ((v = table_next(&G.programs, key, &pos))) {
        MpProgramObj *p = (__bridge MpProgramObj *)v;
        if (p->id_ == pid && !memcmp(&p->cs, cs, sizeof *cs))
            return p;
    }
    return nil;
}

/* A shader variant's program id: the plain id for variant 0, else mixed with the variant (never 0). */
static uint64_t variant_pid(uint64_t pid, unsigned var)
{
    uint64_t v;
    if (!var)
        return pid;
    v = pid ^ (0xD6E8FEB86659FD93ull * var);
    return v ? v : 1;
}

/* pid: already mixed with var. */
static MpProgramObj *program_start(const XlCombState *cs, uint64_t pid, const uint32_t (*ins)[4], unsigned count,
                                   unsigned var)
{
    MpProgramObj *p = [MpProgramObj new];
    XlText vert_text = { 0 }, pix_text = { 0 };
    int ok;
    p->cs = *cs;
    p->id_ = pid;
    p->var = var;
    p->count = count;
    if (count) {
        p->ins = malloc(count * 16u);
        memcpy(p->ins, ins, count * 16u);
    }
    ok = xl_emit_vertex_var(&vert_text, ins, count, var) && xl_emit_pixel_var(&pix_text, cs, G.cfg.atest_round, var);
    if (ok) {
        p->vert = library_for(&vert_text, @"xl_vertex");
        p->frag = library_for(&pix_text, @"xl_pixel");
    } else {
        SAY("shader generation failed (vertex program %016llX)\n", (unsigned long long)pid);
    }
    xl_text_release(&vert_text);
    xl_text_release(&pix_text);
    [G.keep addObject:p];
    table_insert(&G.programs, program_slot(cs, pid), (__bridge void *)p);
    {
        uint8_t head[4 + sizeof *cs];
        uint32_t tag = p->count | var << 16;
        memcpy(head, &tag, 4);
        memcpy(head + 4, cs, sizeof *cs);
        note_record(CF_TAG_PROGRAM, head, sizeof head, ins, count * 16u);
    }
    G.frame.programs++;
    return p;
}

static int program_state(const MpProgramObj *p)
{
    int vs = p->vert ? __atomic_load_n(&p->vert->state, __ATOMIC_ACQUIRE) : JOB_BROKEN;
    int fs = p->frag ? __atomic_load_n(&p->frag->state, __ATOMIC_ACQUIRE) : JOB_BROKEN;
    if (vs == JOB_BROKEN || fs == JOB_BROKEN)
        return JOB_BROKEN;
    return vs == JOB_DONE && fs == JOB_DONE ? JOB_DONE : JOB_RUNNING;
}

MpProgram *mp_program(const XlCombState *cs, uint64_t prog_id, const uint32_t (*ins)[4], unsigned count, unsigned var)
{
    uint64_t pid = variant_pid(prog_id, var);
    MpProgramObj *p = G.recent_program;
    if (!p || p->id_ != pid || memcmp(&p->cs, cs, sizeof *cs)) {
        p = program_find(cs, pid);
        if (!p) {
            double t0 = clock_ms();
            p = program_start(cs, pid, ins, count, var);
            G.frame.program_ms += clock_ms() - t0;
        }
        G.recent_program = p;
    }
    return program_state(p) == JOB_BROKEN ? NULL : (__bridge MpProgram *)p;
}

/* ======================================================================
 * Pipelines
 * ====================================================================== */

static MTLRenderPipelineDescriptor *pipeline_descriptor(const MpPipeKey *k)
{
    MpProgramObj *p = (__bridge MpProgramObj *)k->prog;
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    MTLVertexDescriptor *layout = [MTLVertexDescriptor vertexDescriptor];
    MTLRenderPipelineColorAttachmentDescriptor *color = d.colorAttachments[0];
    for (NSUInteger a = 0; a < 16; a++) {
        MTLVertexAttributeDescriptor *at = layout.attributes[a];
        MTLVertexBufferLayoutDescriptor *bl = layout.layouts[a];
        int constant = k->fmt[a] == MP_FMT_CONSTANT;
        at.bufferIndex = a;
        at.offset = 0;
        at.format = constant ? MTLVertexFormatFloat4 : (MTLVertexFormat)k->fmt[a];
        bl.stride = constant ? 16 : MTLBufferLayoutStrideDynamic;
        bl.stepFunction = constant ? MTLVertexStepFunctionConstant : MTLVertexStepFunctionPerVertex;
        bl.stepRate = constant ? 0 : 1;
    }
    d.vertexFunction = p->vert->fn;
    d.fragmentFunction = p->frag->fn;
    d.vertexDescriptor = layout;
    color.pixelFormat = MTLPixelFormatBGRA8Unorm;
    color.writeMask = k->mask;
    if (k->blend) {
        color.blendingEnabled = YES;
        color.sourceRGBBlendFactor = color.sourceAlphaBlendFactor = (MTLBlendFactor)k->src;
        color.destinationRGBBlendFactor = color.destinationAlphaBlendFactor = (MTLBlendFactor)k->dst;
        color.rgbBlendOperation = color.alphaBlendOperation = (MTLBlendOperation)k->op;
    }
    if (k->depth)
        d.depthAttachmentPixelFormat = d.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
    return d;
}

static void pipeline_finish(MpPipelineObj *n, id<MTLRenderPipelineState> pso)
{
    n->pso = pso;
    __atomic_store_n(&n->state, pso ? JOB_DONE : JOB_BROKEN, __ATOMIC_RELEASE);
    job_finished();
}

/* Any thread; both libraries have finished. */
static void pipeline_build(MpPipelineObj *n)
{
    if (program_state((__bridge MpProgramObj *)n->key.prog) != JOB_DONE) {
        pipeline_finish(n, nil);
        return;
    }
    [G.cfg.dev newRenderPipelineStateWithDescriptor:pipeline_descriptor(&n->key)
                                  completionHandler:^(id<MTLRenderPipelineState> pso, NSError *err) {
        if (!pso)
            SAY("pipeline creation failed: %s\n", err.localizedDescription.UTF8String);
        pipeline_finish(n, pso);
    }];
}

static MpPipelineObj *pipeline_start(const MpPipeKey *k, uint64_t slot)
{
    MpPipelineObj *n = [MpPipelineObj new];
    MpProgramObj *p = (__bridge MpProgramObj *)k->prog;
    n->key = *k;
    n->state = JOB_RUNNING;
    [G.keep addObject:n];
    table_insert(&G.pipelines, slot, (__bridge void *)n);
    job_started();
    if (program_state(p) != JOB_RUNNING) {
        pipeline_build(n);
    } else {                             /* after the one library, then after the other, in whatever order they finish */
        dispatch_queue_t q = dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0);
        MpLibrary *frag = p->frag;
        dispatch_group_notify(p->vert->finished, q, ^{
            dispatch_group_notify(frag->finished, q, ^{ pipeline_build(n); });
        });
    }
    {
        uint8_t rec[8 + sizeof(XlCombState) + 24];
        uint8_t *tail = rec + 8 + sizeof(XlCombState);
        memset(rec, 0, sizeof rec);
        memcpy(rec, &p->id_, 8);
        memcpy(rec + 8, &p->cs, sizeof p->cs);
        tail[0] = k->blend;
        tail[1] = k->src;
        tail[2] = k->dst;
        tail[3] = k->op;
        tail[4] = k->mask;
        tail[5] = k->depth;
        memcpy(tail + 6, k->fmt, 16);
        note_record(CF_TAG_PIPELINE, rec, sizeof rec, NULL, 0);
    }
    G.frame.pipelines++;
    return n;
}

id<MTLRenderPipelineState> mp_pipeline(const MpPipeKey *k)
{
    MpPipelineObj *e = G.recent_pipeline;
    if (!e || memcmp(&e->key, k, sizeof *k)) {
        uint64_t slot = mix_bytes(1, k, sizeof *k);
        int64_t pos = -1;
        void *v;
        e = nil;
        while (!e && (v = table_next(&G.pipelines, slot, &pos)))
            if (!memcmp(&((__bridge MpPipelineObj *)v)->key, k, sizeof *k))
                e = (__bridge MpPipelineObj *)v;
        if (!e) {
            double t0 = clock_ms();
            e = pipeline_start(k, slot);
            G.frame.pipeline_ms += clock_ms() - t0;
        }
        G.recent_pipeline = e;
    }
    if (__atomic_load_n(&e->state, __ATOMIC_ACQUIRE) == JOB_RUNNING) {
        MpProgramObj *p = (__bridge MpProgramObj *)k->prog;
        double t0 = clock_ms(), t1;
        int ok;
        G.frame.waited++;
        ok = wait_for(&p->vert->state) && wait_for(&p->frag->state);
        t1 = clock_ms();
        ok = ok && wait_for(&e->state);
        G.frame.program_ms += t1 - t0;
        G.frame.pipeline_ms += clock_ms() - t1;
        if (!ok) {
            G.frame.skipped++;
            return nil;
        }
    }
    return __atomic_load_n(&e->state, __ATOMIC_ACQUIRE) == JOB_DONE ? e->pso : nil;
}

/* ======================================================================
 * Start, prewarm, flip, quit
 * ====================================================================== */

/* The fixed-function vertex shader is the engine's own text, known before the game draws anything: start its compile
 * now (without and with the fog unit), so that no draw waits for it. */
static void start_fixed_vertex(void)
{
    static const unsigned vars[2] = { 0, XL_VAR_FOG };
    for (int i = 0; i < 2; i++) {
        XlText t = { 0 };
        if (xl_emit_vertex_var(&t, NULL, 0, vars[i]))
            library_for(&t, @"xl_vertex");
        xl_text_release(&t);
    }
}

void mp_init(const MpConfig *cfg)
{
    G.cfg = *cfg;
    G.keep = [NSMutableArray array];
    G.progress = dispatch_semaphore_create(0);
    if (cfg->record_file) {
        G.have_file = cf_open(&G.file, cfg->record_file);
        if (G.have_file && !G.file.writable)
            SAY("shader record file in use by another process: read only (%s)\n", cfg->record_file);
        G.writer = dispatch_queue_create("nv2a.mtl.records", DISPATCH_QUEUE_SERIAL);
    }
    start_fixed_vertex();
}

/* Block until no compile job is running (prewarm only). */
static void wait_all_jobs(void)
{
    double until = clock_ms() + 120000.0;
    while (__atomic_load_n(&G.jobs, __ATOMIC_ACQUIRE) > 0 && clock_ms() < until)
        dispatch_semaphore_wait(G.progress, dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC));
}

typedef struct {
    uint32_t programs, pipelines;
} WarmCount;

static void warm_program(uint32_t tag, const uint8_t *p, uint32_t len, void *ctx)
{
    WarmCount *wc = ctx;
    XlCombState cs;
    uint32_t count, var;
    uint32_t (*ins)[4] = NULL;
    uint64_t pid;
    if (tag != CF_TAG_PROGRAM || len < 4 + sizeof cs)
        return;
    memcpy(&count, p, 4);
    var = count >> 16;
    count &= 0xFFFFu;
    if (count > 136 || var > 0x7FFFu || len != 4 + sizeof cs + count * 16u)
        return;
    memcpy(&cs, p + 4, sizeof cs);
    if (count && !(ins = malloc(count * 16u)))
        return;
    if (count)
        memcpy(ins, p + 4 + sizeof cs, count * 16u);
    pid = variant_pid(count ? xl_prog_key((const uint32_t (*)[4])ins, count) : 0, var);
    if (!program_find(&cs, pid)) {
        program_start(&cs, pid, (const uint32_t (*)[4])ins, count, var);
        wc->programs++;
    }
    free(ins);
}

static void warm_pipeline(uint32_t tag, const uint8_t *p, uint32_t len, void *ctx)
{
    WarmCount *wc = ctx;
    XlCombState cs;
    uint64_t pid;
    MpProgramObj *prog;
    MpPipeKey k;
    const uint8_t *tail;
    if (tag != CF_TAG_PIPELINE || len != 8 + sizeof cs + 24)
        return;
    memcpy(&pid, p, 8);
    memcpy(&cs, p + 8, sizeof cs);
    prog = program_find(&cs, pid);
    if (!prog || program_state(prog) == JOB_BROKEN)
        return;
    tail = p + 8 + sizeof cs;
    memset(&k, 0, sizeof k);
    k.prog = (__bridge MpProgram *)prog;
    k.blend = tail[0];
    k.src = tail[1];
    k.dst = tail[2];
    k.op = tail[3];
    k.mask = tail[4];
    k.depth = tail[5];
    memcpy(k.fmt, tail + 6, 16);
    {
        uint64_t slot = mix_bytes(1, &k, sizeof k);
        int64_t pos = -1;
        void *v;
        while ((v = table_next(&G.pipelines, slot, &pos)))
            if (!memcmp(&((__bridge MpPipelineObj *)v)->key, &k, sizeof k))
                return;
        pipeline_start(&k, slot);
        wc->pipelines++;
    }
}

void mp_prewarm(void)
{
    WarmCount wc = { 0, 0 };
    double t0 = clock_ms();
    uint32_t libs_before = G.libraries.used;
    if (!G.have_file)
        return;
    if (!G.file.size) {
        SAY("prewarm: no records yet (%s)\n", G.cfg.record_file);
        cf_forget(&G.file);
        return;
    }
    G.prewarming = 1;
    cf_each(&G.file, warm_program, &wc);        /* every library compiles in parallel, */
    cf_each(&G.file, warm_pipeline, &wc);       /* every pipeline after its two libraries */
    wait_all_jobs();
    G.prewarming = 0;
    SAY("prewarm: %u programs (%u libraries compiled), %u pipelines in %.0f ms%s\n", wc.programs,
        G.libraries.used - libs_before, wc.pipelines, clock_ms() - t0,
        G.file.damaged ? " (a file ends in a bad record)" : "");
    cf_forget(&G.file);
    memset(&G.frame, 0, sizeof G.frame);
}

void mp_flip(void)
{
    size_t pending;
    G.waited_this_frame = 0;
    if (G.programs.used / 100 > G.hundreds_logged) {
        G.hundreds_logged = G.programs.used / 100;
        SAY("%u shader programs\n", G.programs.used);
    }
    if (!G.writer)
        return;
    pthread_mutex_lock(&G.pending_lock);
    pending = G.pending_len;
    pthread_mutex_unlock(&G.pending_lock);
    if (pending)
        dispatch_async(G.writer, ^{ drain_pending(); });
}

int mp_finish(int timeout_ms)
{
    dispatch_semaphore_t done;
    if (!G.writer)
        return 1;
    done = dispatch_semaphore_create(0);
    dispatch_async(G.writer, ^{ drain_pending(); dispatch_semaphore_signal(done); });
    if (!dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, timeout_ms * (int64_t)NSEC_PER_MSEC)))
        return 1;
    SAY("the record file was not written within %d ms: left as it is\n", timeout_ms);   /* a cut record is dropped at load */
    return 0;
}

void mp_take_frame_stats(MpFrameStats *out)
{
    *out = G.frame;
    memset(&G.frame, 0, sizeof G.frame);
}
