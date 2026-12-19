/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt).
 *
 * view.c -- the picture's shape. The title draws 4:3 only and ignores the dashboard's widescreen flag, so the runtime
 * must report a 4:3 TV (RECOMP_WIDESCREEN=0): with a 16:9 answer the 4:3 picture is shown stretched a third wider.
 * No Hor+ yet (engine/src/common/wideview.h needs the title's frustum and 2D queue addresses), so no Picture row: the
 * host's picture shape (RECOMP_SCREEN, read by mac_main.c before the game thread starts) is set to 4:3 at load. */
#include <stdlib.h>
#include "view.h"

__attribute__((constructor)) static void hp1_picture_4x3(void)
{
    setenv("RECOMP_SCREEN", "4:3", 0);     /* a value set by hand wins */
}

void hp1_view_init(void)
{
    setenv("RECOMP_WIDESCREEN", "0", 0);   /* a value set by hand wins */
}
