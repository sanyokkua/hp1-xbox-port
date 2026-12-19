// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// options.cpp: Harry Potter and the Sorcerer's Stone's table for the settings overlay (overlay/overlay_options.h; spec:
// porting-kit docs/settings-overlay.md). Bring-up version: only the rows that act on the shared renderer, host and audio
// (games/common/engine_rows.inc), no game hook. The picture is 4:3 (view.c), so no Picture or Square Pixels row; the
// game's own tweaks come with their fact sheets and are proven in the settings audit before they ship.
#include <cstdlib>

#include "overlay.h"
#include "overlay_options.h"

#ifndef PORT_COMMIT
#define PORT_COMMIT "local"
#endif

using namespace ov;

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

extern "C" {
void nv2a_mtl_post_reload(void);
void xa2_set_master_volume(float v);
extern volatile int nv2a_mtl_fps_overlay, nv2a_mtl_fps_corner, nv2a_mtl_fps_size;
extern volatile int nv2a_vk_scale_pct, nv2a_vk_fxaa, nv2a_vk_aniso, nv2a_vk_square;
}

#include "../common/engine_rows.inc"

static const OverlayRow g_rows[] = {
  ROW_DISPLAY
  ROW_SCALE("HP1")
  ROW_SHOW_FPS
  ROW_FPS_CORNER
  ROW_FPS_SIZE
  ROW_FXAA("HP1")
  ROW_ANISO("HP1")
  ROW_GAMMA
  ROW_EFFECTS
  ROW_VOLUME
  ROW_KEYBOARD("Arrows or WASD move Harry and the menus; Enter and Esc select and go back.")
};

static void hp1_paths(OverlayPaths *out) {
  out->game = getenv("RECOMP_GAME_DIR");
  out->saves = getenv("XDG_DATA_HOME");
}
static const OverlayGameInfo g_info = {"Harry Potter Sorcerer's Stone", "Xbox", OV_PAD_XBOX, hp1_paths, 0};

// Default keys by pad position. The labels say only what is known for sure; each one is to be read from the game's
// own controls screen in a run. White and Black are the pad's LB and RB.
static const OverlayControl g_controls[] = {
  {XB_A, "Select (menus)", "Space|Return|Keypad Enter", nullptr},
  {XB_B, "Back (menus)", "Escape|Backspace", nullptr},
  {XB_X, "X", "Left Shift", nullptr},
  {XB_Y, "Y", "F", nullptr},
  {XB_WHITE, "White", "Q", nullptr},
  {XB_BLACK, "Black", "E", nullptr},
  {XB_L, "Left trigger", "Z", nullptr},
  {XB_R, "Right trigger", "X", nullptr},
  {XB_START, "Pause", "P|Return|Keypad Enter", nullptr},
  {XB_BACK, "Back button", "Tab", nullptr},
  {XB_UP, "Menus", "Up", nullptr},
  {XB_DOWN, "Menus", "Down", nullptr},
  {XB_LEFT, "Menus", "Left", nullptr},
  {XB_RIGHT, "Menus", "Right", nullptr},
  {XB_LSTICK_X, "Move", "D", "A"},
  {XB_LSTICK_Y, "Move", "W", "S"},
  {XB_RSTICK_X, "Camera", "L", "J"},
  {XB_RSTICK_Y, "Camera", "I", "K"},
};

static const char *const g_about[] = {
  "Built on xboxrecomp (sp00nz, MIT), parts of xemu (LGPL-2.1) and nfsu1-sw (antoxa2584x). Full credits: the README.",
  "Not affiliated with Warthog, Electronic Arts, Warner Bros. or Microsoft. Build " PORT_COMMIT ", macOS arm64, Metal.",
  nullptr,
};

namespace ov {
bool settings_save();
}

extern "C" {
void game_settings_flush(void) { ov::settings_save(); }

const OverlayRow *overlay_game_rows(int *count) { *count = COUNT(g_rows); return g_rows; }
const OverlayGameInfo *overlay_game_info(void) { return &g_info; }
const OverlayControl *overlay_game_controls(int *count) { *count = COUNT(g_controls); return g_controls; }
const char *const *overlay_game_about(void) { return g_about; }
}
