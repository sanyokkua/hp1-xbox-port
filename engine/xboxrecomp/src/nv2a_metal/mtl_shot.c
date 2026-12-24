/*
 * mtl_shot.c -- see mtl_shot.h.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 */
#include "mtl_shot.h"

#include <stdlib.h>
#include <string.h>

/* Fence numbers grow and wrap at 2^32: "at or after" by the signed distance. */
static int due(const MtlShot *s, int at_flip, uint32_t swap_fence)
{
    return !s->by_fence || (at_flip && (int32_t)(swap_fence - s->fence) >= 0);
}

int mtl_shot_add(MtlShotQueue *q, const MtlShot *s)
{
    if (q->n == q->room) {
        unsigned room = q->room ? 2 * q->room : 8;
        MtlShot *p = realloc(q->item, room * sizeof *p);
        if (!p)
            return 0;
        q->item = p;
        q->room = room;
    }
    q->item[q->n++] = *s;
    return 1;
}

int mtl_shot_take(MtlShotQueue *q, int at_flip, uint32_t swap_fence, MtlShot *out)
{
    for (unsigned i = 0; i < q->n; i++)
        if (due(&q->item[i], at_flip, swap_fence)) {
            *out = q->item[i];
            memmove(&q->item[i], &q->item[i + 1], (--q->n - i) * sizeof *q->item);
            return 1;
        }
    return 0;
}

void mtl_shot_missed(MtlShotQueue *q, uint32_t swap_fence)
{
    for (unsigned i = 0; i < q->n; i++)
        q->item[i].late += q->item[i].by_fence && due(&q->item[i], 1, swap_fence);
}

int mtl_shot_waits(const MtlShotQueue *q, uint32_t swap_fence)
{
    for (unsigned i = 0; i < q->n; i++)
        if (due(&q->item[i], 1, swap_fence))
            return 1;
    return 0;
}
