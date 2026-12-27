// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// engine_rows.inc: the settings rows both games share because they act only on the shared renderer, host and audio
// (no game hook). Included once by each games/<id>/options.cpp, inside its translation unit; P is the game's key prefix
// ("FO1", "FO2") for the rows whose keys are per game. Rows with a game hook (Picture in FlatOut) stay in the game's file.
// Needs: <cstdlib>, overlay.h, overlay_options.h, `using namespace ov`, COUNT, and the extern "C" renderer variables.

static const char *const k_off_on[] = {"Off", "On"};
static const char *const k_01[] = {"0", "1"};
// Frame Rate of a game that ran at 30 on the Xbox, saved as before (<GAME_PREFIX>_FPS60 = 0 or 1)
[[maybe_unused]] static const char *const k_rate[] = {"30 (Original)", "60"};

// ---- Graphics ----
static const char *const k_display[] = {"Window", "Full Screen"};
static void apply_display(int choice, int at_start) {
  if (!at_start) overlay_request(choice ? OVERLAY_REQ_FULLSCREEN_ON : OVERLAY_REQ_FULLSCREEN_OFF, "");
}

static const char *const k_scale[] = {"1x", "1.5x", "2x", "2.5x", "3x", "4x", "5x", "6x", "7x", "8x"};
static const char *const k_scale_v[] = {"100", "150", "200", "250", "300", "400", "500", "600", "700", "800"};
static void apply_scale(int choice, int) { nv2a_vk_scale_pct = std::atoi(k_scale_v[choice]); }

static void apply_fps_counter(int choice, int) { nv2a_mtl_fps_overlay = choice; }
static const char *const k_fps_corner[] = {"Top left", "Top right", "Bottom left", "Bottom right"};
static const char *const k_fps_corner_v[] = {"top_left", "top_right", "bottom_left", "bottom_right"};
static void apply_fps_corner(int choice, int) { nv2a_mtl_fps_corner = choice; }
static const char *const k_fps_size[] = {"Small", "Medium", "Large"};
static const char *const k_fps_size_v[] = {"small", "medium", "large"};
static void apply_fps_size(int choice, int) { nv2a_mtl_fps_size = choice; }

static void apply_fxaa(int choice, int) { nv2a_vk_fxaa = choice; }
static const char *const k_aniso[] = {"Off", "2x", "4x", "8x", "16x"};
static const char *const k_aniso_v[] = {"1", "2", "4", "8", "16"};
static void apply_aniso(int choice, int) { nv2a_vk_aniso = std::atoi(k_aniso_v[choice]); }

static const char *const k_gamma[] = {"Original", "Modern", "Warm"};
static const char *const k_gamma_v[] = {"original", "modern", "warm"};
static void apply_gamma(int, int at_start) {          // the core has already set RECOMP_GAMMA
  if (!at_start) nv2a_mtl_post_reload();
}

// Sharpening, Saturation, Warmth (nv2a_post.m, picture_colour.h): steps, texts and formulas of the Xbox 360 layer's rows
static const char *const k_sharp[] = {"Off (Original)", "25%", "50%", "75%", "100%"};
static const char *const k_sharp_v[] = {"0", "25", "50", "75", "100"};
static const char *const k_saturation[] = {
  "0%", "10%", "20%", "30%", "40%", "50%", "60%", "70%", "80%", "90%", "100%", "110%", "120%", "130%", "140%", "150%",
  "160%", "170%", "180%", "190%", "200%"};
static const char *const k_saturation_v[] = {
  "0", "10", "20", "30", "40", "50", "60", "70", "80", "90", "100", "110", "120", "130", "140", "150", "160", "170",
  "180", "190", "200"};
static const char *const k_warmth[] = {
  "-100", "-90", "-80", "-70", "-60", "-50", "-40", "-30", "-20", "-10", "+0", "+10", "+20", "+30", "+40", "+50",
  "+60", "+70", "+80", "+90", "+100"};
static const char *const k_warmth_v[] = {
  "-100", "-90", "-80", "-70", "-60", "-50", "-40", "-30", "-20", "-10", "0", "10", "20", "30", "40", "50", "60",
  "70", "80", "90", "100"};
static void apply_look(int, int at_start) {           // the core has already set the row's variable
  if (!at_start) nv2a_mtl_post_reload();
}

// Square Pixels (nv2a_post.m): at 16:9 and Screen the render surfaces are widened to the picture's shape (on by default
// in the renderer); Off stretches the 4:3-wide surface at present, as a plain scaler would.
static void apply_square(int choice, int) { nv2a_vk_square = choice; }

