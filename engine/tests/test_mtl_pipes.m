/*
 * test_mtl_pipes.m -- shader programs and pipelines (mtl_pipes.m): what starts when, what a draw waits for, failures,
 * the record file. The device is a gate in front of the real one: each compile finishes when the test says so.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "nv2a_metal/mtl_cachefile.h"
#include "nv2a_metal/mtl_pipes.h"

extern char **environ;
static int failures, checks;
#define EXPECT(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static id<MTLDevice> gpu;

/* Holds every asynchronous compile until gate_finish. */
@interface Gate : NSObject {
@public
    NSMutableArray<void (^)(BOOL)> *vertex, *pixel, *pipes;     /* waiting; the argument: succeed or fail */
    int libraries, pipelines;                                   /* asked for since the start */
}
@end
@implementation Gate
- (instancetype)init
{
    self = [super init];
    vertex = [NSMutableArray array];
    pixel = [NSMutableArray array];
    pipes = [NSMutableArray array];
    return self;
}
- (void)newLibraryWithSource:(NSString *)src options:(MTLCompileOptions *)o completionHandler:(MTLNewLibraryCompletionHandler)done
{
    @synchronized(self) {
        libraries++;
        [([src containsString:@"xl_pixel("] ? pixel : vertex) addObject:^(BOOL ok) {
            NSError *err = nil;
            id<MTLLibrary> lib = [gpu newLibraryWithSource:ok ? src : @"no shader" options:o error:&err];
            done(lib, err);
        }];
    }
}
- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d
                           completionHandler:(MTLNewRenderPipelineStateCompletionHandler)done
{
    @synchronized(self) {
        pipelines++;
        [pipes addObject:^(BOOL ok) {
            NSError *err = nil;
            if (ok)
                done([gpu newRenderPipelineStateWithDescriptor:d error:&err], err);
            else
                done(nil, [NSError errorWithDomain:@"test" code:1 userInfo:nil]);
        }];
    }
}
@end

static Gate *gate;

/* Finish the oldest waiting job of a list. */
static void gate_finish(NSMutableArray<void (^)(BOOL)> *list, BOOL ok)
{
    void (^job)(BOOL) = nil;
    @synchronized(gate) {
        if (list.count) {
            job = list[0];
            [list removeObjectAtIndex:0];
        }
    }
    EXPECT(job != nil);
    if (job)
        job(ok);
}

/* Pipelines asked for so far; gives work on other threads up to 2 s to reach `want`. */
static int pipelines_asked(int want)
{
    int n = 0;
    for (int i = 0; i < 2000; i++) {
        @synchronized(gate) { n = gate->pipelines; }
        if (n >= want)
            break;
        usleep(1000);
    }
    return n;
}

static int libraries_asked(void)
{
    @synchronized(gate) { return gate->libraries; }
}

/* A combiner state of its own for each n (the final combiner's constant inputs differ). */
static XlCombState comb(uint32_t n)
{
    XlCombState cs;
    memset(&cs, 0, sizeof cs);
    cs.w[XL_CS_CONTROL] = 1;
    cs.w[XL_CS_FINAL0] = 0x04u | n << 8;
    return cs;
}

/* A draw as the renderer makes it: the program, then the pipeline. */
static id<MTLRenderPipelineState> draw(const XlCombState *cs, unsigned var, uint8_t blend)
{
    MpPipeKey k;
    MpProgram *p = mp_program(cs, 0, NULL, 0, var);
    if (!p)
        return nil;
    memset(&k, 0, sizeof k);
    k.prog = p;
    k.mask = MTLColorWriteMaskAll;
    if (blend) {
        k.blend = 1;
        k.src = MTLBlendFactorOne;
        k.dst = MTLBlendFactorOne;
        k.op = MTLBlendOperationAdd;
    }
    for (int a = 0; a < 16; a++)
        k.fmt[a] = a == 0 ? MTLVertexFormatFloat4 : MP_FMT_CONSTANT;
    return mp_pipeline(&k);
}

static MpConfig config(id dev, const char *file, double wait_ms)
{
    MTLCompileOptions *o = [MTLCompileOptions new];
    o.languageVersion = MTLLanguageVersion3_0;
    return (MpConfig){ (id<MTLDevice>)dev, o, 1, file, 0, wait_ms };
}

/* Second process: the record file builds everything at start, with nothing left for the draws. */
/* A pixel text with a bit of every kind, the highest included: the record file must keep them all. */
#define CHOICE (XL_VAR_DISCARD | XL_VAR_CLIP_FULL | XL_VAR_BORDER | XL_VAR_Q_ONE(0x9))

