/*
 * test_mtl_shot.c -- a proof picture comes from the flip of the step it was asked at (mtl_shot.c), with a renderer
 * that runs any time behind the game.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * The model: the game side issues Swaps into a command stream as XDK D3D does (fence, flip, fence; the counter holds
 * the next number, steps of 2); the render side runs them later, in order.
 */
#include "nv2a_metal/mtl_shot.h"

#include <stdio.h>
#include <string.h>

static int g_failed, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

typedef struct {
    MtlShotQueue q;
    uint32_t next_fence;            /* the game's D3D: the number of its next fence */
    uint32_t flip_fence[64];        /* the stream: each flip's own Swap fence, by flip number (from 1) */
    int issued, run;                /* flips issued by the game, run by the renderer */
    char file[64][40];              /* what was written: "<stem>@<flip>", and "+<flips late>" */
    int files;
} Model;

static void swap(Model *m)
{
    m->flip_fence[++m->issued] = m->next_fence;
    m->next_fence += 2 * 2;         /* the fence before the flip and the one after it */
}

static void ask(Model *m, const char *stem, int by_fence)
{
    MtlShot s = { .by_fence = by_fence, .fence = m->next_fence, .asked = (uint32_t)m->run };
    snprintf(s.stem, sizeof s.stem, "%s", stem);
    CHECK(mtl_shot_add(&m->q, &s));
}

static void take(Model *m, int at_flip, uint32_t fence)
{
    MtlShot s;
    while (mtl_shot_take(&m->q, at_flip, fence, &s) && m->files < 64) {
        char late[16] = "";
        if (s.late)
            snprintf(late, sizeof late, "+%u", s.late);
        snprintf(m->file[m->files++], sizeof m->file[0], "%.10s@%d%s", s.stem, m->run, late);
    }
}

/* the renderer reaches the next flip; shows: it has a picture */
static void render(Model *m, int shows)
{
    m->run++;
    if (shows)
        take(m, 1, m->flip_fence[m->run]);
    mtl_shot_missed(&m->q, m->flip_fence[m->run]);
}

static int wrote(const Model *m, const char *what)
{
    int n = 0;
    for (int i = 0; i < m->files; i++)
        n += !strcmp(m->file[i], what);
    return n;
}

static void test_two_before_one_flip(void)
{
    Model m = { .next_fence = 0x100 };
    ask(&m, "b1", 1);
    ask(&m, "b2", 1);
    swap(&m);
    render(&m, 1);
    CHECK(m.files == 2 && wrote(&m, "b1@1") == 1 && wrote(&m, "b2@1") == 1);
}

/* asked after flip 3 was issued: from flip 4, though the renderer still has flips 1 to 3 to run */
static void test_late_renderer(uint32_t first_fence)
{
    Model m = { .next_fence = first_fence };
    swap(&m), swap(&m), swap(&m);
    ask(&m, "b", 1);
    render(&m, 1), render(&m, 1), render(&m, 1);
    CHECK(m.files == 0);
    swap(&m);
    render(&m, 1);
    CHECK(m.files == 1 && wrote(&m, "b@4"));
}

/* a picture asked for at every step, the renderer 0 to 5 flips behind: each step's file is its own flip's */
static void test_consecutive(void)
{
    for (int behind = 0; behind <= 5; behind++) {
        Model m = { .next_fence = 2 };
        for (int step = 1; step <= 20; step++) {
            char stem[16];
            snprintf(stem, sizeof stem, "b%d", step);
            ask(&m, stem, 1);
            swap(&m);
            while (m.issued - m.run > behind)
                render(&m, 1);
        }
        while (m.run < m.issued)
            render(&m, 1);
        CHECK(m.files == 20);
        for (int step = 1; step <= 20; step++) {
            char want[40];
            snprintf(want, sizeof want, "b%d@%d", step, step);
            CHECK(wrote(&m, want) == 1);
        }
    }
}

/* fences without a flip between the request and its Swap (D3D writes them for its own waits) change nothing */
static void test_other_fences(void)
{
    Model m = { .next_fence = 2 };
    swap(&m);
    ask(&m, "b", 1);
    m.next_fence += 10;
    swap(&m);
    render(&m, 1);
    CHECK(m.files == 0);
    render(&m, 1);
    CHECK(m.files == 1 && wrote(&m, "b@2"));
}

/* not lost, and marked: the picture is not of the step's own flip */
static void test_flip_shows_nothing(void)
{
    Model m = { .next_fence = 2 };
    ask(&m, "b1", 1);
    swap(&m);
    render(&m, 0);
    CHECK(m.files == 0);
    ask(&m, "b2", 1);
    ask(&m, "t", 0);
    mtl_shot_missed(&m.q, m.flip_fence[1]);     /* "t" came in this flip, after its pictures: not late */
    swap(&m);
    render(&m, 1);
    CHECK(m.files == 3 && wrote(&m, "b1@2+2") && wrote(&m, "b2@2") && wrote(&m, "t@2"));
}

/* the timed caller: the next picture the renderer shows, a flip's or a movie frame's */
static void test_next_picture(void)
{
    Model m = { .next_fence = 2 };
    swap(&m), swap(&m);
    ask(&m, "b", 1);
    ask(&m, "t", 0);
    CHECK(mtl_shot_waits(&m.q, m.flip_fence[1]));
    render(&m, 1);
    CHECK(m.files == 1 && wrote(&m, "t@1"));
    CHECK(!mtl_shot_waits(&m.q, m.flip_fence[2]));
    render(&m, 1);
    ask(&m, "u", 0);
    take(&m, 0, 0x7FFFFFFFu);              /* a movie frame: not the step's */
    CHECK(m.files == 2 && wrote(&m, "u@2"));
    swap(&m);
    render(&m, 1);
    CHECK(m.files == 3 && wrote(&m, "b@3"));
}

int main(void)
{
    test_two_before_one_flip();
    test_late_renderer(0x100);
    test_late_renderer(0xFFFFFFF8u);       /* the counter wraps between the flips */
    test_consecutive();
    test_other_fences();
    test_flip_shows_nothing();
    test_next_picture();
    printf("mtl_shot: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
