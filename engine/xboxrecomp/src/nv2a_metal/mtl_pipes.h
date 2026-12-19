/*
 * mtl_pipes.h -- shader programs and render pipelines of the Metal renderer: compiled with
 * Metal's asynchronous calls, remembered on disk, everything known built at start.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * Lookups are hash probes. On a miss the compile starts at once and the draw waits for it.
 * All draws of a frame share one wait budget, `wait_ms` (default 200 ms, given back at the
 * flip): geometry is not lost on a cold cache, and a frame never stalls longer than the
 * budget; once it is used up, a miss is skipped (counted in the frame stats) until the next
 * frame. With wait_ms 0 a miss is skipped at once and drawn when the compile has finished.
 *
 * Records of what was built go to the record file (mtl_cachefile.h) from a serial writer
 * queue; only that queue touches the file after start.
 */
#ifndef MTL_PIPES_H
#define MTL_PIPES_H

#import <Metal/Metal.h>
#include <stdint.h>

#include "mtl_translate.h"

typedef struct MpProgram MpProgram;

/* Vertex attribute format in a pipeline key: an MTLVertexFormat, or this for an absent
 * attribute (float4, constant step: every vertex reads the same value). */
#define MP_FMT_CONSTANT 0xFF

typedef struct {
    MpProgram *prog;
    uint8_t blend;              /* 0 off; else 1 and the three fields below */
    uint8_t src, dst, op;       /* MTLBlendFactor, MTLBlendFactor, MTLBlendOperation */
    uint8_t mask;               /* MTLColorWriteMask */
    uint8_t depth;              /* has a Depth32Float_Stencil8 attachment */
    uint8_t fmt[16];            /* per attribute */
} MpPipeKey;

typedef struct {
    id<MTLDevice> dev;
    MTLCompileOptions *opts;
    int atest_round;
    const char *record_file;    /* NULL: no file */
    int trace;                  /* print the source of a shader that fails */
    double wait_ms;             /* per-frame budget for waiting on missing shaders; 0 = skip */
} MpConfig;

void mp_init(const MpConfig *cfg);
/* Build everything the record file lists; blocks until done (start of the run). */
void mp_prewarm(void);

/* The program for (vertex program, combiner state, shader variant XL_VAR_*); prog_id 0 / count 0 = the shared
 * fixed-function shader. NULL if not ready within the budget (or failed). */
MpProgram *mp_program(const XlCombState *cs, uint64_t prog_id, const uint32_t (*ins)[4], unsigned count, unsigned var);
/* A fixed-function batch's program: an all-zero state is the shared shader (prog_id 0); any other reads
 * XlFixedParams at vertex buffer 18. */
MpProgram *mp_program_fixed(const XlCombState *cs, const XlFixedState *fx, unsigned var);
id<MTLFunction> mp_program_vertex(MpProgram *p);
id<MTLFunction> mp_program_fragment(MpProgram *p);
/* nil if not ready within the budget (or failed). */
id<MTLRenderPipelineState> mp_pipeline(const MpPipeKey *k);

/* At the flip: hand new records to the writer, print deferred log lines. Render thread. */
void mp_flip(void);
/* At quit, any thread: write what is pending and wait for the writer. */
void mp_finish(void);

typedef struct {
    uint32_t programs, pipelines;   /* made in this frame */
    uint32_t waited, skipped;       /* lookups that waited for a compile / draws skipped */
    double program_ms;              /* render-thread time on programs: generating, starting, waiting */
    double pipeline_ms;             /* the same for pipelines */
    double wait_ms;                 /* of both, the time spent waiting */
} MpFrameStats;
void mp_take_frame_stats(MpFrameStats *out);

#endif
