// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// The sample table follows the rules of docs/settings-overlay.md: every row has its three help parts, keyed rows
// have values, every default key is used once, and the whole menu draws with it.
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <unistd.h>

#include "../core/overlay_core.h"
#include "null_draw.h"
#include "test.h"

using namespace ov;

static bool filled(const char *s) { return s && *s; }

// The host's display, for the Resolution Scale help (0 = unknown, as the core's default)
static int g_display_w = 0, g_display_h = 0;
extern "C" int overlay_host_display_pixels(int *w, int *h) {
  if (!g_display_w) return 0;
  *w = g_display_w; *h = g_display_h;
  return 1;
}

int main() {
  char tmpl[] = "/tmp/overlay_example_test_XXXXXX";
  if (!mkdtemp(tmpl)) return 2;
  setenv("HOME", tmpl, 1);
  core_load();
  core_init(0);

  int n = 0;
  const OverlayRow *rows = overlay_game_rows(&n);
  CHECK(n > 10);
  std::set<int> sections;
  std::set<std::string> keys;
  bool saw_game_owned = false, saw_action = false, saw_visible = false, saw_restart = false, saw_tweak = false;
  for (int i = 0; i < n; i++) {
    const OverlayRow &r = rows[i];
    sections.insert(r.section);
    CHECK(filled(r.label) && filled(r.what) && filled(r.see) && filled(r.risk));
    CHECK(r.section >= 0 && r.section < OV_SECTION_COUNT);
    CHECK(r.tweak == (r.section == OV_TWEAKS));            // rows that change the game sit in Tweaks, and only those
    if (r.action) { saw_action = true; CHECK(filled(r.action_label)); continue; }
    CHECK(r.choices && r.n > 0 && r.def >= 0 && r.def < r.n);
    for (int c = 0; c < r.n; c++) CHECK(filled(r.choices[c]));
    CHECK(row_order_problem(&r) == nullptr);              // original or lowest on the left, rising to the right
    if (r.key) {
      CHECK(r.values != nullptr);
      CHECK(keys.insert(r.key).second);                    // one environment variable per row
      for (int c = 0; c < r.n; c++) CHECK(filled(r.values[c]));
    } else {
      CHECK(r.get && r.set);
      saw_game_owned = true;
    }
    if (r.visible) saw_visible = true;
    if (r.restart) saw_restart = true;
    if (r.tweak) saw_tweak = true;
  }
  CHECK(sections.size() == OV_SECTION_COUNT);              // a row in every section
  CHECK(saw_game_owned && saw_action && saw_visible && saw_restart && saw_tweak);

  int nc = 0;
  const OverlayControl *controls = overlay_game_controls(&nc);
  std::set<std::string> default_keys;
  for (int i = 0; i < nc; i++) {
    CHECK(controls[i].console_control >= 0 && controls[i].console_control < PS_COUNT);
    CHECK(filled(controls[i].function) && filled(controls[i].default_key));
    CHECK(default_keys.insert(controls[i].default_key).second);
  }
  CHECK(nc == 10 && std::string(overlay_game_info()->title) == "Sample Racer (PS2)" && overlay_game_info()->pad == OV_PAD_PS);

  // every section draws, on the console's own diagram, with every row focused
  RecordingDraw d;
  menu_open(); core().zone = ZONE_ROWS;
  CHECK(visible_sections().size() == OV_SECTION_COUNT);
  for (int s : visible_sections()) {
    core().sec = s;
    for (int i = 0; i < (int)items(s).size(); i++) {
      core().item = i;
      d.clear();
      draw_menu(d, 1280, 720);
      CHECK(d.shapes > 10 && d.clips == 0 && d.has_text("What it does"));
    }
  }
  // every help text shows to its last word (the strip grows to fit; it used to drop lines past the fourth)
  for (float w : {960.0f, 1280.0f, 3456.0f}) {
    float h = w == 960.0f ? 720.0f : w == 3456.0f ? 2234.0f : 720.0f;
    for (int s : visible_sections()) {
      core().sec = s;
      for (int i = 0; i < (int)items(s).size(); i++) {
        const OverlayRow *r = items(s)[i].row;
        if (!r || items(s)[i].pad) continue;
        core().item = i; core().zone = ZONE_ROWS;
        d.clear(); draw_menu(d, w, h);
        for (const char *t : {r->what, r->see, r->risk}) {
          std::string text = t ? t : "", last = text.substr(text.find_last_of(' ') + 1);
          if (!d.has_text_containing(last.c_str()))
            std::fprintf(stderr, "help cut: %s at %gx%g: \"%s\"\n", r->label, w, h, last.c_str());
          CHECK(d.has_text_containing(last.c_str()));
        }
      }
    }
  }
  act(ACT_TEST);                                           // and the live test
  d.clear(); draw_menu(d, 1280, 720);
  CHECK(d.has_text("Cross (A)") && d.has_text_containing("The game receives"));

  // the dynamic row: its list shrinks with the scaling
  int scale_row = -1, rate_row = -1;
  for (int i = 0; i < n; i++) {
    if (std::string(rows[i].label) == "Resolution Scale") scale_row = i;
    if (std::string(rows[i].label) == "Frame rate") rate_row = i;
  }
  CHECK(scale_row >= 0 && rate_row >= 0);
  int before = rows[rate_row].n;
  row_choose(&rows[scale_row], 3);
  items(OV_GRAPHICS);                                      // the core reads visible() when it lists the rows
  CHECK(rows[rate_row].n < before);

  // the Resolution Scale row: each choice shows its size; the help names the step and the best step for the display
  CHECK(std::string(rows[scale_row].choices[0]) == "1x  640×448  ~SD");
  CHECK(std::string(rows[scale_row].choices[3]) == "4x  2560×1792  2K");
  CHECK(row_order_problem(&rows[scale_row]) == nullptr);
  CHECK(std::string(rows[scale_row].see).find("4x = 2560×1792 (2K QHD 1440p). The display size is unknown") == 0);
  g_display_w = 2560; g_display_h = 1440;                   // a 1440p monitor: 448 × 4 = 1792 is the first to reach 1440
  items(OV_GRAPHICS);
  CHECK(std::string(rows[scale_row].see).find("This is the best step for this display (2560×1440 pixels)") != std::string::npos);
  row_choose(&rows[scale_row], 1);
  g_display_w = 1920; g_display_h = 1080;                   // Full HD: 3x = 1344 lines
  items(OV_GRAPHICS);
  std::string see = rows[scale_row].see;
  CHECK(see.find("2x = 1280×896 (HD 720p).") == 0);
  CHECK(see.find("Best for this display (1920×1080 pixels): 3x") != std::string::npos);

  // the first run starts at the display's best step (the table's def is set when the core asks for the rows)
  g_display_w = 0; g_display_h = 0;
  overlay_game_rows(&n);
  CHECK(rows[scale_row].def == 1);                          // unknown display: the table's fallback, 2x
  g_display_w = 1920; g_display_h = 1080;
  overlay_game_rows(&n);
  CHECK(rows[scale_row].def == 2);                          // Full HD: 3x
  g_display_w = 3840; g_display_h = 2160;
  overlay_game_rows(&n);
  CHECK(rows[scale_row].def == 3);                          // 4K: this sample game's highest step, 4x

  std::string c = std::string("rm -rf '") + tmpl + "'";
  if (system(c.c_str())) {}
  return TEST_RESULT();
}
