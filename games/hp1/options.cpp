// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// options.cpp: Harry Potter and the Sorcerer's Stone's table for the settings overlay (overlay/overlay_options.h; spec:
// porting-kit docs/settings-overlay.md). The rows that act on the shared renderer, host and audio use the apply
// functions and value lists of games/common/engine_rows.inc, with this game's own help text where the shared text
// names racing things; Resolution Scale names its sizes from HP1's measured base (below); Picture (view.c), and the
// game's three Tweaks (tweaks.c), each off by default. Every row is proven in docs/settings-audit-hp1.md. No
// Square Pixels row: the title draws 1280 wide (2x across) already, and square pixels would thin that to the picture's
// shape (853 at 16:9), a coarser picture (view.c). No Detail Distance row: no run showed a character the game hides for
// distance (view.c, HP1_DETAIL).
#include <cstdlib>
#include <string>

#include "core/resolution_scale.h"
#include "overlay.h"
#include "overlay_options.h"

#ifndef PORT_COMMIT
#define PORT_COMMIT "local"
#endif
#ifndef GAME_SCALE_SMOOTH_MAX   // game.cmake: the highest step measured at a steady 60 fps (0: no cap)
#define GAME_SCALE_SMOOTH_MAX 0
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
void xbox_pad_set_vibration(int on);   // common/xbox_pad.cpp
}

#include "../common/engine_rows.inc"

static const char *const k_screen[] = {"4:3", "16:9", "Screen"};
static const char *const k_screen_v[] = {"4:3", "fit", "screen"};
static void apply_picture(int choice, int at_start) {   // at start the host has set the shape already
  if (!at_start) game_picture_set(k_screen_v[choice]);
}

static void apply_skip_cutscenes(int choice, int) { hp1_skip_cutscenes = choice; }
static void apply_skip_saves(int choice, int) { hp1_skip_save_messages = choice; }

// ---- Resolution Scale ----
// The base is HP1's own 3D size, measured in the running game at 1x (docs/settings-audit-hp1.md): the colour surface is
// 1280x480 (pitch 5120, the 3D clipped to 1280x452 at line 14), twice the columns of a 640x480 picture, shown 4:3. A 1x
// shot is 1280x480, a 2x one 2560x960. The tiers go by lines, so the 1280 columns change no step's tier or the best step.
enum { BASE_W = 1280, BASE_H = 480, MAX_SCALE = 8, ROW_SCALE_AT = 1 };
static const char *k_hp1_scale[MAX_SCALE] = {"1x", "2x", "3x", "4x", "5x", "6x", "7x", "8x"};   // sizes added each frame
static const char *const k_hp1_scale_v[] = {"100", "200", "300", "400", "500", "600", "700", "800"};
static int scale_row_update(void);
static void apply_hp1_scale(int choice, int) { nv2a_vk_scale_pct = 100 * (choice + 1); }

// The picture's shape for the best step: the Picture row's choice (RECOMP_SCREEN; Screen follows the display up to
// 16:9), as view.c widens it. The height is always the 3D's full height (Hor+).
static void picture_shape(int dw, int dh, int *aw, int *ah) {
  const char *s = std::getenv("RECOMP_SCREEN");
  std::string v = s ? s : "screen";
  if (v == "4:3") { *aw = 4; *ah = 3; return; }
  if (v == "fit" || dw <= 0 || dh <= 0 || (long)dw * 9 >= (long)dh * 16) { *aw = 16; *ah = 9; return; }
  if ((long)dw * 3 <= (long)dh * 4) { *aw = 4; *ah = 3; return; }   // the picture is never narrower than 4:3
  *aw = dw; *ah = dh;                                     // between 4:3 and 16:9: the picture fills the display's height
}

static void vibration_apply(int choice, int) { xbox_pad_set_vibration(choice); }

