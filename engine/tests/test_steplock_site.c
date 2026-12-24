/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
/* The step lock's frame sites (steplock.c): a site of 0 in the title's table means "no such site". A title that counts
 * its Swaps (swap_frames) has none, and its hook may pass timer_caller 0: that read is no frame. Counted as one, each
 * timer read moved the lock a vblank, and the game ran as many times too fast as it reads its timer a pass. */
#define OVERLAY_PREFIX "TEST"
#include "../src/common/steplock.c"
#include "../xboxrecomp/src/kernel/frame_shape.c"

enum { TICK = 0x1000, RACE = 0x2000, OTHER = 0x3000 };
const StepLockAddrs game_steplock_addrs = {
    .qpc_tick_ret = TICK, .race_site = RACE, .swap_frames = 1,      /* gui_site: none */
};

ptrdiff_t g_xbox_mem_offset;
__thread uint64_t (*xbox_tsc_source)(void);
uint64_t xbox_ReadTimeStampCounter(void) { return 1000; }
int xbox_gil_suspend(void) { return 0; }
void xbox_gil_resume(int depth) { (void)depth; }
void xdk_d3d_shot(const char *stem) { (void)stem; }
static int s_frame_ends;
static uint32_t s_next_fence = 100;         /* D3D's counter: the number of its next fence */
static double s_setting = 1.0;              /* the Picture row */
static FrameShape s_shape = { .drawn = 1.0, .shown = 1.0 };
void xdk_d3d_frame_end(void)
{
    s_frame_ends++;
    frame_shape_frame_end(&s_shape, 1, s_next_fence, s_setting);
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* One frame: the lifted Swap writes a fence, the flip and a fence. The step lock hears of it before the Swap's body, or
 * after it, where only then the title knows whether the present was a frame (sl_frame_end comes before the body then). */
enum { BEFORE, AFTER, AFTER_UNTIMED };
static void frame(int order)
{
    double drawn = s_shape.drawn;
    int ends = s_frame_ends;
    uint32_t swap_fence;
    if (order == BEFORE)
        sl_lock_swap();
    else
        sl_frame_end();
    swap_fence = s_next_fence;
    s_next_fence += 4;
    if (order == AFTER)
        sl_lock_swap();
    else if (order == AFTER_UNTIMED)
        sl_lock_swap_untimed();
    CHECK(s_frame_ends == ends + 1);        /* one Swap, one report */
    frame_shape_flip(&s_shape, swap_fence);
    CHECK(s_shape.shown == drawn);
}

static void test_shape_by_hook_order(void)
{
    static const int orders[] = { BEFORE, AFTER, AFTER_UNTIMED, BEFORE, BEFORE, AFTER, AFTER };
    for (int i = 0; i < 42; i++) {
        s_setting = 1.0 + i % 4 / 2 * 0.25; /* a change at every second frame */
        frame(orders[i % 7]);
    }
    for (int order = BEFORE; order <= AFTER_UNTIMED; order++)
        for (int i = 0; i < 6; i++) {
            s_setting = i & 1 ? 1.5 : 1.25;
            frame(order);
        }
    /* a Swap reported but never given to the step lock (a movie player's): the next one is reported all the same */
    s_setting = 2.0;
    sl_frame_end();
    s_next_fence += 4;
    s_setting = 3.0;
    frame(AFTER);
    frame(AFTER);
    frame(BEFORE);
}

int main(void)
{
    uint64_t first, t;
    int i;

    unsetenv("TEST_STEPLOCK");
    CHECK(sl_lock_qpc(TICK, 0, &first));
    for (i = 0; i < 9; i++)
        CHECK(sl_lock_qpc(TICK, 0, &t));
    CHECK(sl_lock_vblanks() == 0 && t == first);      /* caller 0: the lock owns the read, no frame */
    CHECK(sl_swap_count() == 0);
    CHECK(sl_lock_qpc(TICK, OTHER, &t));
    CHECK(sl_lock_vblanks() == 0);
    sl_lock_swap();                                   /* the title's frame */
    CHECK(sl_lock_vblanks() == 1);
    CHECK(sl_lock_qpc(TICK, 0, &t));
    CHECK(sl_lock_vblanks() == 1 && t > first);
    CHECK(sl_lock_qpc(TICK, RACE, &t));               /* a site the table does name still counts */
    CHECK(sl_lock_vblanks() == 2 && sl_swap_count() == 2);
    CHECK(s_frame_ends == 1);                         /* the shape is taken over at the Swap, not at a clock read */
    sl_lock_swap_untimed();
    CHECK(s_frame_ends == 2);
    test_shape_by_hook_order();
    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("steplock_site: ok");
    return 0;
}
