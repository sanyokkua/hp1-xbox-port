/*
 * test_frame_shape.c -- a frame is shown at the shape it was drawn for, however late the Picture row changes and
 * however far the renderer runs behind the game (frame_shape.c and its users in kernel_xbox.c).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * The model is test_mtl_shot.c's: the game side issues Swaps into a command stream as XDK D3D does (fence, flip,
 * fence; the counter holds the next number, steps of 2); the render side runs them later, in order.
 */
#include "kernel/frame_shape.h"
#include "kernel/nv2a_backend.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* Provided by a generated title; this test has none and calls no guest function. */
typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return 0; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return 0; }

static int g_failed, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define A (4.0 / 3.0)
#define B (16.0 / 9.0)
#define C 1.6

typedef struct {
    FrameShape s;
    double setting;
    uint32_t next_fence;
    uint32_t flip_fence[64];        /* by flip number, from 1 */
    double drawn[64];               /* the shape each flip's frame was drawn for */
    int issued, run;
} Model;

static Model start(uint32_t fence)
{
    Model m = { .setting = A, .next_fence = fence };
    frame_shape_start(&m.s, A);
    return m;
}

/* the game ends a frame; shown 0: it is not flipped (a skipped cutscene) */
static void swap(Model *m, int shown)
{
    double drawn = m->s.drawn;
    frame_shape_frame_end(&m->s, 1, m->next_fence, m->setting);
    if (!shown)
        return;
    m->drawn[++m->issued] = drawn;
    m->flip_fence[m->issued] = m->next_fence;
    m->next_fence += 2 * 2;         /* the fence before the flip and the one after it */
}

static double render(Model *m)
{
    m->run++;
    frame_shape_flip(&m->s, m->flip_fence[m->run]);
    return m->s.shown;
}

/* drawn with A, B set before the flip: frame 1 is shown as A, frame 2 as B */
static void test_change_before_flip(void)
{
    Model m = start(0x100);
    m.setting = B;
    CHECK(m.s.drawn == A);          /* the frame being drawn keeps its shape */
    swap(&m, 1);
    CHECK(m.s.drawn == B);
    CHECK(render(&m) == A);
    swap(&m, 1);
    CHECK(render(&m) == B);
}

/* the row changes at every frame, the renderer 0 to 5 flips behind; the fence counter wraps on the way */
static void test_late_renderer(void)
{
    static const double shapes[] = { B, B, C, A, A, B, A, C };
    for (int behind = 0; behind <= 5; behind++) {
        Model m = start(0xFFFFFFE0u);
        for (int f = 0; f < 40; f++) {
            m.setting = shapes[f % 8];
            swap(&m, 1);
            m.next_fence += 2 * (uint32_t)(f % 3);      /* fences D3D writes for its own waits */
            while (m.issued - m.run > behind)
                CHECK(render(&m) == m.drawn[m.run]);
        }
        while (m.run < m.issued)
            CHECK(render(&m) == m.drawn[m.run]);
    }
}

/* the frame in which the row changed is never flipped: the next one was drawn for B and is shown so */
static void test_frame_not_shown(void)
{
    Model m = start(0x100);
    m.setting = B;
    swap(&m, 0);
    swap(&m, 1);
    CHECK(m.drawn[1] == B && render(&m) == B);
}

static void test_no_change_hands_nothing_over(void)
{
    Model m = start(0x100);
    for (int f = 0; f < 20; f++) {
        swap(&m, 1);
        CHECK(m.s.n == 0 && render(&m) == A);
    }
}

/* no flips for long (no renderer): bounded, and the newest shape wins */
static void test_overflow(void)
{
    Model m = start(0x100);
    for (int f = 0; f < 50; f++) {
        m.setting = f % 2 ? A : B;
        swap(&m, 1);
        CHECK(m.s.n <= FRAME_SHAPE_CHANGES);
    }
    m.run = 49;
    CHECK(render(&m) == m.drawn[50]);
}

static void test_fence_not_known(void)
{
    FrameShape s;
    frame_shape_start(&s, A);
    frame_shape_frame_end(&s, 0, 0, B);
    frame_shape_frame_end(&s, 0, 0, B);
    frame_shape_flip(&s, 0);
    CHECK(s.shown == B);
}

/* the same through the functions the game, the row and the renderer call */
static void test_kernel_side(void)
{
    setenv("RECOMP_ASPECT", "1.333333", 1);
    CHECK(fabs(xbox_video_shown_aspect() - A) < 1e-5 && fabs(xbox_video_frame_aspect() - A) < 1e-5);
    xbox_video_set_aspect(B);
    CHECK(xbox_video_aspect() == B);                    /* the row's own value: at once */
    CHECK(fabs(xbox_video_frame_aspect() - A) < 1e-5);
    xbox_video_frame_end(1, 100);
    CHECK(xbox_video_frame_aspect() == B);
    xbox_video_flip(100);
    CHECK(fabs(xbox_video_shown_aspect() - A) < 1e-5);
    xbox_video_frame_end(1, 104);
    CHECK(fabs(xbox_video_shown_aspect() - A) < 1e-5);
    xbox_video_flip(104);
    CHECK(xbox_video_shown_aspect() == B);
}

int main(void)
{
    test_change_before_flip();
    test_late_renderer();
    test_frame_not_shown();
    test_no_change_hands_nothing_over();
    test_overflow();
    test_fence_not_known();
    test_kernel_side();
    printf("frame_shape: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
