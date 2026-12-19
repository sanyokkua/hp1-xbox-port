// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// options.cpp: Harry Potter and the Sorcerer's Stone's table for the settings overlay (overlay/overlay_options.h; spec:
// porting-kit docs/settings-overlay.md). The rows that act on the shared renderer, host and audio
// (games/common/engine_rows.inc), Picture (view.c), and the game's three Tweaks (tweaks.c), each off by default. No
// Square Pixels row: the title draws 1280 wide (2x across) already, and square pixels would thin that to the picture's
// shape (853 at 16:9), a coarser picture (view.c). No Detail Distance row: no run showed a character the game hides for
// distance (view.c, HP1_DETAIL).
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
void game_picture_set(const char *screen);   // apple/mac_main.c
extern volatile int nv2a_mtl_fps_overlay, nv2a_mtl_fps_corner, nv2a_mtl_fps_size;
extern volatile int nv2a_vk_scale_pct, nv2a_vk_fxaa, nv2a_vk_aniso, nv2a_vk_square;
// The live Tweaks rows' switches, read by tweaks.c; -1 until the settings load (then tweaks.c reads the environment).
volatile int hp1_skip_cutscenes = -1, hp1_skip_save_messages = -1;
}

#include "../common/engine_rows.inc"

static const char *const k_screen[] = {"4:3", "16:9", "Screen"};
static const char *const k_screen_v[] = {"4:3", "fit", "screen"};
static void apply_picture(int choice, int at_start) {   // at start the host has set the shape already
  if (!at_start) game_picture_set(k_screen_v[choice]);
}

static void apply_skip_cutscenes(int choice, int) { hp1_skip_cutscenes = choice; }
static void apply_skip_saves(int choice, int) { hp1_skip_save_messages = choice; }

static const OverlayRow g_rows[] = {
  ROW_DISPLAY
  ROW_SCALE("HP1")
  {OV_GRAPHICS, 0, "Picture",
   "Chooses the shape of the picture. 4:3 is the Xbox's own; 16:9 and Screen show more of the world at the sides.",
   "16:9 and Screen widen the view in play, in cutscenes and in the menus' 3D (the height stays as on the Xbox). In "
   "play the lightning bolt, the button icons and the Remembrall move to the screen's edges; menus, the pause and "
   "save screens, hint boxes, movies and the loading picture keep their 4:3 shape in the middle. Screen matches your "
   "display, up to 16:9.",
   "None for the game: it plays exactly as at 4:3 (the spell lock-on and the game's other screen tests keep the 4:3 "
   "view). Wider views draw more, so they cost a little speed.",
   k_screen, COUNT(k_screen), 2, 0, 0, "RECOMP_SCREEN", k_screen_v, apply_picture, 0, 0, 0, 0, 0},
  ROW_SHOW_FPS
  ROW_FPS_CORNER
  ROW_FPS_SIZE
  ROW_FXAA("HP1")
  ROW_ANISO("HP1")
  ROW_GAMMA
  ROW_EFFECTS
  ROW_VOLUME
  {OV_TWEAKS, 0, "Skip Logo Movies",
   "Does not play the Warner Bros. and EA logo movies when the game starts.",
   "At the next start the game goes straight to its title screen; the menu's background movie and every story "
   "movie still play.",
   "None for the game: it carries on as if the logos had played to their end. Read at start: restart the game.",
   k_off_on, COUNT(k_off_on), 0, 1, 1, "HP1_SKIP_LOGOS", k_01, 0, 0, 0, 0, 0, 0},
  {OV_TWEAKS, 0, "Skip Cutscenes",
   "Skips the story scenes: cutscenes end at once, and scenes inside a level run about eight times faster, muted.",
   "From the next scene: a cutscene goes to its fade-out, also the arrival at Hogwarts the game never lets you "
   "skip; a scene with the black bars passes in a couple of seconds, then the sound comes back.",
   "You miss the story. Lines of speech in a fast scene are cut short. A scene the game has never played before "
   "is skipped too.",
   k_off_on, COUNT(k_off_on), 0, 0, 1, "HP1_SKIP_CUTSCENES", k_01, apply_skip_cutscenes, 0, 0, 0, 0, 0},
  {OV_TWEAKS, 0, "Skip Save Messages",
   "Drops the minimum time the game shows its saving and loading messages for (2 or 3 seconds).",
   "Saving at a save point, loading a game and starting a New Game: the message goes as soon as the work is done.",
   "The message may flash by too fast to read. The save itself is the same: only the extra wait goes.",
   k_off_on, COUNT(k_off_on), 0, 0, 1, "HP1_SKIP_SAVE_MESSAGES", k_01, apply_skip_saves, 0, 0, 0, 0, 0},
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
