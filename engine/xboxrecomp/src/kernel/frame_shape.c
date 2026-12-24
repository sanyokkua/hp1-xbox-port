/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * frame_shape.c -- see frame_shape.h. */
#include "frame_shape.h"
#include <string.h>

void frame_shape_start(FrameShape *s, double shape)
{
    memset(s, 0, sizeof *s);
    s->drawn = s->shown = shape;
}

void frame_shape_frame_end(FrameShape *s, int by_fence, uint32_t next_fence, double setting)
{
    double handed = s->n ? s->change[s->n - 1].shape : s->shown;
    if (s->drawn != handed) {
        if (s->n == FRAME_SHAPE_CHANGES)
            memmove(&s->change[0], &s->change[1], --s->n * sizeof s->change[0]);
        s->change[s->n].shape = s->drawn;
        s->change[s->n].fence = next_fence;
        s->change[s->n].by_fence = by_fence;
        s->n++;
    }
    s->drawn = setting;
}

/* Fence numbers grow and wrap at 2^32: "at or after" by the signed distance. The newest change that is due counts. */
void frame_shape_flip(FrameShape *s, uint32_t swap_fence)
{
    unsigned i = s->n;
    while (i && s->change[i - 1].by_fence && (int32_t)(swap_fence - s->change[i - 1].fence) < 0)
        i--;
    if (!i)
        return;
    s->shown = s->change[i - 1].shape;
    s->n -= i;
    memmove(&s->change[0], &s->change[i], s->n * sizeof s->change[0]);
}
