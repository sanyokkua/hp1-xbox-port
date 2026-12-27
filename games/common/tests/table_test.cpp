// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// A game's settings table (games/<id>/options.cpp, built in with the game's OVERLAY_PREFIX) against the porting kit's rules (docs/settings-overlay.md): every row has its three help
// parts and real choices, labels and keys are used once, choices rise from left to right with the original first
// (row_order_problem), and the rows that change the picture default to the Xbox's look. The host functions are stubbed.
//
// The game's own checks are games/<id>/tests/game_table_checks.inc, found on the include path (games/<id>). It defines
//   static const char *const kPictureDefault;                  the Aspect Ratio row's default value
//   static void game_table_checks(const OverlayRow *rows);     the rows and Resolution Scale checks of this game
// and may use find(), filled(), g_disp_w / g_disp_h and the stubs above it.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <unistd.h>

#include "core/overlay_core.h"
#include "tests/test.h"

using namespace ov;

extern "C" {
void nv2a_mtl_post_reload(void) {}
void xa2_set_master_volume(float) {}
static int g_mute;
void xa2_set_mute(int on) { g_mute = on; }
static std::string g_picture;
void game_picture_set(const char *screen) { g_picture = screen; }
volatile int nv2a_mtl_fps_overlay, nv2a_mtl_fps_corner, nv2a_mtl_fps_size;
volatile int nv2a_vk_scale_pct, nv2a_vk_fxaa, nv2a_vk_aniso, nv2a_vk_square = 1;
volatile int sl_fps60_want = -1;
volatile int xbox_pad_vibration = 1;
void xbox_pad_set_vibration(int on) { xbox_pad_vibration = on; }
void game_settings_flush(void);   // options.cpp: the quit-time save
// the display the window is on (overlay.h), set by the test: 0 x 0 is an unknown display
static int g_disp_w = 3456, g_disp_h = 2234;
int overlay_host_display_pixels(int *w, int *h) {
  if (!g_disp_w || !g_disp_h) return 0;
  *w = g_disp_w; *h = g_disp_h;
  return 1;
}
}

static bool filled(const char *s) { return s && *s; }
static const OverlayRow *find(const char *label) {
  int n = 0;
  const OverlayRow *rows = overlay_game_rows(&n);
  for (int i = 0; i < n; i++)
    if (!std::strcmp(rows[i].label, label)) return &rows[i];
  return nullptr;
}

#include "tests/game_table_checks.inc"

int main() {
  char tmpl[] = "/tmp/game_table_test_XXXXXX";
  if (!mkdtemp(tmpl)) return 2;
  setenv("HOME", tmpl, 1);
  unsetenv(OVERLAY_PREFIX "_PLAYER_DIR");                // the settings go to the throwaway HOME only
  core_load();
  core_init(0);

  int n = 0;
  const OverlayRow *rows = overlay_game_rows(&n);
  std::set<std::string> keys, labels;
  CHECK(n > 0);
  for (int i = 0; i < n; i++) {
    const OverlayRow &r = rows[i];
    if (r.visible) r.visible();                        // a dynamic row writes its real choices and help first
    CHECK(filled(r.label) && filled(r.what) && filled(r.see) && filled(r.risk));
    CHECK(labels.insert(r.label).second);
    CHECK(r.choices && r.n > 0 && r.def >= 0 && r.def < r.n);
    // rows that change the game are Tweaks, the original by default; Frame Rate is one of them
    if (!std::strcmp(r.label, "Frame Rate")) CHECK(r.tweak);
    if (r.tweak) CHECK(r.section == OV_TWEAKS && r.def == 0);
    const char *why = row_order_problem(&r);
    if (why) std::fprintf(stderr, "order: %s: %s\n", r.label, why);
    CHECK(why == nullptr);
    if (r.key) {
      CHECK(r.values != nullptr);
      CHECK(keys.insert(r.key).second);
      for (int c = 0; c < r.n; c++) CHECK(filled(r.values[c]));
    }
  }
  // the Xbox's look by default: original gamma, no bloom, and the game's Aspect Ratio default. The rows with a game hook
  // (Aspect Ratio, Frame Rate, Square Pixels) are checked where the game has them.
  const OverlayRow *pic = find("Aspect Ratio");
  if (pic) CHECK(!std::strcmp(pic->values[pic->def], kPictureDefault));
  CHECK(find("Gamma") && find("Gamma")->def == 0);
  // the rows every game has (engine_rows.inc, ROWS_LOOK and ROW_MUTE): there, and the game's own look and sound by default
  for (const auto &[label, value] : {std::pair{"Sharpening", "0"}, {"Saturation", "100"}, {"Warmth", "0"}, {"HDR", "0"}, {"Mute", "0"}}) {
    const OverlayRow *r = find(label);
    CHECK(r && !std::strcmp(r->values[r->def], value));
  }
  if (const OverlayRow *mute = find("Mute")) {
    mute->apply(1, 0);
    CHECK(g_mute == 1);
    mute->apply(0, 0);
    CHECK(g_mute == 0);
  }
  const OverlayRow *bloom = find("Bloom");
  if (bloom) CHECK(bloom->def == 0);
  // one name for the same row in every port (docs/settings-overlay.md)
  for (const char *old : {"Picture", "Effects", "Skip Logos", "60 fps"}) CHECK(!find(old));
  // Frame Rate (30 or 60) reaches the step lock (taken over there in the menus only)
  const OverlayRow *fps = find("Frame Rate");
  if (fps) {
    CHECK(std::string(fps->key) == std::string(OVERLAY_PREFIX) + "_FPS60");
    fps->apply(1, 0);
    CHECK(sl_fps60_want == 1);
    fps->apply(0, 0);
    CHECK(sl_fps60_want == 0);
  }
  // Square Pixels: on by default (the renderer's own default), live
  const OverlayRow *sq = find("Square Pixels");
  if (sq) {
    CHECK(sq->def == 1);
    sq->apply(0, 0);
    CHECK(nv2a_vk_square == 0);
  }
  // the rest is the game's own: its Resolution Scale, its rows and what it leaves out
  game_table_checks(rows);
  // the Aspect Ratio row reaches the host live
  if (pic) {
    pic->apply(1, 0);
    CHECK(g_picture == "fit");
  }
  return TEST_RESULT();
}
