/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * frame_shape.h -- the picture's shape (width / height) travels with its frame.
 *
 * The Picture row changes the shape at any moment, from the host's thread. The game draws a frame for one shape and the
 * renderer, which runs behind the game, must show that frame at the same one. So the game takes the setting over only
 * where a frame ends (its Swap), and a change is handed to the renderer with the number D3D gives its next fence there:
 * that frame's flip is the first whose Swap wrote this fence or a later one (as in nv2a_metal/mtl_shot.h).
 * With no change nothing is handed over and the renderer's shape never moves. No lock in here: the caller holds one. */
#ifndef FRAME_SHAPE_H
#define FRAME_SHAPE_H

#include <stdint.h>

#define FRAME_SHAPE_CHANGES 8   /* the renderer is 2 or 3 frames behind; when full the oldest change is dropped */

typedef struct {
    double drawn;               /* the game draws the current frame for this shape */
    double shown;               /* the frame of the last flip was drawn for this one */
    struct {
        double shape;
        uint32_t fence;
        int by_fence;           /* 0: the fence was not known yet: from the next flip on */
    } change[FRAME_SHAPE_CHANGES];
    unsigned n;
} FrameShape;

void frame_shape_start(FrameShape *s, double shape);
/* The game ends a frame (at its Swap, before the Swap's own fence); the next frame is drawn for `setting`. A frame that
 * ends here and is never flipped is allowed. */
void frame_shape_frame_end(FrameShape *s, int by_fence, uint32_t next_fence, double setting);
/* The renderer runs the flip whose Swap wrote swap_fence: from here on s->shown is that frame's shape. */
void frame_shape_flip(FrameShape *s, uint32_t swap_fence);

#endif
