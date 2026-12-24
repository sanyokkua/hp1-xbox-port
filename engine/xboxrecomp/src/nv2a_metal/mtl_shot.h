/*
 * mtl_shot.h -- which flip a proof picture (nv2a_mtl_shot, nv2a_mtl_shot_after) is taken from.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 sanyokkua and contributors
 *
 * The game asks on its own thread; the renderer runs behind it, by a time that depends on the host's load. What both
 * sides share is the order of the command stream. XDK D3D's Swap writes a fence (a growing number, released by the GPU
 * in stream order) and after it the flip. A request holds the number D3D gives its next fence, so:
 *   - every flip issued before the request has only smaller numbers before it: not due, however late it is run;
 *   - the first flip issued after the request has its Swap's fence before it, at least that number: due.
 * No Metal and no lock in here; the renderer holds one around the calls.
 */
#ifndef MTL_SHOT_H
#define MTL_SHOT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char stem[600];
    int by_fence;           /* 1: the first flip whose Swap wrote `fence` or a later one; 0: the next picture shown */
    uint32_t fence;
    uint32_t asked;         /* the renderer's frame when it was asked for (for the log) */
    uint32_t late;          /* flips it was due at that had no game picture: not 0, the picture is of a later frame */
} MtlShot;

/* Requests in the order they came. Zero-initialised: empty. */
typedef struct {
    MtlShot *item;
    unsigned n, room;
} MtlShotQueue;

/* Add a request (copied): 1, or 0 when there is no memory for it. */
int mtl_shot_add(MtlShotQueue *q, const MtlShot *s);
/* Take the first request due now, 0 when none is: call until 0. at_flip: 1 in the title's flip, whose Swap wrote
 * swap_fence; 0 for a movie frame shown with no flip, which serves only the requests for the next picture. Not
 * called for a flip that shows nothing: its requests then stay for the next one that does. */
int mtl_shot_take(MtlShotQueue *q, int at_flip, uint32_t swap_fence, MtlShot *out);
/* The end of a flip: a request by fence still due was not taken (no game picture), and is late by one flip more. A
 * request for the next picture is never late; it may come during the flip, after its pictures were taken. */
void mtl_shot_missed(MtlShotQueue *q, uint32_t swap_fence);
/* 1 when mtl_shot_take at a flip would give one. */
int mtl_shot_waits(const MtlShotQueue *q, uint32_t swap_fence);

#ifdef __cplusplus
}
#endif
#endif
