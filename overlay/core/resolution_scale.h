// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// resolution_scale.h: what each Resolution Scale step means on the player's screen (docs/settings-overlay.md,
// "Resolution Scale"). Pure functions, no state: the game's measured base render size and the display's native pixels
// go in, the step sizes, their tier names and the recommended step come out. Tested in tests/resolution_scale_test.cpp.
#ifndef OVERLAY_RESOLUTION_SCALE_H
#define OVERLAY_RESOLUTION_SCALE_H

#include <string>

namespace ov {

// The tier of a picture by its vertical lines: "SD", "HD 720p", "Full HD 1080p", "2K QHD 1440p", "4K UHD 2160p",
// "8K 4320p". A height counts as a tier from 90% of the tier's lines; below the tier's own lines it gets "about"
// ("about 2K QHD 1440p" for 1344). Below 90% of 480 lines: "below SD".
std::string resolution_tier(int lines);

// The same tier by the name players use, for a choice label: "SD", "HD", "Full HD", "2K", "4K", "8K"; "~2K" for
// "about"; "" below SD.
std::string resolution_tier_short(int lines);

// The height of the game's picture on a display of disp_w x disp_h pixels when it keeps its shape aspect_w:aspect_h
// (4:3, 16:9): the full height, or less when the display is narrower than the picture. 0 if a value is missing.
int picture_lines(int disp_w, int disp_h, int aspect_w, int aspect_h);

// The smallest step 1..max_scale whose render height reaches the picture's lines; max_scale if none does.
// 0 when the base height or the lines are unknown (0).
int recommended_scale(int base_h, int lines, int max_scale);

// base pixels at a step (pct: 100 = 1x), to the nearest pixel as the renderer rounds (2.02x of 480 is 970).
int scaled_px(int base, int pct);

// The width the game really renders at a step (pct: 100 = 1x) for the picture's shape aspect_w:aspect_h: the base
// width, or with Square Pixels on (square != 0) the renderer's square grid for that shape (nv2a_post_surface_dims):
// a 640 base is widened by shape / (4:3), 853 at 16:9; a base already 1280 wide (2x across) is narrowed to the
// same grid. The labels and the help below take the same shape and switch, so they show what is drawn.
int render_width(int base_w, int pct, int aspect_w, int aspect_h, int square);

// A Resolution Scale choice: "2x  1280×960  HD" (no tier below SD). The shape and Square Pixels: render_width.
std::string scale_choice_label(int base_w, int base_h, int scale, int aspect_w = 4, int aspect_h = 3, int square = 0);

// The 0-based choice a Resolution Scale row starts with when the player has saved none: the recommended step for
// this display (steps 1x..max_scale), or fallback when the display or the base is unknown (0); never above
// smooth_cap, the highest step the port measured at a steady 60 fps in its heaviest scene (0: no cap). The cap is the
// game's own value (game config), never a constant here.
int default_scale_choice(int base_h, int max_scale, int fallback, int disp_w, int disp_h, int aspect_w, int aspect_h,
                         int smooth_cap = 0);

// "2x = 1280×960 (HD 720p)".
std::string scale_step_text(int base_w, int base_h, int scale, int aspect_w = 4, int aspect_h = 3, int square = 0);

// The "What you will see" help of a Resolution Scale row: the chosen step's size and tier, then the recommended step
// for this display ("This is the best step ..." when it is the chosen one), or a line saying the display is unknown
// when disp_w or disp_h is 0. When the display's step is above smooth_cap, the cap is named as the best step for
// smooth 60 fps instead, with the step the display would need.
// aspect_w:aspect_h is the picture's shape now (Picture row); with square != 0 the sizes are render_width's.
std::string scale_help(int base_w, int base_h, int scale, int max_scale, int disp_w, int disp_h, int aspect_w,
                       int aspect_h, int smooth_cap = 0, int square = 0);

// The same for a port with its own step list (half steps too): steps[] in percent of the base (100 = 1x, 150 = 1.5x),
// rising; the cap in percent too. The whole-step functions above are these with 1x..max_scale. smooth_fps is the frame
// rate the cap was measured at, for the help's wording ("smooth 30 fps" in a game that runs at 30; 60 by default).
std::string scale_name(int pct);                                        // "2x", "1.5x"
std::string scale_choice_label_pct(int base_w, int base_h, int pct, int aspect_w = 4, int aspect_h = 3,
                                   int square = 0);                     // "1.5x  960×720  HD"
std::string scale_step_text_pct(int base_w, int base_h, int pct, int aspect_w = 4, int aspect_h = 3,
                                int square = 0);                        // "1.5x = 960×720 (HD 720p)"
int default_scale_step(int base_h, const int *steps, int n, int fallback, int disp_w, int disp_h, int aspect_w,
                       int aspect_h, int smooth_cap_pct = 0);
std::string scale_help_steps(int base_w, int base_h, int pct, const int *steps, int n, int disp_w, int disp_h,
                             int aspect_w, int aspect_h, int smooth_cap_pct = 0, int smooth_fps = 60, int square = 0);

}  // namespace ov

#endif