// No "Bloom + AO": in NFS Underground 2 the screen-space AO shaded flat road in hard bands (removed there 2026-12-17);
// the renderer keeps RECOMP_AO for tests only. A saved "ssao" from a test build loads as Off.
static const char *const k_fx[] = {"Off", "On"};
static const char *const k_fx_v[] = {"off", "bloom"};
static void apply_fx(int choice, int at_start) {
  // RECOMP_AO and RECOMP_BLOOM are what the renderer reads. At start a value set by hand wins; on a change always.
  setenv("RECOMP_AO", "0", !at_start);
  setenv("RECOMP_BLOOM", choice == 0 ? "0" : "0.35", !at_start);
  if (!at_start) nv2a_mtl_post_reload();
}

// ---- Sound ----
static const char *const k_pct[] = {"0%", "10%", "20%", "30%", "40%", "50%", "60%", "70%", "80%", "90%", "100%"};
static const char *const k_pct_v[] = {"0", "10", "20", "30", "40", "50", "60", "70", "80", "90", "100"};
static void apply_volume(int choice, int) { xa2_set_master_volume((float)choice / 10.0f); }

extern "C" void xa2_set_mute(int on);
static void apply_mute(int choice, int) { xa2_set_mute(choice); }

// ---- Controls ----
static const char *const k_kbd[] = {"Off", "Without a controller", "Always"};
static const char *const k_kbd_v[] = {"0", "1", "2"};
static void apply_keyboard(int choice, int) {
  static const int mode[] = {KEYS_OFF, KEYS_NO_PAD, KEYS_ALWAYS};
  overlay_set_keys_mode(mode[choice]);
}

// ---- the rows ----
#define ROW_DISPLAY \
{OV_GRAPHICS, "Display", "Display mode", \
   "Shows the game in a window or on the whole screen.", "Full Screen covers the whole display.", \
   "None. F11 also switches, for this run only.", \
   k_display, COUNT(k_display), 1, 0, 0, "RECOMP_FULLSCREEN", k_01, apply_display, 0, 0, 0, 0, 0},

#define ROW_SCALE(P) \
{OV_GRAPHICS, 0, "Resolution Scale", \
   "Draws the game with more dots than the Xbox did.", "A sharper picture in races and menus. Movies stay as they were.", \
   "Bigger scales need a faster Mac and more graphics memory. If the Mac cannot keep up, the game runs slower.", \
   k_scale, COUNT(k_scale), 2, 0, 0, P "_SCALE", k_scale_v, apply_scale, 0, 0, 0, 0, 0},

#define ROW_SHOW_FPS \
{OV_GRAPHICS, 0, "Show FPS", \
   "Shows two numbers in a corner: frames shown each second, and the slowest frame of that second in milliseconds.", \
   "Small numbers with a thin dark outline, no box.", \
   "None. Cmd+Option+F also switches it.", \
   k_off_on, COUNT(k_off_on), 0, 0, 0, "RECOMP_FPS_COUNTER", k_01, apply_fps_counter, 0, 0, 0, 0, 0},

#define ROW_FPS_CORNER \
{OV_GRAPHICS, 0, "FPS Corner", \
   "Chooses the corner of the screen where the two numbers are drawn.", \
   "The numbers move to the top or bottom, left or right corner of the screen.", \
   "None. It only matters while Show FPS is On.", \
   k_fps_corner, COUNT(k_fps_corner), 0, 0, 0, "RECOMP_FPS_CORNER", k_fps_corner_v, apply_fps_corner, 0, 0, 0, 0, 0},

#define ROW_FPS_SIZE \
{OV_GRAPHICS, 0, "FPS Size", \
   "Chooses how big the two numbers are.", "Small is the least in the way. Large is easy to read from a distance.", \
   "None. It only matters while Show FPS is On.", \
   k_fps_size, COUNT(k_fps_size), 1, 0, 0, "RECOMP_FPS_SIZE", k_fps_size_v, apply_fps_size, 0, 0, 0, 0, 0},

#define ROW_FXAA(P) \
{OV_GRAPHICS, "Quality", "Anti-Aliasing", \
   "Smooths the jagged edges of the picture.", "Cleaner edges on cars, scenery and menus.", \
   "A little slower on older Macs.", \
   k_off_on, COUNT(k_off_on), 1, 0, 0, P "_FXAA", k_01, apply_fxaa, 0, 0, 0, 0, 0},

