// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// example_options.cpp: the model for a port's table (overlay_options.h). "Sample Racer (PS2)" is not a game: copy this
// file, rename it, and keep only the rows your port can prove (docs/settings-overlay.md, section 8). It shows every
// kind of row:
//   keyed        the core stores the value in settings.ini, sets the environment variable `key`, calls `apply`
//   game-owned   key NULL; the game keeps the value (`get`, `set`)
//   action       runs on accept
//   dynamic      `visible` and `n` are read every frame, so a row can hide itself or change its list
//   restart      read at start only: the menu tags it "restart" while it differs from the running value
//   tweak        changes the original game: tagged "changes game"
#include <cstdio>

#include <string>

#include "core/resolution_scale.h"
#include "overlay.h"
#include "overlay_options.h"

using namespace ov;

#define P(name) OVERLAY_PREFIX "_" name                      /* environment variables the runtime reads */
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static const char *const k_off_on[] = {"Off", "On"};
static const char *const k_01[] = {"0", "1"};

// ---- the rows' values and hooks ----
static const char *const k_mode[] = {"Window", "Fullscreen"};
static void apply_mode(int choice, int at_start) {
  if (!at_start) overlay_request(choice ? OVERLAY_REQ_FULLSCREEN_ON : OVERLAY_REQ_FULLSCREEN_OFF, "");   // the main thread does it
}

static const char *const k_aspect[] = {"Original 4:3", "16:9 wide", "16:10"};
static const char *const k_aspect_v[] = {"4:3", "16:9", "16:10"};

// Resolution Scale. The base is the game's own render size, measured in the running game (docs/settings-overlay.md,
// "Resolution Scale"), and the picture's shape. Each choice shows its size and tier ("2x  1280x896  HD"); the help names
// the chosen step and the best step for the player's display (overlay_host_display_pixels). The first run starts at
// the display's best step, no higher than GAME_SCALE_SMOOTH_MAX: the highest step this game keeps at 60 fps in its
// heaviest scene, measured by the port (game.cmake sets it; 0 = not measured, no cap). See scale_row_update below.
#ifndef GAME_SCALE_SMOOTH_MAX
#define GAME_SCALE_SMOOTH_MAX 0
#endif
enum { BASE_W = 640, BASE_H = 448, PICTURE_W = 4, PICTURE_H = 3, MAX_SCALE = 4 };
static const char *k_scale[MAX_SCALE] = {"1x", "2x", "3x", "4x"};   // rewritten with the sizes by scale_row_update
static const char *const k_scale_v[] = {"1", "2", "3", "4"};
static int g_scale = 0;                                  // the choice: 0 = 1x (the original size) .. 3 = 4x
static void apply_scale(int choice, int) { g_scale = choice; }

static const char *const k_crt[] = {"Off", "Light", "Strong"};
static const char *const k_crt_v[] = {"0", "1", "2"};
static const char *const k_bright[] = {"80%", "90%", "100%", "110%", "120%"};
static const char *const k_bright_v[] = {"80", "90", "100", "110", "120"};
static const char *const k_rate[] = {"30", "60", "120", "Unlimited"};
static const char *const k_rate_v[] = {"30", "60", "120", "0"};

static const char *const k_volume[] = {"0", "10", "20", "30", "40", "50", "60", "70", "80", "90", "100"};
static const char *const k_stereo[] = {"Stereo", "Mono"};
static const char *const k_stereo_v[] = {"stereo", "mono"};

static int g_subtitles = 1;                             // a game-owned value: the game keeps it, the menu asks
static int get_subtitles(void) { return g_subtitles; }
static void set_subtitles(int choice) { g_subtitles = choice; }

static const char *const k_dead[] = {"5%", "10%", "15%", "20%", "25%"};
static void apply_dead(int choice, int) { overlay_set_dead_zone(0.05f * (float)(choice + 1)); }

static void clear_cache_job(void *) { std::puts("[sample] shader cache cleared on the game thread"); }
static void clear_cache(void) { overlay_post_game_job(clear_cache_job, nullptr); }   // game code runs on the game thread

