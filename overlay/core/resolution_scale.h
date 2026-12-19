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

// The tier of a picture by its vertical lines: "SD", "HD 720p", "Full HD 1080p", "QHD 1440p", "4K UHD 2160p",
// "8K 4320p". A height counts as a tier from 90% of the tier's lines; below the tier's own lines it gets "about"
// ("about QHD 1440p" for 1344). Below 90% of 480 lines: "below SD".
std::string resolution_tier(int lines);

// The height of the game's picture on a display of disp_w x disp_h pixels when it keeps its shape aspect_w:aspect_h
// (4:3, 16:9): the full height, or less when the display is narrower than the picture. 0 if a value is missing.
int picture_lines(int disp_w, int disp_h, int aspect_w, int aspect_h);

// The smallest step 1..max_scale whose render height reaches the picture's lines; max_scale if none does.
// 0 when the base height or the lines are unknown (0).
int recommended_scale(int base_h, int lines, int max_scale);

// "2x = 1280×960 (HD 720p)".
std::string scale_step_text(int base_w, int base_h, int scale);

// The "What you will see" help of a Resolution Scale row: the chosen step's size and tier, then the recommended step
// for this display, or a line saying the display is unknown when disp_w or disp_h is 0.
std::string scale_help(int base_w, int base_h, int scale, int max_scale, int disp_w, int disp_h, int aspect_w,
                       int aspect_h);

}  // namespace ov

#endif