#define ROW_ANISO(P) \
{OV_GRAPHICS, 0, "Anisotropic Filtering", \
   "Keeps roads and walls sharp when you see them at a slant.", "Clearer track surfaces far ahead.", \
   "16x costs a little speed on older Macs.", \
   k_aniso, COUNT(k_aniso), 4, 0, 0, P "_ANISO", k_aniso_v, apply_aniso, 0, 0, 0, 0, 0},

#define ROW_SQUARE(P) \
{OV_GRAPHICS, 0, "Square Pixels", \
   "At 16:9 and Screen, draws the picture on a grid of square dots instead of stretching the Xbox's 4:3 grid across.", \
   "A slightly sharper picture, most of all on thin upright lines. The scene itself does not change. Nothing changes at 4:3.", \
   "A little slower at big scales.", \
   k_off_on, COUNT(k_off_on), 1, 0, 0, P "_SQUARE", k_01, apply_square, 0, 0, 0, 0, 0},

#define ROW_GAMMA \
{OV_GRAPHICS, "Look", "Gamma", \
   "Changes how bright the whole picture is.", "Original is the Xbox's look, with the game's own screen curve. Modern is brighter. Warm is yellower and darker.", \
   "Movies and menus change too.", \
   k_gamma, COUNT(k_gamma), 0, 0, 0, "RECOMP_GAMMA", k_gamma_v, apply_gamma, 0, 0, 0, 0, 0},

#define ROW_BLOOM \
{OV_GRAPHICS, 0, "Bloom", \
   "Adds a soft glow around bright lights and the sky.", \
   "Races look softer and brighter. The 2D menus and movies do not change.", \
   "Costs a little speed, mostly at big scales.", \
   k_fx, COUNT(k_fx), 0, 0, 0, "RECOMP_EFFECTS", k_fx_v, apply_fx, 0, 0, 0, 0, 0},

// The rows every game has besides Gamma and Bloom: put it right after them, in the same group.
#define ROWS_LOOK \
{OV_GRAPHICS, 0, "Sharpening", \
   "Makes soft edges in the finished picture crisper.", \
   "Clearer outlines and small text, most at a low Resolution Scale. No bright rims.", \
   "High values show stair steps more.", \
   k_sharp, COUNT(k_sharp), 0, 0, 0, "RECOMP_SHARPENING", k_sharp_v, apply_look, 0, 0, 0, 0, 0}, \
{OV_GRAPHICS, 0, "Saturation", \
   "How strong the colors are.", "0% is black and white, 100% the game's own.", "High values lose detail in strong colors.", \
   k_saturation, COUNT(k_saturation), 10, 0, 0, "RECOMP_SATURATION", k_saturation_v, apply_look, 0, 0, 0, 0, 0}, \
{OV_GRAPHICS, 0, "Warmth", \
   "Moves the colors towards orange or blue.", "Above +0 warmer, like evening light; below +0 colder. +0 is the game's own.", "None.", \
   k_warmth, COUNT(k_warmth), 10, 0, 0, "RECOMP_WARMTH", k_warmth_v, apply_look, 0, 0, 0, 0, 0}, \
{OV_GRAPHICS, 0, "HDR", \
   "Experimental. Lets the brightest parts of the picture shine brighter than white.", \
   "Sky, lamps and fire stand out on a screen with HDR (XDR). On any other screen nothing changes.", \
   "White text and menus get brighter too. Needs a restart.", \
   k_off_on, COUNT(k_off_on), 0, 1, 0, "RECOMP_HDR", k_01, 0, 0, 0, 0, 0, 0},

#define ROW_VOLUME \
{OV_SOUND, 0, "Master Volume", \
   "Sets how loud the whole game is.", "Music, engines and effects all change together.", \
   "None. The game's own volume options still work on top.", \
   k_pct, COUNT(k_pct), 10, 0, 0, "RECOMP_VOLUME", k_pct_v, apply_volume, 0, 0, 0, 0, 0},

#define ROW_MUTE \
{OV_SOUND, 0, "Mute", \
   "Turns the sound off and keeps the volume you chose.", "Off again: the sound is back as loud as before.", "None.", \
   k_off_on, COUNT(k_off_on), 0, 0, 0, "RECOMP_MUTE", k_01, apply_mute, 0, 0, 0, 0, 0},

#define ROW_KEYBOARD(SEE) \
{OV_CONTROLS, 0, "Keyboard as Controller", \
   "Lets the keyboard play the game like a controller.", SEE, \
   "Always keeps it on next to a controller, as a second controller.", \
   k_kbd, COUNT(k_kbd), 1, 0, 0, "RECOMP_KEYBOARD", k_kbd_v, apply_keyboard, 0, 0, 0, 0, 0},