static OverlayRow g_rows[] = {
  ROW_DISPLAY
  {OV_GRAPHICS, 0, "Resolution Scale",
   "Draws the game's 3D, the HUD and the menus at a multiple of the Xbox's own size (1280×480: the Xbox draws twice "
   "the columns and narrows them to 4:3): real extra detail, not a stretched picture.",
   "Sharper edges and text.",   /* rewritten each frame by scale_row_update */
   "Each step costs more graphics power. On an M1 Pro the busiest room of a long session kept 60 frames a second up to "
   "3x; 4x dropped to 55, 8x to 13 there (a quiet corridor kept 60 even at 8x). Steps above the best one only smooth "
   "edges. Movies keep their own size.",
   k_hp1_scale, MAX_SCALE, 1 /* the display's best step: overlay_game_rows */, 0, 0, "HP1_SCALE", k_hp1_scale_v, apply_hp1_scale, 0, 0, 0, 0, scale_row_update},
  {OV_GRAPHICS, 0, "Aspect Ratio",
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
  {OV_GRAPHICS, "Quality", "Anti-Aliasing",
   "Smooths the jagged edges of the picture.",
   "Cleaner edges on Harry, the walls, banisters and furniture; at 1x the most, from 3x up hardly at all.",
   "A little slower on older Macs. Small text in the HUD gets a touch softer.",
   k_off_on, COUNT(k_off_on), 1, 0, 0, "HP1_FXAA", k_01, apply_fxaa, 0, 0, 0, 0, 0},
  {OV_GRAPHICS, 0, "Anisotropic Filtering",
   "Keeps textures sharp when you see them at a slant.",
   "Floors, rugs and walls far down a corridor stay clearer, most of all at 1x and 2x. Textures the game made "
   "without smaller copies do not change.",
   "16x costs a little speed on older Macs.",
   k_aniso, COUNT(k_aniso), 4, 0, 0, "HP1_ANISO", k_aniso_v, apply_aniso, 0, 0, 0, 0, 0},
  {OV_GRAPHICS, "Look", "Gamma",
   "Changes how bright the whole picture is.",
   "Original is the Xbox's look, with the game's own screen curve. Modern is brighter, so dark corridors and the "
   "night are easier to see. Warm is yellower and darker.",
   "Movies and menus change too.",
   k_gamma, COUNT(k_gamma), 0, 0, 0, "RECOMP_GAMMA", k_gamma_v, apply_gamma, 0, 0, 0, 0, 0},
  {OV_GRAPHICS, 0, "Bloom",
   "Bloom adds a soft glow around bright things: torches, candles, windows and the sky.",
   "A soft haze round torches, lamps and bright windows; a room with no bright light hardly changes. The HUD, the "
   "menu panels and the movies do not change.",
   "Costs a little speed, mostly at big scales.",
   k_fx, COUNT(k_fx), 0, 0, 0, "RECOMP_EFFECTS", k_fx_v, apply_fx, 0, 0, 0, 0, 0},
  ROWS_LOOK
  {OV_SOUND, 0, "Master Volume",
   "Sets how loud the whole game is.", "Music, speech and sound effects all change together, movies too.",
   "None. The game's own volume options still work on top.",
   k_pct, COUNT(k_pct), 10, 0, 0, "RECOMP_VOLUME", k_pct_v, apply_volume, 0, 0, 0, 0, 0},
  ROW_MUTE
  {OV_CONTROLS, 0, "Vibration",
   "Lets the game rumble your controller.",
   "You feel the pad shake when the game asks for it, as on the Xbox.",
   "None. Off keeps the motors still; the game does not notice. Pads without motors never shake.",
   k_off_on, COUNT(k_off_on), 1, 0, 0, "RECOMP_VIBRATION", k_01, vibration_apply, 0, 0, 0, 0, 0},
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
  ROW_KEYBOARD("Arrows or WASD move Harry and the menus; Enter acts and selects, Esc goes back, Tab opens the Remembrall, P pauses. The full list is under Controls.")
};

// Read every frame (a dynamic row that is always visible): each step's size in its choice, and the chosen step's size
// and tier and the best step for the display the window is on in "What you will see".
// The sizes are what the renderer draws for the Picture shape now: HP1 keeps Square Pixels off (view.c), so the 1280
// columns at every shape; the switch is passed all the same, so the labels stay right if that changes.
static int scale_row_update(void) {
  static std::string labels[MAX_SCALE], see;
  int dw = 0, dh = 0, aw = 4, ah = 3, square = nv2a_vk_square != 0;
  if (!overlay_host_display_pixels(&dw, &dh)) dw = dh = 0;
  picture_shape(dw, dh, &aw, &ah);
  for (int s = 1; s <= MAX_SCALE; s++) {
    labels[s - 1] = scale_choice_label(BASE_W, BASE_H, s, aw, ah, square);
    k_hp1_scale[s - 1] = labels[s - 1].c_str();
  }
  int scale = nv2a_vk_scale_pct / 100;
  if (scale < 1) scale = 1;
  if (scale > MAX_SCALE) scale = MAX_SCALE;
  see = scale_help(BASE_W, BASE_H, scale, MAX_SCALE, dw, dh, aw, ah, GAME_SCALE_SMOOTH_MAX, square);
  g_rows[ROW_SCALE_AT].see = see.c_str();
  return 1;
}

static void hp1_paths(OverlayPaths *out) {
  out->game = getenv("RECOMP_GAME_DIR");
  out->saves = getenv("XDG_DATA_HOME");
}
static const OverlayGameInfo g_info = {"Harry Potter Sorcerer's Stone", "Xbox", OV_PAD_XBOX, hp1_paths, 0};

// Default keys by pad position. What each button does, from the game itself (2026-12-19, docs/settings-audit-hp1.md): its
// hint box names Back as the Remembrall and A as Continue; its menus show A Select and B Exit; the HUD shows Y, X, B
// and A with the action or spell of the moment beside them, and dims the one pressed; Start opens its pause menu. In
// an idle test in Hogwarts and Ollivanders (each button held 12 steps, step log and shots) White, Black, both
// triggers, the D-pad and the stick clicks changed nothing. White and Black are the pad's LB and RB.
static const OverlayControl g_controls[] = {
  {XB_A, "Action shown beside it; select", "Space|Return|Keypad Enter", nullptr},
  {XB_B, "Spell shown beside it; back", "Escape|Backspace", nullptr},
  {XB_X, "The spell shown beside it", "Left Shift", nullptr},
  {XB_Y, "The spell shown beside it", "F", nullptr},
  {XB_WHITE, "No use seen in play", "Q", nullptr},
  {XB_BLACK, "No use seen in play", "E", nullptr},
  {XB_L, "No use seen in play", "Z", nullptr},
  {XB_R, "No use seen in play", "X", nullptr},
  {XB_START, "Pause menu", "P", nullptr},
  {XB_BACK, "Remembrall (your tasks)", "Tab", nullptr},
  {XB_UP, "Menus", "Up", nullptr},
  {XB_DOWN, "Menus", "Down", nullptr},
  {XB_LEFT, "Menus", "Left", nullptr},
  {XB_RIGHT, "Menus", "Right", nullptr},
  {XB_LSTICK_X, "Move Harry", "D|Right", "A|Left"},
  {XB_LSTICK_Y, "Move Harry", "W|Up", "S|Down"},
  {XB_RSTICK_X, "Camera", "L", "J"},
  {XB_RSTICK_Y, "Camera", "I", "K"},
};

static const char *const g_about[] = {
  "Built on xboxrecomp (sp00nz, MIT), with the sound chip of xemu (LGPL-2.1). Full credits: the README.",
  "Not affiliated with Warthog, Electronic Arts, Warner Bros. or Microsoft. Build " PORT_COMMIT ", macOS arm64, Metal.",
  nullptr,
};

namespace ov {
bool settings_save();
}

extern "C" {
void game_settings_flush(void) { ov::settings_save(); }

// Resolution Scale starts at the best step for the display the game opens on, no higher than the step this game held
// 60 fps at in its heaviest room (GAME_SCALE_SMOOTH_MAX, game.cmake), when the player has saved no choice
// (settings.ini, or the 0.1 settings the installer moved; a saved value wins in the core). The host reads the
// display before it loads the settings; an unknown display keeps 2x. Reset all goes back to this step too.
const OverlayRow *overlay_game_rows(int *count) {
  int dw = 0, dh = 0, aw = 4, ah = 3;
  if (!overlay_host_display_pixels(&dw, &dh)) dw = dh = 0;
  picture_shape(dw, dh, &aw, &ah);
  g_rows[ROW_SCALE_AT].def = default_scale_choice(BASE_H, MAX_SCALE, 1, dw, dh, aw, ah, GAME_SCALE_SMOOTH_MAX);
  *count = COUNT(g_rows);
  return g_rows;
}
const OverlayGameInfo *overlay_game_info(void) { return &g_info; }
const OverlayControl *overlay_game_controls(int *count) { *count = COUNT(g_controls); return g_controls; }
const char *const *overlay_game_about(void) { return g_about; }
}