// ---- the table ----
// Not const: Frame rate changes its own list (a dynamic row).
static int frame_rate_visible(void);
static int scale_row_update(void);
#define ROW_SCALE 2
#define ROW_RATE 6
static OverlayRow g_rows[] = {
  // Graphics
  {OV_GRAPHICS, "Display", "Display mode",
   "Shows the game in a window or on the whole screen.", "Fullscreen hides the Dock and the menu bar.", "None. Cmd+F also switches.",
   k_mode, COUNT(k_mode), 0, 0, 0, P("FULLSCREEN"), k_01, apply_mode, 0, 0, 0, 0, 0},
  {OV_GRAPHICS, 0, "Aspect ratio",
   "Sets the shape of the picture.", "4:3 keeps black bars at the sides. Wide uses the whole screen.",
   "Wide shows more at the sides, and a few menus may look stretched. Needs a restart.",
   k_aspect, COUNT(k_aspect), 0, 1, 0, P("ASPECT"), k_aspect_v, 0, 0, 0, 0, 0, 0},
  {OV_GRAPHICS, 0, "Resolution Scale",
   "Draws the game's 3D at a multiple of its original size (640×448): real extra detail, not a stretched picture.",
   "Sharper edges and text.",   /* rewritten each frame by scale_row_update */
   "Each step costs more GPU time: 4x can drop frames on older Macs. Steps above the best one only smooth edges.",
   k_scale, MAX_SCALE, 0, 0, 0, P("SCALE"), k_scale_v, apply_scale, 0, 0, 0, 0, scale_row_update},
  {OV_GRAPHICS, "Effects", "CRT effect",
   "Adds the lines of an old TV screen.", "A softer, retro picture.", "Makes small text harder to read.",
   k_crt, COUNT(k_crt), 0, 0, 0, P("CRT"), k_crt_v, 0, 0, 0, 0, 0, 0},
  {OV_GRAPHICS, 0, "Brightness",
   "Makes the whole picture darker or brighter.", "Night races are easier to see at 110% or more.", "Too high washes out colours.",
   k_bright, COUNT(k_bright), 2, 0, 0, P("BRIGHTNESS"), k_bright_v, 0, 0, 0, 0, 0, 0},
  {OV_GRAPHICS, "Frame rate", "Show FPS",
   "Shows the frames per second in a corner.", "A small green number.", "None.",
   k_off_on, 2, 0, 0, 0, P("SHOW_FPS"), k_01, 0, 0, 0, 0, 0, 0},
  {OV_GRAPHICS, 0, "Frame rate",
   "Sets how many pictures per second the game draws.", "60 and up feels smoother.",
   "120 and Unlimited need Resolution Scale 2x or less on older Macs.",
   k_rate, COUNT(k_rate), 1, 0, 0, P("FPS_CAP"), k_rate_v, 0, 0, 0, 0, 0, frame_rate_visible},
  // Sound
  {OV_SOUND, 0, "Volume",
   "Sets the game's overall loudness.", "Music, cars and voices all change together.", "None.",
   k_volume, COUNT(k_volume), 10, 0, 0, P("VOLUME"), k_volume, 0, 0, 0, 0, 0, 0},
  {OV_SOUND, 0, "Output",
   "Sends sound to both speakers in stereo, or the same sound to each.", "Mono helps with one earbud.", "None.",
   k_stereo, COUNT(k_stereo), 0, 0, 0, P("AUDIO_OUT"), k_stereo_v, 0, 0, 0, 0, 0, 0},
  {OV_SOUND, 0, "Subtitles",
   "Shows the words of the commentator as text.", "A line of text at the bottom of the picture.", "None.",
   k_off_on, 2, 1, 0, 0, 0, 0, 0, get_subtitles, set_subtitles, 0, 0, 0},
  // Controls (the diagram, the test and the key table come from the core)
  {OV_CONTROLS, 0, "Vibration",
   "Lets your controller rumble on crashes and bumps.", "You feel hits through the pad.", "Uses more battery on wireless pads.",
   k_off_on, 2, 1, 0, 0, P("RUMBLE"), k_01, 0, 0, 0, 0, 0, 0},
  {OV_CONTROLS, 0, "Stick dead zone",
   "Sets how far you must move the stick before the car steers.", "Higher stops drift from a worn stick.",
   "Too high makes steering feel slow.",
   k_dead, COUNT(k_dead), 1, 0, 0, P("DEAD_ZONE"), k_dead, apply_dead, 0, 0, 0, 0, 0},
  // Tweaks: things that change the original game
  {OV_TWEAKS, 0, "Skip intro movies",
   "Jumps over the logo and intro films at start.", "The main menu shows in a few seconds.",
   "Changes the original game: you will not see the intro.",
   k_off_on, 2, 1, 0, 1, P("SKIP_INTRO"), k_01, 0, 0, 0, 0, 0, 0},
  {OV_TWEAKS, 0, "Unlock all cars",
   "Makes every car usable from the start.", "All cars are in the garage.",
   "Changes the original game: career goals lose their reward. Saves made with it on keep the cars.",
   k_off_on, 2, 0, 0, 1, P("UNLOCK_CARS"), k_01, 0, 0, 0, 0, 0, 0},
  {OV_TWEAKS, 0, "Extra save slots",
   "Gives you 8 save slots instead of 3.", "More slots in the Load menu.",
   "Changes the original game. Needs a restart. Saves stay readable when it is off again.",
   k_off_on, 2, 0, 1, 1, P("SAVE_SLOTS"), k_01, 0, 0, 0, 0, 0, 0},
  // Other (the folders, About and the reset come from the core)
  {OV_OTHER, 0, "Debug logging",
   "Writes more detail to the log files.", "Nothing changes in the game.",
   "Logs grow faster. Turn it on only when reporting a problem.",
   k_off_on, 2, 0, 0, 0, P("DEBUG"), k_01, 0, 0, 0, 0, 0, 0},
  {OV_OTHER, 0, "Shader cache",
   "Deletes the saved shaders so they are made again.", "A short pause the next time a race loads.",
   "Only useful when the picture looks wrong after a Mac update.",
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, clear_cache, "Clear", 0},
};

