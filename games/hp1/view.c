/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * view.c -- the picture's shape. The title draws 4:3 only and ignores the dashboard's widescreen flag, so the runtime
 * must report a 4:3 TV (RECOMP_WIDESCREEN=0): with a 16:9 answer the 4:3 picture is shown stretched a third wider.
 * No Hor+ yet (engine/src/common/wideview.h needs the title's frustum and 2D queue addresses), so no Picture row: the
 * host's picture shape (RECOMP_SCREEN, read by mac_main.c before the game thread starts) is set to 4:3 at load. */
#include <stdlib.h>
#include "nv2a_metal/mtl_renderer.h"
#include "view.h"

__attribute__((constructor)) static void hp1_picture_4x3(void)
{
    setenv("RECOMP_SCREEN", "4:3", 0);     /* a value set by hand wins */
}

void hp1_view_init(void)
{
    setenv("RECOMP_WIDESCREEN", "0", 0);   /* a value set by hand wins */
    /* Rooms have 80-170 depth-tested draws a frame: the default 150 votes (60 warm) left the effects off in 600 of
     * 600 frames. 40 cold, 16 warm (40 %). */
    nv2a_mtl_set_scene_votes(40, 16);
}
