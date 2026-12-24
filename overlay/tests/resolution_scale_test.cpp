// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// Resolution Scale: step sizes, tier names, the picture's lines on a display and the recommended step
// (docs/settings-overlay.md, "Resolution Scale"). The worked examples of that section are checked here.
#include <string>

#include "../core/resolution_scale.h"
#include "test.h"

using namespace ov;

static bool has(const std::string &s, const char *part) { return s.find(part) != std::string::npos; }

int main() {
  // Tiers by vertical lines, wider variants in the same tier, "about" from 90% of a tier's lines
  CHECK(resolution_tier(240) == "below SD");
  CHECK(resolution_tier(431) == "below SD");
  CHECK(resolution_tier(448) == "about SD");
  CHECK(resolution_tier(480) == "SD");
  CHECK(resolution_tier(576) == "SD");
  CHECK(resolution_tier(600) == "SD");
  CHECK(resolution_tier(720) == "HD 720p");
  CHECK(resolution_tier(900) == "HD 720p");
  CHECK(resolution_tier(960) == "HD 720p");
  CHECK(resolution_tier(1080) == "Full HD 1080p");
  CHECK(resolution_tier(1200) == "Full HD 1080p");
  CHECK(resolution_tier(1344) == "about 2K QHD 1440p");
  CHECK(resolution_tier(1440) == "2K QHD 1440p");
  CHECK(resolution_tier(1600) == "2K QHD 1440p");
  CHECK(resolution_tier(1920) == "2K QHD 1440p");
  CHECK(resolution_tier(1944) == "about 4K UHD 2160p");
  CHECK(resolution_tier(2160) == "4K UHD 2160p");
  CHECK(resolution_tier(3840) == "4K UHD 2160p");
  CHECK(resolution_tier(4320) == "8K 4320p");

  // The short tier for a choice label: what players call it (the same 90% rule, "~" for "about")
  CHECK(resolution_tier_short(240) == "");
  CHECK(resolution_tier_short(480) == "SD");
  CHECK(resolution_tier_short(960) == "HD");
  CHECK(resolution_tier_short(1080) == "Full HD");
  CHECK(resolution_tier_short(1344) == "~2K");
  CHECK(resolution_tier_short(1440) == "2K");
  CHECK(resolution_tier_short(2400) == "4K");
  CHECK(resolution_tier_short(4320) == "8K");

  // A choice label: step, size, short tier
  CHECK(scale_choice_label(640, 480, 2) == "2x  1280×960  HD");
  CHECK(scale_choice_label(1280, 480, 3) == "3x  3840×1440  2K");
  CHECK(scale_choice_label(320, 240, 1) == "1x  320×240");      // below SD: no tier

  // The first-run choice: the recommended step for this display, else the port's own default (0-based choices)
  CHECK(default_scale_choice(480, 8, 1, 3456, 2234, 4, 3) == 4);   // MacBook Pro 16": 5x
  CHECK(default_scale_choice(480, 8, 1, 2560, 1440, 4, 3) == 2);   // 1440p: 3x
  CHECK(default_scale_choice(480, 4, 1, 3840, 2160, 4, 3) == 3);   // a 4x game on a 4K TV: its highest step
  CHECK(default_scale_choice(480, 8, 1, 0, 0, 4, 3) == 1);         // display unknown: the port's default
  CHECK(default_scale_choice(0, 8, 1, 2560, 1440, 4, 3) == 1);
  // ... no higher than the game's measured cap for smooth 60 fps (0: no cap)
  CHECK(default_scale_choice(480, 8, 1, 3456, 2234, 4, 3, 4) == 3);   // best 5x, capped at 4x
  CHECK(default_scale_choice(480, 8, 1, 2560, 1440, 4, 3, 4) == 2);   // best 3x, under the cap
  CHECK(default_scale_choice(480, 8, 1, 3456, 2234, 4, 3, 0) == 4);   // no cap
  CHECK(default_scale_choice(480, 8, 3, 0, 0, 4, 3, 2) == 1);         // unknown display: the fallback, capped too

  // Step text
  CHECK(scale_step_text(640, 480, 1) == "1x = 640×480 (SD)");
  CHECK(scale_step_text(640, 480, 2) == "2x = 1280×960 (HD 720p)");
  CHECK(scale_step_text(320, 240, 3) == "3x = 960×720 (HD 720p)");
  CHECK(scale_step_text(640, 480, 8) == "8x = 5120×3840 (4K UHD 2160p)");

  // The picture's lines: a 4:3 picture fills the height of a wide display, a narrow one limits it
  CHECK(picture_lines(2560, 1664, 4, 3) == 1664);            // MacBook Air 13" panel
  CHECK(picture_lines(2560, 1440, 4, 3) == 1440);
  CHECK(picture_lines(3840, 2160, 16, 9) == 2160);
  CHECK(picture_lines(1600, 1200, 16, 9) == 900);            // a 16:9 picture on a 4:3 screen
  CHECK(picture_lines(0, 1080, 4, 3) == 0);
  CHECK(picture_lines(1920, 1080, 0, 3) == 0);

  // Recommended step: the smallest whose height reaches the lines
  CHECK(recommended_scale(480, 1664, 8) == 4);               // Xbox 640×480 on a MacBook Air: 4x = 1920 lines
  CHECK(recommended_scale(480, 1440, 8) == 3);               // 1440p monitor: 3x = 1440 exactly
  CHECK(recommended_scale(480, 2160, 8) == 5);               // 4K TV: 5x = 2400
  CHECK(recommended_scale(240, 1664, 8) == 7);               // PS1 320×240 on a MacBook Air: 7x = 1680
  CHECK(recommended_scale(240, 1440, 8) == 6);
  CHECK(recommended_scale(240, 2160, 8) == 8);               // 9x would be needed, 8x = 1920 is the highest
  CHECK(recommended_scale(240, 2160, 4) == 4);
  CHECK(recommended_scale(480, 400, 8) == 1);
  CHECK(recommended_scale(0, 1080, 8) == 0);
  CHECK(recommended_scale(480, 0, 8) == 0);

  // The spec's display table, Mac rows: best step for PS1 320×240, PS2 640×448, Xbox 640×480 (4:3), Xbox 360 1280×720 (16:9)
  struct Mac { int w, h, ps1, ps2, xbox, x360; };
  const Mac macs[] = {
    {2560, 1664, 7, 4, 4, 2},   // MacBook Air 13"
    {2880, 1864, 8, 5, 4, 3},   // MacBook Air 15"
    {3024, 1964, 8, 5, 5, 3},   // MacBook Pro 14"
    {3456, 2234, 8, 5, 5, 3},   // MacBook Pro 16"
    {4480, 2520, 8, 6, 6, 4},   // iMac 24" 4.5K
    {5120, 2880, 8, 7, 6, 4},   // Studio Display 5K
  };
  for (const Mac &m : macs) {
    CHECK(recommended_scale(240, picture_lines(m.w, m.h, 4, 3), 8) == m.ps1);
    CHECK(recommended_scale(448, picture_lines(m.w, m.h, 4, 3), 8) == m.ps2);
    CHECK(recommended_scale(480, picture_lines(m.w, m.h, 4, 3), 8) == m.xbox);
    CHECK(recommended_scale(720, picture_lines(m.w, m.h, 16, 9), 8) == m.x360);
  }
  CHECK(recommended_scale(480, picture_lines(3024, 1890, 4, 3), 8) == 4);   // MacBook Pro 14" below the camera housing
  CHECK(recommended_scale(720, picture_lines(7680, 4320, 16, 9), 8) == 6);  // 8K TV, Xbox 360

  // Help text
  std::string h = scale_help(640, 480, 2, 8, 2560, 1440, 4, 3);
  CHECK(has(h, "2x = 1280×960 (HD 720p)."));
  CHECK(has(h, "Best for this display (2560×1440 pixels): 3x, the smallest step that fills its 1440 lines."));
  CHECK(has(scale_help(640, 480, 3, 8, 2560, 1440, 4, 3), "3x = 1920×1440 (2K QHD 1440p). This is the best step"));
  CHECK(!has(h, "only smooth edges"));
  h = scale_help(640, 480, 6, 8, 2560, 1440, 4, 3);
  CHECK(has(h, "Steps above it only smooth edges, at a cost."));
  h = scale_help(320, 240, 4, 8, 3840, 2160, 4, 3);
  CHECK(has(h, "8x, the highest step; the display has more lines."));
  h = scale_help(320, 240, 8, 8, 3840, 2160, 4, 3);
  CHECK(has(h, "This is the best step for this display (3840×2160 pixels): the highest step; the display has more lines."));
  // capped: the display wants 5x, the game is smooth up to 4x
  h = scale_help(1280, 480, 4, 8, 3456, 2234, 4, 3, 4);
  CHECK(has(h, "4x = 5120×1920 (2K QHD 1440p). This is the best step for smooth 60 fps"));
  CHECK(has(h, "5x to fill its 2234 lines"));
  h = scale_help(1280, 480, 5, 8, 3456, 2234, 4, 3, 4);
  CHECK(has(h, "Best for smooth 60 fps: 4x"));
  CHECK(has(h, "Steps above 4x can drop frames"));
  h = scale_help(1280, 480, 3, 8, 2560, 1440, 4, 3, 4);           // the cap does not bind: as without one
  CHECK(has(h, "This is the best step for this display (2560×1440 pixels)"));
  CHECK(!has(h, "smooth"));
  h = scale_help(640, 480, 1, 8, 0, 0, 4, 3);
  CHECK(has(h, "1x = 640×480 (SD). The display size is unknown"));

  // A port's own step list with half steps (percent of the base), CoS's: 1x 1.5x 2x 2.5x 3x 4x .. 8x
  const int st[] = {100, 150, 200, 250, 300, 400, 500, 600, 700, 800};
  const int ns = (int)(sizeof(st) / sizeof(st[0]));
  CHECK(scale_name(100) == "1x");
  CHECK(scale_name(150) == "1.5x");
  CHECK(scale_name(225) == "2.25x");
  CHECK(scale_name(205) == "2.05x");
  CHECK(scale_choice_label_pct(640, 480, 150) == "1.5x  960×720  HD");
  CHECK(scale_choice_label_pct(640, 480, 250) == "2.5x  1600×1200  Full HD");
  CHECK(scale_choice_label_pct(640, 480, 400) == scale_choice_label(640, 480, 4));
  CHECK(default_scale_step(480, st, ns, 2, 3456, 2234, 16, 9) == 6);         // 2234 lines: 5x
  CHECK(default_scale_step(480, st, ns, 2, 1920, 1080, 16, 9) == 3);         // 1080 lines: 2.5x = 1200
  CHECK(default_scale_step(480, st, ns, 2, 0, 0, 16, 9) == 2);               // unknown: the fallback (2x)
  CHECK(default_scale_step(480, st, ns, 2, 3456, 2234, 16, 9, 400) == 5);    // capped at 4x
  CHECK(default_scale_step(480, st, ns, 2, 3456, 2234, 16, 9, 250) == 3);    // a half-step cap
  CHECK(default_scale_step(480, st, ns, 6, 0, 0, 16, 9, 300) == 4);          // the fallback is capped too
  h = scale_help_steps(640, 480, 250, st, ns, 1920, 1080, 16, 9);
  CHECK(has(h, "2.5x = 1600×1200 (Full HD 1080p). This is the best step for this display (1920×1080 pixels)"));
  h = scale_help_steps(640, 480, 150, st, ns, 1920, 1080, 16, 9);
  CHECK(has(h, "Best for this display (1920×1080 pixels): 2.5x, the smallest step that fills its 1080 lines."));
  h = scale_help_steps(640, 480, 400, st, ns, 3456, 2234, 16, 9, 400);
  CHECK(has(h, "4x = 2560×1920 (2K QHD 1440p). This is the best step for smooth 60 fps"));
  CHECK(has(h, "5x to fill its 1944 lines"));
  h = scale_help_steps(640, 480, 500, st, ns, 3456, 2234, 16, 9, 250);
  CHECK(has(h, "Best for smooth 60 fps: 2.5x"));
  CHECK(has(h, "Steps above 2.5x can drop frames"));
  // a game that runs at 30 fps names its own rate (FlatOut: the cap is measured at 30)
  h = scale_help_steps(640, 480, 300, st, ns, 3456, 2234, 4, 3, 300, 30);
  CHECK(has(h, "This is the best step for smooth 30 fps"));
  CHECK(!has(h, "60 fps"));
  h = scale_help_steps(640, 480, 500, st, ns, 3456, 2234, 4, 3, 300, 30);
  CHECK(has(h, "Best for smooth 30 fps: 3x"));
  // a cap between two steps names the step under it; a display past the highest step is not "filled"
  h = scale_help_steps(640, 480, 300, st, ns, 3456, 2234, 16, 9, 350);
  CHECK(has(h, "This is the best step for smooth 60 fps"));
  CHECK(!has(h, "3.5x"));
  const int odd[] = {150, 200, 300};                          // a cap below every step names the first step
  CHECK(has(scale_help_steps(640, 480, 150, odd, 3, 3456, 2234, 16, 9, 100), "This is the best step for smooth 60 fps"));
  CHECK(default_scale_step(480, odd, 3, 1, 3456, 2234, 16, 9, 100) == 0);
  h = scale_help(640, 480, 4, 8, 7680, 4320, 16, 9, 4);
  CHECK(has(h, "would need 8x, the highest step, for its 4320 lines"));
  // the whole-step functions are the step-list ones over 1x..max
  const int whole[] = {100, 200, 300, 400, 500, 600, 700, 800};
  CHECK(scale_help(1280, 480, 5, 8, 3456, 2234, 4, 3, 4) == scale_help_steps(1280, 480, 500, whole, 8, 3456, 2234, 4, 3, 400));


  // The real render size for the picture's shape: Square Pixels widens a 640-wide base to the shape (853 at 16:9) and
  // narrows a 1280-wide one (2x across) to it, as the renderer sizes its surfaces (nv2a_post_surface_dims); without
  // Square Pixels, or at 4:3 with a 640 base, the base stays.
  CHECK(render_width(640, 100, 16, 9, 1) == 853);
  CHECK(render_width(640, 300, 16, 9, 1) == 2560);
  CHECK(render_width(640, 300, 16, 9, 0) == 1920);
  CHECK(render_width(640, 200, 4, 3, 1) == 1280);
  CHECK(render_width(1280, 100, 16, 9, 1) == 853);
  CHECK(render_width(1280, 300, 16, 9, 0) == 3840);
  CHECK(render_width(640, 150, 0, 0, 1) == 960);              // shape unknown: the base
  CHECK(scaled_px(480, 202) == 970 && scaled_px(640, 202) == 1293);   // rounded as the renderer does
  CHECK(scale_choice_label_pct(640, 480, 202) == "2.02x  1293×970  HD");
  CHECK(scale_choice_label_pct(640, 480, 300, 16, 9, 1) == "3x  2560×1440  2K");
  CHECK(scale_choice_label(640, 480, 3, 16, 9, 1) == "3x  2560×1440  2K");
  CHECK(scale_choice_label_pct(640, 480, 300, 16, 9, 0) == "3x  1920×1440  2K");
  CHECK(scale_choice_label_pct(640, 480, 300) == "3x  1920×1440  2K");
  CHECK(scale_step_text_pct(640, 480, 150, 16, 9, 1) == "1.5x = 1280×720 (HD 720p)");
  h = scale_help_steps(640, 480, 300, st, ns, 3456, 2234, 16, 9, 0, 60, 1);
  CHECK(h.rfind("3x = 2560×1440 (2K QHD 1440p).", 0) == 0);
  h = scale_help(640, 480, 3, 8, 3456, 2234, 16, 9, 0, 1);
  CHECK(h.rfind("3x = 2560×1440 (2K QHD 1440p).", 0) == 0);
  return TEST_RESULT();
}