// Read every frame. A game that already runs at 60 returns 0 here and the row is gone. Here the list shrinks as the
// scaling grows: 120 and Unlimited are only offered up to 2x.
static int frame_rate_visible(void) {
  g_rows[ROW_RATE].n = g_scale >= 2 ? 2 : COUNT(k_rate);
  return 1;
}

// Read every frame (a dynamic row that is always visible): puts each step's size in its choice, and the chosen step's
// size, tier and the best step for this display in "What you will see".
static int scale_row_update(void) {
  static std::string labels[MAX_SCALE], see;
  for (int s = 1; s <= MAX_SCALE; s++) {
    labels[s - 1] = scale_choice_label(BASE_W, BASE_H, s);
    k_scale[s - 1] = labels[s - 1].c_str();
  }
  int dw = 0, dh = 0;
  if (!overlay_host_display_pixels(&dw, &dh)) dw = dh = 0;
  see = scale_help(BASE_W, BASE_H, g_scale + 1, MAX_SCALE, dw, dh, PICTURE_W, PICTURE_H, GAME_SCALE_SMOOTH_MAX);
  g_rows[ROW_SCALE].see = see.c_str();
  return 1;
}

static const OverlayGameInfo g_info = {"Sample Racer (PS2)", "PlayStation 2", OV_PAD_PS, NULL, 0};   /* NULL: no paths hook; 0: no stick-as-D-pad */

// What each button does in this game, and its default key (the mapping table in Controls).
static const OverlayControl g_controls[] = {
  {PS_CROSS, "Accelerate", "W", nullptr},       {PS_SQUARE, "Brake, reverse", "S", nullptr}, {PS_CIRCLE, "Handbrake", "Space", nullptr},
  {PS_TRIANGLE, "Change camera", "C", nullptr}, {PS_R1, "Nitro", "Left Shift", nullptr},     {PS_L1, "Look back", "Q", nullptr},
  {PS_R2, "Shift up", "E", nullptr},            {PS_L2, "Shift down", "Z", nullptr},         {PS_START, "Pause", "Return", nullptr},
  {PS_SELECT, "Map", "Tab", nullptr},
};

static const char *const g_about[] = {"This is the kit's sample table, not a real game.", nullptr};

extern "C" {
// Resolution Scale starts at the display's best step, no higher than the measured smooth-60 cap, when the player has
// saved no choice (a saved value wins in the core). The host must read the display before it loads the settings; an
// unknown display keeps the fallback (here 2x, choice 1). Reset all goes back to this step too.
const OverlayRow *overlay_game_rows(int *count) {
  int dw = 0, dh = 0;
  if (!overlay_host_display_pixels(&dw, &dh)) dw = dh = 0;
  g_rows[ROW_SCALE].def = default_scale_choice(BASE_H, MAX_SCALE, 1, dw, dh, PICTURE_W, PICTURE_H, GAME_SCALE_SMOOTH_MAX);
  *count = COUNT(g_rows);
  return g_rows;
}
const OverlayGameInfo *overlay_game_info(void) { return &g_info; }
const OverlayControl *overlay_game_controls(int *count) { *count = COUNT(g_controls); return g_controls; }
const char *const *overlay_game_about(void) { return g_about; }
}
