/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 sanyokkua and contributors. MIT License (see LICENSES/MIT.txt). */
#include <stdio.h>
#include "wideview_logic.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
    /* Boxes as FlatOut 2's race HUD queues them (x0, x1, y0, y1). */
    Box plate = { 48, 560, 60, 124 }, song = { 61, 196, 67, 107 };          /* music popup and its text */
    Box pos_label = { 85, 166, 33, 59 }, lap_digit = { 470, 487, 52, 103 }; /* counters the plate covers */
    Box strip = { -14, 300, 391, 428 }, bar = { 118, 315, 411, 429 };       /* opponent health strip and bar */
    Box corner = { 161.5f, 177.5f, 150, 200 }, top = { 177.5f, 462.5f, 150, 200 }, side = { 161.5f, 177.5f, 200, 314 };
    Box speedo = { 447, 591, 304, 430 }, corner_br = { 462.5f, 478.5f, 314, 330 };

    /* a caption drawn right after its plate is one piece with it; drawn elsewhere in the frame, it is not */
    CHECK(wv_linked(&plate, &song, 1));
    CHECK(!wv_linked(&plate, &song, 0));
    CHECK(wv_linked(&strip, &bar, 1));
    /* the popup only covers the counters, which the title draws before it (not right before): not one piece */
    CHECK(!wv_linked(&plate, &lap_digit, 0));
    CHECK(!wv_linked(&plate, &pos_label, 1));   /* the label's bottom edge meets the plate's top, but not all of it */
    /* a framed panel's pieces share whole edges, in any draw order */
    CHECK(wv_linked(&corner, &top, 0));
    CHECK(wv_linked(&corner, &side, 0));
    CHECK(!wv_linked(&top, &side, 0));          /* only corners touch */
    /* a panel's corner inside the speedometer is not part of it (drawn apart) */
    CHECK(!wv_linked(&speedo, &corner_br, 0));

    {
        int up[4] = { 0, 1, 2, 3 };
        up[2] = 1;
        up[1] = 0;
        CHECK(wv_root(up, 2) == 0);
        CHECK(wv_root(up, 3) == 3);
    }
    if (fails)
        return 1;
    printf("wideview_logic: all checks pass\n");
    return 0;
}