static int second_run(const char *file)
{
    MpConfig c = config(gpu, file, 5000);
    MpFrameStats st;
    XlCombState a = comb(1), b = comb(2);
    mp_init(&c);
    mp_prewarm();
    EXPECT(draw(&a, 0, 0) != nil);
    EXPECT(draw(&b, XL_VAR_PROJECTED(1), 0) != nil);
    EXPECT(draw(&a, CHOICE, 0) != nil);
    mp_take_frame_stats(&st);
    EXPECT(st.programs == 0 && st.pipelines == 0 && st.waited == 0);
    fprintf(stderr, "mtl_pipes, second run: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        char file[] = "/tmp/test_mtl_pipes.XXXXXX";
        MpConfig c;
        MpFrameStats st;
        XlCombState a = comb(1), b = comb(2), bad = comb(3), badpipe = comb(4), late = comb(5);
        id<MTLRenderPipelineState> pso;
        int fd, libs;

        gpu = MTLCreateSystemDefaultDevice();
        if (!gpu) {
            printf("mtl_pipes: no Metal device, skipped\n");
            return 0;
        }
        if (argc == 3 && !strcmp(argv[1], "--second"))
            return second_run(argv[2]);
        if ((fd = mkstemp(file)) < 0)
            return 1;
        close(fd);
        gate = [Gate new];
        c = config(gate, file, 100);
        mp_init(&c);
        mp_prewarm();                                    /* no records: nothing to wait for */

        /* the fixed-function vertex shader starts by itself, without and with fog */
        EXPECT(libraries_asked() == 2 && gate->vertex.count == 2 && gate->pixel.count == 0);

        /* a draw whose shaders are not there waits for the frame's budget, then is skipped; so is the next, at once */
        EXPECT(draw(&a, 0, 0) == nil);
        EXPECT(draw(&a, 0, 0) == nil);
        mp_take_frame_stats(&st);
        EXPECT(st.programs == 1 && st.skipped == 2);
        EXPECT(st.wait_ms >= 95 && st.wait_ms < 1000);
        EXPECT(libraries_asked() == 3);                  /* one pixel library; the vertex library is the one of the start */
        EXPECT(gate->pipelines == 0);

        /* its pipeline starts when both shaders are there, with no further draw: pixel first, then vertex */
        gate_finish(gate->pixel, YES);
        usleep(20000);
        EXPECT(pipelines_asked(0) == 0);
        gate_finish(gate->vertex, YES);
        EXPECT(pipelines_asked(1) == 1);
        gate_finish(gate->pipes, YES);
        pso = draw(&a, 0, 0);
        EXPECT(pso != nil && draw(&a, 0, 0) == pso);
        EXPECT(pipelines_asked(1) == 1);                 /* asked for once, however often it was drawn */
        mp_flip();
        mp_take_frame_stats(&st);

        /* the vertex shader is there already: the pixel shader's end starts the pipeline */
        EXPECT(draw(&b, XL_VAR_PROJECTED(1), 0) == nil);
        gate_finish(gate->pixel, YES);
        EXPECT(pipelines_asked(2) == 2);
        gate_finish(gate->pipes, YES);
        EXPECT(draw(&b, XL_VAR_PROJECTED(1), 0) != nil);

        /* both shaders there, another blend state: the pipeline starts at the draw */
        libs = libraries_asked();
        EXPECT(draw(&a, 0, 1) == nil);
        EXPECT(pipelines_asked(3) == 3 && libraries_asked() == libs);
        gate_finish(gate->pipes, YES);
        EXPECT(draw(&a, 0, 1) != nil);

        /* a shader that fails: never drawn, no pipeline, no second try */
        EXPECT(draw(&bad, 0, 0) == nil);
        gate_finish(gate->pixel, NO);
        usleep(20000);
        libs = libraries_asked();
        EXPECT(draw(&bad, 0, 0) == nil);
        EXPECT(libraries_asked() == libs && pipelines_asked(3) == 3);

        /* a pipeline that fails: the same */
        EXPECT(draw(&badpipe, 0, 0) == nil);
        gate_finish(gate->pixel, YES);
        EXPECT(pipelines_asked(4) == 4);
        gate_finish(gate->pipes, NO);
        EXPECT(draw(&badpipe, 0, 0) == nil);
        EXPECT(pipelines_asked(4) == 4);

        /* shaders and pipeline that finish within the budget: the draw is not lost */
        mp_flip();
        mp_take_frame_stats(&st);
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            usleep(5000);
            gate_finish(gate->pixel, YES);
            pipelines_asked(5);
            gate_finish(gate->pipes, YES);
        });
        EXPECT(draw(&late, 0, 0) != nil);
        mp_take_frame_stats(&st);
        EXPECT(st.skipped == 0 && st.programs == 1 && st.pipelines == 1 && st.wait_ms > 0);

        /* the same combiner state in a draw that may discard: its own pixel shader, program and pipeline */
        mp_flip();
        mp_take_frame_stats(&st);
        libs = libraries_asked();
        EXPECT(draw(&a, CHOICE, 0) == nil);
        EXPECT(libraries_asked() == libs + 1 && gate->pixel.count == 1);     /* the vertex shader is shared */
        gate_finish(gate->pixel, YES);
        EXPECT(pipelines_asked(6) == 6);
        gate_finish(gate->pipes, YES);
        EXPECT(draw(&a, CHOICE, 0) != nil && draw(&a, CHOICE, 0) != draw(&a, 0, 0));
        mp_take_frame_stats(&st);
        EXPECT(st.programs == 1 && st.pipelines == 1);

        /* the record file in a new process */
        mp_flip();
        EXPECT(mp_finish(5000));
        {
            char *args[] = { argv[0], "--second", file, NULL };
            pid_t pid;
            int status = -1;
            EXPECT(posix_spawn(&pid, argv[0], NULL, NULL, args, environ) == 0 && waitpid(pid, &status, 0) == pid);
            EXPECT(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        }
        unlink(file);
    }
    printf("mtl_pipes: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
