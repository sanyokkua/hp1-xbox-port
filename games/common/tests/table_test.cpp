// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// A game's settings table (games/<id>/options.cpp, built in with OVERLAY_PREFIX "FO1" / "FO2") against the porting kit's rules (docs/settings-overlay.md): every row has its three help
// parts and real choices, labels and keys are used once, choices rise from left to right with the original first
// (row_order_problem), and the rows that change the picture default to the Xbox's look. The host functions are stubbed.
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
static std::string g_picture;
void game_picture_set(const char *screen) { g_picture = screen; }
volatile int nv2a_mtl_fps_overlay, nv2a_mtl_fps_corner, nv2a_mtl_fps_size;
volatile int nv2a_vk_scale_pct, nv2a_vk_fxaa, nv2a_vk_aniso, nv2a_vk_square = 1;
volatile int sl_fps60_want = -1;
volatile int xbox_pad_vibration = 1;
void xbox_pad_set_vibration(int on) { xbox_pad_vibration = on; }
}

static bool filled(const char *s) { return s && *s; }
static const OverlayRow *find(const char *label) {
  int n = 0;
  const OverlayRow *rows = overlay_game_rows(&n);
  for (int i = 0; i < n; i++)
    if (!std::strcmp(rows[i].label, label)) return &rows[i];
  return nullptr;
}

int main() {
  char tmpl[] = "/tmp/game_table_test_XXXXXX";
  if (!mkdtemp(tmpl)) return 2;
  setenv("HOME", tmpl, 1);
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
    // rows that change the game are Tweaks, off by default; 60 fps is one of them
    if (!std::strcmp(r.label, "60 fps")) CHECK(r.tweak);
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
  // the Xbox's look by default: 4:3, original gamma, no effects. The rows with a game hook (Picture, 60 fps,
  // Square Pixels) are checked where the game has them.
  // Harry Potter's Picture defaults to Screen: its Hor+ is proven to leave the game as at 4:3 (docs/PORTING.md).
  const OverlayRow *pic = find("Picture");
  if (pic) CHECK(!std::strcmp(pic->values[pic->def], std::string(OVERLAY_PREFIX) == "HP1" ? "screen" : "4:3"));
  CHECK(find("Gamma") && find("Gamma")->def == 0);
  if (std::string(OVERLAY_PREFIX) == "FO2") CHECK(!find("Effects"));                 // its own bloom; ours showed nothing
  else CHECK(find("Effects") && find("Effects")->def == 0);
  // 60 fps reaches the step lock (taken over there in the menus only)
  const OverlayRow *fps = find("60 fps");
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
  // the Picture row reaches the host live
  if (pic) {
    pic->apply(1, 0);
    CHECK(g_picture == "fit");
  }
  return TEST_RESULT();
}
