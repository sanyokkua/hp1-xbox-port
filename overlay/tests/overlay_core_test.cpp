// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// The core and the layout, headless: a test table, the recording draw backend, no SDL, no GPU.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

#include "../core/overlay_core.h"
#include "null_draw.h"
#include "test.h"

using namespace ov;

// ---- the test table ----
static int g_apply_choice = -1, g_apply_start = -1, g_apply_calls = 0;
static int g_debug = 0, g_hidden_visible = 0, g_action_runs = 0;
static void apply_rec(int c, int at_start) { g_apply_choice = c; g_apply_start = at_start; g_apply_calls++; }
static int get_debug() { return g_debug; }
static void set_debug(int c) { g_debug = c; }
static void run_action() { g_action_runs++; }
static int hidden_visible() { return g_hidden_visible; }

static const char *const kOnOff[] = {"Off", "On"};
static const char *const kOnOffV[] = {"0", "1"};
static const char *const kMode[] = {"Window", "Fullscreen", "Borderless"};
static const char *const kModeV[] = {"w", "f", "b"};

static OverlayRow kRows[] = {   // not const: a test changes a default, as a game does for its Resolution Scale
  {OV_GRAPHICS, "Display", "Display mode", "Shows the game in a window or on the whole screen.", "A window or the full screen.", "None.",
   kMode, 3, 0, 0, 0, "T_MODE", kModeV, apply_rec, 0, 0, 0, 0, 0},
  {OV_GRAPHICS, "Quality", "Aspect ratio", "Sets the shape of the picture.", "Black bars or a wide picture.", "Needs a restart.",
   kOnOff, 2, 0, 1, 0, "T_ASPECT", kOnOffV, 0, 0, 0, 0, 0, 0},
  {OV_GRAPHICS, 0, "Hidden row", "Never shown here.", "Nothing.", "None.", kOnOff, 2, 0, 0, 0, "T_HIDE", kOnOffV, 0, 0, 0, 0, 0, hidden_visible},
  {OV_CONTROLS, 0, "Vibration", "Lets the pad rumble.", "You feel hits.", "Uses more battery.", kOnOff, 2, 1, 0, 0, "T_VIB", kOnOffV, 0, 0, 0, 0, 0, 0},
  {OV_TWEAKS, 0, "Skip intro", "Jumps over the logos.", "The menu shows sooner.", "Changes the original game.", kOnOff, 2, 0, 0, 1, "T_INTRO", kOnOffV, 0, 0, 0, 0, 0, 0},
  {OV_OTHER, 0, "Debug logging", "Writes more to the logs.", "Nothing changes.", "Logs grow.", kOnOff, 2, 0, 0, 0, 0, 0, 0, get_debug, set_debug, 0, 0, 0},
  {OV_OTHER, 0, "Cache", "Clears saved shaders.", "A short pause.", "None.", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, run_action, "Clear", 0},
};
// the port's own game-folder variable (a test run points it somewhere else than HOME)
static void test_paths(OverlayPaths *p) {
  const char *g = getenv("T_GAME_DIR");
  if (g && *g) p->game = g;
}
static const OverlayGameInfo kInfo = {"Test Racer", "PlayStation 2", OV_PAD_PS, test_paths, 0};
static const OverlayGameInfo kInfoPs1 = {"Test Racer", "PlayStation", OV_PAD_PS1, test_paths, 0};
static const OverlayGameInfo *g_info = &kInfo;
static const OverlayControl kControls[] = {
  {PS_CROSS, "Accelerate", "W", nullptr}, {PS_SQUARE, "Brake", "S", nullptr}, {PS_CIRCLE, "Handbrake", "Space", nullptr}, {PS_START, "Pause", "Return", nullptr}, {PS_LSTICK_X, "Steer", "Right|D", "Left|A"},
};
static bool g_long_controls = false, g_keyless = false;
static const OverlayControl kKeyless[] = {{PS_CROSS, "Accelerate", nullptr, nullptr}};   // the game reads the keyboard itself
static const OverlayControl kLongControls[] = {{PS_R3, "Speed Boost", "Left Shift", nullptr}, {PS_CIRCLE, "Horn / Siren / Next suspect", "H", nullptr}};
extern "C" {
// g_dep: Vibration's default follows Display mode (Off in Fullscreen), as a game's Resolution Scale follows Picture
static int g_dep = 0;
const OverlayRow *overlay_game_rows(int *n) {
  if (g_dep) { const char *m = getenv("T_MODE"); kRows[3].def = m && std::string(m) == "f" ? 0 : 1; }
  *n = (int)(sizeof kRows / sizeof kRows[0]); return kRows;
}
const OverlayGameInfo *overlay_game_info(void) { return g_info; }
const OverlayControl *overlay_game_controls(int *n) {
  if (g_keyless) { *n = 1; return kKeyless; }
  if (g_long_controls) { *n = 2; return kLongControls; }
  *n = (int)(sizeof kControls / sizeof kControls[0]); return kControls;
}
const char *const *overlay_game_about(void) { return nullptr; }
}

// ---- helpers ----
static std::string g_dir;
static void clear_env() {
  for (const char *k : {"T_MODE", "T_ASPECT", "T_HIDE", "T_VIB", "T_INTRO", "TEST_OVERLAY_SCRIPT", "TEST_OVERLAY_PAD", "TEST_OVERLAY_SHOT", "T_GAME_DIR"}) unsetenv(k);
}
static void fresh(bool wipe_dir = true) {
  clear_env();
  if (wipe_dir) { std::string c = "rm -rf '" + g_dir + "'"; if (system(c.c_str())) {} }
  g_apply_calls = 0; g_debug = 0; g_hidden_visible = 0; g_action_runs = 0;
  core_reset();
  core_set_player_dir(g_dir);
  core_load();
  core_init(0);
}
static std::string slurp(const std::string &p) { std::ifstream f(p); std::stringstream s; s << f.rdbuf(); return s.str(); }
static const OverlayRow &row(int i) { return kRows[i]; }
static void times(Act a, int n) { for (int i = 0; i < n; i++) act(a); }

// ---- tests ----
static void test_sections_and_items() {
  fresh();
  std::vector<int> s = visible_sections();
  CHECK(s.size() == 4);                                    // Sound has no rows: hidden
  CHECK(s[0] == OV_GRAPHICS && s[1] == OV_CONTROLS && s[2] == OV_TWEAKS && s[3] == OV_OTHER);
  CHECK(items(OV_SOUND).empty());
  CHECK(items(OV_GRAPHICS).size() == 2);                   // the row with visible() == 0 is not there
  g_hidden_visible = 1;
  CHECK(items(OV_GRAPHICS).size() == 3);
  std::vector<Item> c = items(OV_CONTROLS);                // diagram, Test, game row, keys reset
  CHECK(c.size() == 4 && c[0].pad && std::string(c[1].row->label) == "Test controller and keys");
  CHECK(std::string(c[3].row->label) == "Keyboard keys");
  std::vector<Item> o = items(OV_OTHER);                   // game rows, folders, About, reset
  CHECK(o.size() == 2 + 3 + 1 + 1);
  CHECK(std::string(o.back().row->label) == "All settings");
}

// Opens the menu with the focus on the section's rows (the menu opens on the sections column).
static void open_rows() { menu_open(); core().zone = ZONE_ROWS; }

// The mouse pointer shows over the menu only: hidden over the game, in a window and full screen.
static void test_cursor() {
  fresh();
  CHECK(!cursor_shown());
  menu_open(); CHECK(cursor_shown());
  menu_close(); CHECK(!cursor_shown());
}

static void test_navigation() {
  fresh();
  menu_open();
  // three zones: the menu opens on the sections column
  CHECK(core().open && core().sec == OV_GRAPHICS && core().zone == ZONE_SECTIONS);
  act(ACT_DOWN); CHECK(core().sec == OV_CONTROLS && core().zone == ZONE_SECTIONS);   // Sound is skipped
  act(ACT_DOWN); CHECK(core().sec == OV_TWEAKS);
  act(ACT_UP); act(ACT_UP); CHECK(core().sec == OV_GRAPHICS);
  act(ACT_UP); CHECK(core().sec == OV_OTHER);              // wraps
  act(ACT_DOWN); CHECK(core().sec == OV_GRAPHICS);
  // Accept (or Right) goes into the section's rows
  act(ACT_ACCEPT); CHECK(core().zone == ZONE_ROWS && core().item == 0 && core().sec == OV_GRAPHICS);
  act(ACT_UP); CHECK(core().item == 0);                    // the first row: stays
  act(ACT_DOWN); CHECK(core().item == 1);
  act(ACT_DOWN); CHECK(core().zone == ZONE_ROWS && core().item == 1);   // the last row: stays, the bar is its own zone
  // Back: the rows go back to the sections, the sections close the menu
  act(ACT_BACK); CHECK(core().open && core().zone == ZONE_SECTIONS && core().sec == OV_GRAPHICS);
  act(ACT_RIGHT); CHECK(core().zone == ZONE_ROWS && core().item == 0);
  act(ACT_BACK); act(ACT_BACK); CHECK(!core().open);
  // RB (next) jumps to the bar from anywhere, on Close Menu; LB (prev) jumps to the sections
  menu_open(); act(ACT_NEXT); CHECK(core().zone == ZONE_BAR && core().bar == 1);
  act(ACT_LEFT); CHECK(core().bar == 0);
  act(ACT_RIGHT); CHECK(core().bar == 1);
  act(ACT_RIGHT); CHECK(core().bar == 1);
  act(ACT_UP); act(ACT_DOWN); CHECK(core().zone == ZONE_BAR);   // Up/Down stay in the bar
  act(ACT_PREV); CHECK(core().zone == ZONE_SECTIONS && core().sec == OV_GRAPHICS);
  act(ACT_ACCEPT); act(ACT_DOWN); act(ACT_NEXT); CHECK(core().zone == ZONE_BAR);
  act(ACT_BACK); CHECK(core().open && core().zone == ZONE_SECTIONS);   // Back from the bar: the sections
  act(ACT_ACCEPT); act(ACT_DOWN); act(ACT_PREV); CHECK(core().zone == ZONE_SECTIONS && core().sec == OV_GRAPHICS);
  // two presses from opening to Exit Game: RB, Left
  menu_close(); menu_open(); act(ACT_NEXT); act(ACT_LEFT); CHECK(core().zone == ZONE_BAR && core().bar == 0);
  menu_close();
  // a reopened menu starts on the sections, at the section it was on
  menu_open(); act(ACT_DOWN); menu_close(); menu_open();
  CHECK(core().zone == ZONE_SECTIONS && core().sec == OV_CONTROLS);
  // an action row has nothing to change: Left leads back to the sections column
  core().zone = ZONE_ROWS; core().sec = OV_OTHER; core().item = 1;   // "Cache" is an action row
  act(ACT_RIGHT); CHECK(core().zone == ZONE_ROWS);
  act(ACT_LEFT); CHECK(core().zone == ZONE_SECTIONS);
  // the bar: Accept on Close Menu closes
  core().zone = ZONE_BAR; core().bar = 1;
  act(ACT_ACCEPT); CHECK(!core().open);
  // mapping table: Up/Down walk its lines, then leave it
  open_rows(); core().sec = OV_CONTROLS; core().item = 0; core().mapi = 0;
  act(ACT_DOWN); CHECK(core().item == 0 && core().mapi == 1);
  times(ACT_DOWN, 3); CHECK(core().item == 0 && core().mapi == 4);
  act(ACT_DOWN); CHECK(core().item == 1);                  // Test controller and keys
  act(ACT_UP); CHECK(core().item == 0 && core().mapi == 4);
}

static void test_values_and_restart() {
  fresh();
  open_rows();
  CHECK(row_value(&row(0)) == 0);
  act(ACT_RIGHT);
  CHECK(row_value(&row(0)) == 1 && g_apply_choice == 1 && g_apply_start == 0);
  CHECK(std::string(getenv("T_MODE")) == "f");             // a keyed row also sets its environment variable
  act(ACT_RIGHT); act(ACT_RIGHT);
  CHECK(row_value(&row(0)) == 2);                          // stops at the end
  act(ACT_ACCEPT); CHECK(row_value(&row(0)) == 0);         // Accept cycles
  act(ACT_LEFT); CHECK(row_value(&row(0)) == 0);

  core().item = 1;                                         // the restart row
  CHECK(!row_restart_tag(&row(1)));
  act(ACT_RIGHT);
  CHECK(row_value(&row(1)) == 1 && row_restart_tag(&row(1)));
  act(ACT_LEFT);
  CHECK(!row_restart_tag(&row(1)));                        // back to the running value: no tag
  CHECK(!row_restart_tag(&row(0)));                        // other rows never carry it

  core().sec = OV_OTHER; core().item = 0;                  // a game-owned row: the game keeps the value
  act(ACT_ACCEPT);
  CHECK(g_debug == 1 && row_value(&row(5)) == 1);
  g_debug = 0; CHECK(row_value(&row(5)) == 0);             // read again every time
  core().item = 1; act(ACT_ACCEPT); CHECK(g_action_runs == 1);
}

static void test_settings_file() {
  fresh();
  open_rows();
  act(ACT_RIGHT); act(ACT_RIGHT);                          // mode = 2
  core().sec = OV_TWEAKS; core().item = 0; act(ACT_ACCEPT);   // intro = 1
  input_map_bind(core().map, PS_CROSS, "X");
  settings_save();
  std::string ini = slurp(settings_path());
  CHECK(ini.compare(0, 13, "; Test Racer\n") == 0);
  CHECK(ini.find("T_MODE=b\n") != std::string::npos && ini.find("T_INTRO=1\n") != std::string::npos);
  CHECK(ini.find("key.cross=X\n") != std::string::npos && ini.find("key.square=") == std::string::npos);   // only what differs
  CHECK(access((settings_path() + ".tmp").c_str(), F_OK) != 0);   // the temporary file was renamed away

  fresh(false);                                            // a new run reads it
  CHECK(row_value(&row(0)) == 2 && row_value(&row(4)) == 1 && row_value(&row(1)) == 0);
  CHECK(g_apply_calls >= 1 && g_apply_start == 1);         // apply(value, at_start = 1)
  CHECK(std::string(getenv("T_MODE")) == "b");
  CHECK(input_map_first_key(core().map, PS_CROSS) == "X" && input_map_first_key(core().map, PS_SQUARE) == "S");
  CHECK(!row_restart_tag(&row(1)));

  clear_env();                                             // a variable set by hand wins for this run
  setenv("T_MODE", "f", 1);
  core_reset(); core_set_player_dir(g_dir); core_load();
  CHECK(row_value(&row(0)) == 1 && std::string(getenv("T_MODE")) == "f");
  act(ACT_OPEN); core().zone = ZONE_ROWS; core().item = 0; act(ACT_LEFT);           // a live change overwrites it
  CHECK(std::string(getenv("T_MODE")) == "w");

  // a defaults run: no file, the table's defaults and their environment
  fresh();
  CHECK(row_value(&row(3)) == 1 && std::string(getenv("T_VIB")) == "1");
}

// item 8: the folder paths. The port's hook wins, then paths.ini in the player folder, then the defaults.
static void test_folder_paths() {
  fresh();
  CHECK(core().game_dir == g_dir + "/game" && core().saves_dir == g_dir + "/saves" && core().logs_dir == g_dir + "/logs");
  std::string c = "mkdir -p '" + g_dir + "' && printf 'game=/ini/game\\nsaves=/ini/saves\\n' > '" + g_dir + "/paths.ini'";
  if (system(c.c_str())) {}
  fresh(false);
  CHECK(core().game_dir == "/ini/game" && core().saves_dir == "/ini/saves" && core().logs_dir == g_dir + "/logs");
  setenv("T_GAME_DIR", "/port/game", 1);                   // the port's variable beats paths.ini, only for what it gives
  core_reset(); core_set_player_dir(g_dir); core_load();
  CHECK(core().game_dir == "/port/game" && core().saves_dir == "/ini/saves");
  CHECK(core().text[5].find("/port/game") != std::string::npos);   // the "Game files" row shows it
  unsetenv("T_GAME_DIR");
}

// item 10: every change is one log line, "[overlay] <label> = <value>"
static void test_change_log() {
  fresh();
  char path[] = "/tmp/overlay_log_XXXXXX";
  int fd = mkstemp(path);
  if (fd < 0) return;
  fflush(stderr);
  int saved = dup(2);
  dup2(fd, 2);
  act(ACT_OPEN); core().zone = ZONE_ROWS; core().sec = OV_GRAPHICS; core().item = 0;
  act(ACT_RIGHT);
  row_choose(&row(3), 0);
  fflush(stderr);
  dup2(saved, 2); close(saved); close(fd);
  std::string log = slurp(path);
  remove(path);
  CHECK(log.find("[overlay] " + std::string(row(0).label) + " = ") != std::string::npos);
  CHECK(log.find("[overlay] " + std::string(row(3).label) + " = Off\n") != std::string::npos);
}

// items 12 to 14 in the menu: a PS1 digital game draws no sticks; hints and the chord follow the pad's family
static void test_ps1_and_glyphs() {
  RecordingDraw d;
  g_info = &kInfoPs1;
  fresh();
  CHECK(core().map.console == CONSOLE_PS1 && !core().map.stick_as_dpad);
  core().sec = OV_CONTROLS; core().test = true;
  d.clear(); draw_menu(d, 1280, 720);
  CHECK(!d.has_text_containing("Sticks:") && d.clips == 0);
  core().test = false;
  d.clear(); draw_menu(d, 1280, 720);
  CHECK(!d.has_text_containing("L3") && !d.has_text_containing("Left stick"));
  g_info = &kInfo;
  fresh();

  // the open chord and the hints use the connected pad's words
  InputPad pad; pad.connected = true; pad.family = FAMILY_PS4; pad.layout = LAYOUT_PLAYSTATION;
  open_rows();
  post_pad(pad); drain(10);
  d.clear(); draw_menu(d, 1280, 720);
  CHECK(d.has_text_containing("Share + Options") && d.has_text_containing("L1 Sections"));
  pad.family = FAMILY_XBOXONE; pad.layout = LAYOUT_XBOX;
  post_pad(pad); drain(20);
  d.clear(); draw_menu(d, 1280, 720);
  CHECK(d.has_text_containing("View + Menu") && d.has_text_containing("LB Sections"));
  CHECK(d.has_text_containing("Black") == false);          // the PS table has no Black; this only guards the lookups
}

static void test_reset_and_keys() {
  fresh();
  open_rows();
  act(ACT_RIGHT);
  input_map_bind(core().map, PS_CROSS, "X");
  core().sec = OV_CONTROLS;
  std::vector<Item> c = items(OV_CONTROLS);
  core().item = 3; act(ACT_ACCEPT);                        // Keyboard keys: Reset to default
  CHECK(input_map_first_key(core().map, PS_CROSS) == "W");
  CHECK(row_value(&row(0)) == 1);                          // values were not touched
  core().sec = OV_OTHER;
  core().item = (int)items(OV_OTHER).size() - 1; act(ACT_ACCEPT);   // All settings: Reset to default
  CHECK(row_value(&row(0)) == 0 && row_value(&row(3)) == 1);
  CHECK(std::string(getenv("T_MODE")) == "w");

  // remap in the mapping table: Accept, then a key
  core().sec = OV_CONTROLS; core().item = 0; core().mapi = 1;   // Brake (Square)
  act(ACT_ACCEPT); CHECK(core().wait_key);
  post_key("W", true, 0); drain(10);                       // W is Cross's: they swap
  CHECK(!core().wait_key && input_map_first_key(core().map, PS_SQUARE) == "W" && input_map_first_key(core().map, PS_CROSS) == "S");
  core().mapi = 0; act(ACT_ACCEPT);
  post_key("Escape", true, 0); drain(20);                  // Escape cancels the capture
  CHECK(!core().wait_key && input_map_first_key(core().map, PS_CROSS) == "S" && core().open);
  CHECK(slurp(settings_path()).find("key.square=W\n") != std::string::npos);
}

// settings.ini keeps only what the player chose that differs from the default (docs/settings-overlay.md, section 5):
// an untouched row follows its default, also a default the game sets at each start (Resolution Scale: the display's
// best step), and a later default change needs no migration.
static bool has_line(const std::string &ini, const char *prefix) { return ini.find(std::string("\n") + prefix) != std::string::npos; }
static void test_settings_only_changed() {
  fresh();
  settings_save();                                         // a quit with nothing changed (game_settings_flush)
  std::string ini = slurp(settings_path());
  CHECK(ini == "; Test Racer\n");                          // no row, no key: all follow their defaults
  open_rows(); act(ACT_RIGHT);                             // Display mode: Fullscreen (changed)
  ini = slurp(settings_path());
  CHECK(has_line(ini, "T_MODE=f\n") && !has_line(ini, "T_VIB=") && !has_line(ini, "T_ASPECT=") && !has_line(ini, "key."));
  act(ACT_LEFT);                                           // back to the default: the line goes
  CHECK(!has_line(slurp(settings_path()), "T_MODE="));

  // an untouched row follows a default that changed between runs (the display's best step on another Mac)
  kRows[3].def = 0;
  fresh(false);
  CHECK(row_value(&row(3)) == 0);
  kRows[3].def = 1;
  fresh(false);
  CHECK(row_value(&row(3)) == 1);
  // a chosen value stays chosen when the default moves away from it
  open_rows(); core().sec = OV_CONTROLS; core().item = 2;
  CHECK(items(OV_CONTROLS)[2].row == &row(3));
  act(ACT_LEFT);                                           // Vibration Off: differs from its default
  CHECK(has_line(slurp(settings_path()), "T_VIB=0\n"));
  kRows[3].def = 0;                                        // the default becomes the chosen value: not stored again
  fresh(false);
  CHECK(row_value(&row(3)) == 0);
  settings_save();
  CHECK(!has_line(slurp(settings_path()), "T_VIB="));
  kRows[3].def = 1;

  // a file of an earlier version with every row: it loads; on the next save the lines at their default go
  std::string dir = g_dir + "/player";
  { std::string c = "rm -rf '" + g_dir + "' && mkdir -p '" + dir + "'"; if (system(c.c_str())) {} }
  { std::ofstream f(settings_path()); f << "; Test Racer\nT_MODE=w\nT_ASPECT=0\nT_HIDE=0\nT_VIB=1\nT_INTRO=1\nkey.cross=W\nkey.square=S\n"; }
  fresh(false);
  CHECK(row_value(&row(4)) == 1 && row_value(&row(0)) == 0);
  settings_save();
  ini = slurp(settings_path());
  CHECK(ini == "; Test Racer\nT_INTRO=1\n");

  // a variable set by hand wins for this run only: a save keeps the file's value, not the variable's
  setenv("T_MODE", "b", 1);
  core_reset(); core_set_player_dir(g_dir); core_load(); core_init(0);
  CHECK(row_value(&row(0)) == 2);
  settings_save();
  CHECK(!has_line(slurp(settings_path()), "T_MODE=") && has_line(slurp(settings_path()), "T_INTRO=1\n"));
  unsetenv("T_MODE");

  // keys: only a control whose keys differ; one left with no key is stored empty and read back empty
  fresh();
  input_map_bind(core().map, PS_CROSS, "S");               // S was Square's: they swap
  core().map.key[PS_CIRCLE].clear();                       // a control left with no key
  settings_save();
  ini = slurp(settings_path());
  CHECK(has_line(ini, "key.cross=S\n") && has_line(ini, "key.square=W\n") && has_line(ini, "key.circle=\n"));
  CHECK(!has_line(ini, "key.start=") && !has_line(ini, "key.left_stick_x"));
  fresh(false);
  CHECK(input_map_keys_text(core().map.key[PS_CROSS]) == "S" && input_map_keys_text(core().map.key[PS_SQUARE]) == "W");
  CHECK(core().map.key[PS_CIRCLE].empty() && input_map_first_key(core().map, PS_START) == "Return");

  // Reset all: every row and key back to its default, and the file holds none of them
  open_rows(); act(ACT_RIGHT);
  core().sec = OV_OTHER; core().item = (int)items(OV_OTHER).size() - 1; act(ACT_ACCEPT);
  CHECK(slurp(settings_path()) == "; Test Racer\n");
}

// A default that depends on another row (Resolution Scale on Picture) follows that row's loaded value at start and
// its default value after Reset all, not the value it had a moment before.
static void test_dependent_defaults() {
  g_dep = 1;
  fresh();
  CHECK(row_value(&row(3)) == 1);                          // Window: Vibration On
  open_rows(); act(ACT_RIGHT);                             // Fullscreen, stored
  CHECK(has_line(slurp(settings_path()), "T_MODE=f\n"));
  fresh(false);                                            // the next start reads Fullscreen first
  CHECK(row_value(&row(0)) == 1 && row_value(&row(3)) == 0 && std::string(getenv("T_VIB")) == "0");
  CHECK(!has_line(slurp(settings_path()), "T_VIB="));
  core().sec = OV_OTHER; core().zone = ZONE_ROWS; menu_open(); core().zone = ZONE_ROWS; core().sec = OV_OTHER;
  core().item = (int)items(OV_OTHER).size() - 1; act(ACT_ACCEPT);   // Reset all: Window, so Vibration On
  CHECK(row_value(&row(0)) == 0 && row_value(&row(3)) == 1 && std::string(getenv("T_VIB")) == "1");
  // a choice equal to the old default but not to the one the next start will have (Fullscreen: Off) is kept
  core().sec = OV_GRAPHICS; core().item = 0; core().zone = ZONE_ROWS; act(ACT_RIGHT);   // Fullscreen (Vibration's default now Off)
  core().sec = OV_CONTROLS; core().item = 2; act(ACT_LEFT); act(ACT_RIGHT);              // Vibration chosen: On
  CHECK(row_value(&row(3)) == 1 && has_line(slurp(settings_path()), "T_VIB=1\n"));
  fresh(false);
  CHECK(row_value(&row(0)) == 1 && row_value(&row(3)) == 1);
  // a variable set by hand still wins over a default that moved
  clear_env(); setenv("T_VIB", "1", 1);
  { std::ofstream f(settings_path()); f << "; Test Racer\nT_MODE=f\n"; }
  core_reset(); core_set_player_dir(g_dir); core_load(); core_init(0);
  CHECK(row_value(&row(3)) == 1);
  g_dep = 0; kRows[3].def = 1;
}

// Saves from two threads (the menu's and the quit's) land in the order they were made.
static void test_saves_in_order() {
  fresh();
  open_rows();
  std::thread t([] { for (int i = 0; i < 200; i++) settings_save(); });
  for (int i = 0; i < 200; i++) act(i % 2 ? ACT_LEFT : ACT_RIGHT);
  act(ACT_RIGHT);
  t.join();
  settings_save();
  CHECK(has_line(slurp(settings_path()), "T_MODE=f\n"));
}

// A save that fails (a full disk, a folder that may not be written) keeps the old file, is logged once until a save works
// again, stays marked unsaved, and the next change or the quit writes it.
static std::string stderr_of(const std::function<void()> &f) {
  std::string log = g_dir + "/stderr.txt";
  std::fflush(stderr);
  int saved = dup(2);
  FILE *out = std::fopen(log.c_str(), "w");
  dup2(fileno(out), 2);
  f();
  std::fflush(stderr);
  dup2(saved, 2);
  close(saved);
  std::fclose(out);
  return slurp(log);
}
static int count_of(const std::string &s, const char *what) {
  int n = 0;
  for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + 1)) n++;
  return n;
}

static void test_failed_save() {
  fresh();
  open_rows();
  CHECK(settings_save() && !core().unsaved);
  std::string dir = settings_path().substr(0, settings_path().rfind('/')), old = slurp(settings_path());
  chmod(dir.c_str(), 0500);
  std::string log = stderr_of([] { act(ACT_RIGHT); act(ACT_RIGHT); CHECK(!settings_save()); });
  CHECK(core().unsaved);
  CHECK(slurp(settings_path()) == old);
  CHECK(count_of(log, "cannot save") == 1);
  chmod(dir.c_str(), 0700);
  CHECK(settings_save() && !core().unsaved);                  // the quit's flush
  CHECK(has_line(slurp(settings_path()), "T_MODE=b\n"));
  chmod(dir.c_str(), 0500);                                   // a new run of failures is logged again
  CHECK(count_of(stderr_of([] { act(ACT_LEFT); }), "cannot save") == 1);
  chmod(dir.c_str(), 0700);
  act(ACT_LEFT);                                              // the next change writes it
  CHECK(!core().unsaved);
}

static void test_script_parsers() {
  std::vector<ScriptStep> s = parse_script("5:shot,1:open, 2.5:down ,3:accept,bogus,4:nope,x:open,6:test,7:prev,8:next,9:back,10:left,11:right,12:up,13:close");
  CHECK(s.size() == 12);
  CHECK(s[0].act == ACT_OPEN && s[0].t == 1.0 && s[1].act == ACT_DOWN && s[1].t == 2.5);
  CHECK(s[3].act == ACT_SHOT && s[3].t == 5.0);            // sorted by time
  CHECK(parse_script("").empty() && parse_script(nullptr).empty());
  std::vector<PadStep> p = parse_pad_script("2:lx=0.5,1:south=1,3:lt=1,4:nothing=1,bad,5:south=0,6:dpad_up=1");
  CHECK(p.size() == 5);
  CHECK(p[0].pos == POS_SOUTH && p[0].value == 1.0f && p[1].pos == POS_LX && p[1].value == 0.5f);
  CHECK(p[4].pos == POS_DPAD_UP);
}

static void test_script_runs() {
  fresh();
  setenv("TEST_OVERLAY_SCRIPT", "1:open,2:accept,3:down,4:prev,5:down,6:shot,8:close", 1);
  setenv("TEST_OVERLAY_PAD", "1:south=1,3:south=0,3:lx=0.3", 1);
  setenv("TEST_OVERLAY_SHOT", "/tmp/test_shot", 1);
  core_init(10000);                                        // times count from overlay_init
  drain(10500); CHECK(!core().open);
  drain(11000); CHECK(core().open);
  drain(12000); CHECK(core().zone == ZONE_ROWS);
  CHECK(core().pad_eff.v[POS_SOUTH] == 1.0f);              // injected pad input reaches the game's view
  drain(13000); CHECK(core().item == 1);
  CHECK(core().pad_eff.v[POS_SOUTH] == 0.0f && core().pad_eff.v[POS_LX] == 0.3f);
  drain(14000); CHECK(core().zone == ZONE_SECTIONS);
  drain(15000); CHECK(core().sec == OV_CONTROLS);
  drain(16000);
  std::string path;
  CHECK(take_shot(path) && path == "/tmp/test_shot0.bmp");
  CHECK(!take_shot(path));
  drain(36000); CHECK(core().open);                        // stopped for 20 s: the script stood too
  drain(38000); CHECK(!core().open);
  clear_env();
}

static void test_note() {
  fresh();
  RecordingDraw d;
  CHECK(!draw_note(d, 1280, 720, 1000));                    // nothing was asked for
  overlay_note("Press Start to skip", 5000);
  CHECK(draw_note(d, 1280, 720, 1000) && d.has_text("Press Start to skip"));   // its time starts with its first picture
  CHECK(d.max_x < 1280 && d.max_y < 720);
  CHECK(draw_note(d, 1280, 720, 5999) && !draw_note(d, 1280, 720, 6000) && !draw_note(d, 1280, 720, 5000));
  overlay_note("one", 5000), overlay_note("two", 5000);
  d.clear();
  CHECK(draw_note(d, 1280, 720, 9000) && d.has_text("two") && !d.has_text("one"));
  overlay_note(nullptr, 0);                                 // taken away early
  CHECK(!draw_note(d, 1280, 720, 9001));
}

static void test_input_block() {
  fresh();
  CHECK(!input_blocked());
  menu_open(); CHECK(input_blocked());
  post_key("Escape", true, 0); drain(10);                  // closes (from the sections); Escape is still down
  CHECK(!core().open && input_blocked());
  post_key("Escape", false, 0); drain(20);
  CHECK(!input_blocked());

  open_rows();
  InputPad p; p.connected = true; p.v[POS_SOUTH] = 1;
  post_pad(p); drain(30);                                  // a pad button is held while the menu closes
  menu_close(); drain(40);
  CHECK(input_blocked());
  p.v[POS_SOUTH] = 0; p.v[POS_LX] = 0.9f;                  // a stick direction counts too
  post_pad(p); drain(50); CHECK(input_blocked());
  p.v[POS_LX] = 0; p.v[POS_RT] = 0.8f;
  post_pad(p); drain(60); CHECK(input_blocked());
  p.v[POS_RT] = 0;
  post_pad(p); drain(70); CHECK(!input_blocked());

  open_rows(); post_key("W", true, 0); drain(80);          // a key held across the close, and the game's read
  menu_close(); drain(90); CHECK(input_blocked());
  ConsoleValue out[PS_COUNT];
  CHECK(overlay_input_read(out) == PS_COUNT && out[PS_CROSS].down == 0);   // neutral while blocked
  post_key("W", false, 0); drain(100); CHECK(!input_blocked());
  post_key("W", true, 0); drain(110);
  CHECK(overlay_input_read(out) == PS_COUNT && out[PS_CROSS].down == 1 && out[PS_CROSS].value == 255);
  overlay_set_dead_zone(0.25f); CHECK(overlay_input_map()->dead_zone == 0.25f);
  CHECK(!overlay_input_map()->stick_range);
  overlay_set_stick_range(1); CHECK(overlay_input_map()->stick_range);
  overlay_set_stick_range(0); CHECK(!overlay_input_map()->stick_range);
  CHECK(overlay_input_map()->console == CONSOLE_PS && out[PS_LSTICK_X].value == 128);
}

static void test_open_keys_and_combo() {
  fresh();
  CHECK(key_would_be_used("F1", true, 0) && !key_would_be_used("F1", false, 0));   // key-ups never
  CHECK(!key_would_be_used("W", true, 0));                 // closed: the game gets its keys
  CHECK(key_would_be_used(",", true, MOD_GUI) && !key_would_be_used(",", true, 0));
  post_key("F1", true, 0); drain(1); CHECK(core().open);
  post_key("F1", false, 0); post_key("F1", true, 0); drain(2); CHECK(!core().open);
  post_key("F1", false, 0); drain(3);
  post_key(",", true, MOD_GUI); drain(4); CHECK(core().open);
  post_key(",", false, 0); post_key(",", true, MOD_GUI); drain(5); CHECK(!core().open);
  post_key(",", false, 0); drain(6);

  InputPad p; p.connected = true;                          // Back + Start opens and closes
  p.v[POS_BACK] = 1; post_pad(p); drain(10); CHECK(!core().open);
  p.v[POS_START] = 1; post_pad(p); drain(20); CHECK(core().open);
  post_pad(p); drain(30); CHECK(core().open);              // still held: no second toggle
  p.v[POS_BACK] = p.v[POS_START] = 0; post_pad(p); drain(40);
  p.v[POS_BACK] = p.v[POS_START] = 1; post_pad(p); drain(50); CHECK(!core().open);
  p.v[POS_BACK] = p.v[POS_START] = 0; post_pad(p); drain(60);

  // pad navigation: the sections, A into the rows, D-pad, RB to the bar, LB to the sections, B back and closed
  menu_open(); post_pad(p); drain(70);
  p.v[POS_DPAD_DOWN] = 1; post_pad(p); drain(72); CHECK(core().sec == OV_CONTROLS && core().zone == ZONE_SECTIONS);
  p.v[POS_DPAD_DOWN] = 0; p.v[POS_DPAD_UP] = 1; post_pad(p); drain(74); CHECK(core().sec == OV_GRAPHICS);
  p.v[POS_DPAD_UP] = 0; p.v[POS_SOUTH] = 1; post_pad(p); drain(76); CHECK(core().zone == ZONE_ROWS && core().item == 0);
  p.v[POS_SOUTH] = 0; post_pad(p); drain(78);
  p.v[POS_DPAD_DOWN] = 1; post_pad(p); drain(80); CHECK(core().item == 1);
  p.v[POS_DPAD_DOWN] = 0; post_pad(p); drain(90);
  p.v[POS_R1] = 1; post_pad(p); drain(100); CHECK(core().zone == ZONE_BAR && core().bar == 1);
  p.v[POS_R1] = 0; p.v[POS_L1] = 1; post_pad(p); drain(110); CHECK(core().zone == ZONE_SECTIONS && core().sec == OV_GRAPHICS);
  p.v[POS_L1] = 0; p.v[POS_SOUTH] = 1; post_pad(p); drain(115); p.v[POS_SOUTH] = 0; post_pad(p); drain(117);
  p.v[POS_DPAD_RIGHT] = 1; post_pad(p); drain(120);
  CHECK(row_value(&row(0)) == 1);
  p.v[POS_DPAD_RIGHT] = 0; p.v[POS_SOUTH] = 1; post_pad(p); drain(130); CHECK(row_value(&row(0)) == 2);
  p.v[POS_SOUTH] = 0; p.v[POS_EAST] = 1; post_pad(p); drain(140); CHECK(core().open && core().zone == ZONE_SECTIONS);   // east = Back
  p.v[POS_EAST] = 0; post_pad(p); drain(142);
  p.v[POS_EAST] = 1; post_pad(p); drain(144); CHECK(!core().open);   // Back again closes
  p.v[POS_EAST] = 0; post_pad(p); drain(150);
  open_rows(); p.v[POS_LY] = -0.9f; core().item = 1; post_pad(p); drain(160); CHECK(core().item == 0);   // left stick up
}

static void test_key_repeat() {
  fresh();
  open_rows(); core().sec = OV_OTHER; core().item = 0;     // seven rows to walk
  post_key("Down", true, 0); drain(1000);
  CHECK(core().item == 1);                                 // at once
  drain(1379); CHECK(core().item == 1);
  drain(1380); CHECK(core().item == 2);                    // after 380 ms
  drain(1489); CHECK(core().item == 2);
  drain(1490); CHECK(core().item == 3);                    // then every 110 ms
  drain(1600); CHECK(core().item == 4);
  post_key("Down", false, 0); drain(1610);
  drain(3000); CHECK(core().item == 4);                    // released: it stops
  post_key("Up", true, 0); drain(3100); CHECK(core().item == 3);
  post_key("Down", true, 0); drain(3110); CHECK(core().item == 4);   // a second key takes over
  post_key("Up", false, 0); drain(3120);
  drain(3489); CHECK(core().item == 4);                    // the first key's release does not stop the second
  drain(3490); CHECK(core().item == 5);
}

// A held Right that opens a section (from the sections column) must not run on into changing its first setting; a
// held Down from the sections must not leave the old section's mouse targets live.
static void test_zone_change_hold() {
  fresh();
  menu_open(); core().sec = OV_GRAPHICS; CHECK(core().zone == ZONE_SECTIONS);
  const OverlayRow *first = items(OV_GRAPHICS)[0].row;
  int before = row_value(first);
  post_key("Right", true, 0); drain(1000);
  CHECK(core().zone == ZONE_ROWS && core().item == 0);
  drain(3000); CHECK(row_value(first) == before);         // held for 2 s: no repeat into the row
  post_key("Right", false, 0); drain(3010);
  post_key("Right", true, 0); drain(3020); CHECK(row_value(first) != before);   // a new press changes it
  post_key("Right", false, 0); drain(3030);

  fresh();
  RecordingDraw d;
  menu_open(); core().zone = ZONE_SECTIONS; core().sec = OV_GRAPHICS;
  d.clear(); draw_menu(d, 1280, 720); CHECK(!core().hits.empty());
  post_key("Down", true, 0); drain(4000); post_key("Down", false, 0); drain(4010);
  CHECK(core().sec != OV_GRAPHICS && core().hits.empty());   // a section change drops the old rows' targets

  // Back (or LB/RB) while a direction is held: the held Right must not repeat on into the rows Back just left.
  fresh();
  open_rows(); core().sec = OV_GRAPHICS; core().item = 0;
  post_key("Right", true, 0); drain(5000);
  post_key("Escape", true, 0); drain(5010); post_key("Escape", false, 0); drain(5020);
  CHECK(core().open && core().zone == ZONE_SECTIONS);
  drain(7000); CHECK(core().zone == ZONE_SECTIONS);      // still held 2 s later: no repeat
  post_key("Right", false, 0); drain(7010);
  // LB in the sections changes no zone: a held Down goes on repeating.
  post_key("Down", true, 0); drain(8000); int sec = core().sec;
  post_key("Q", true, 0); drain(8010); post_key("Q", false, 0); drain(8020);
  drain(8500); CHECK(core().zone == ZONE_SECTIONS && core().sec != sec);
  post_key("Down", false, 0); drain(8510);
}

static void test_exit_modal() {
  fresh();
  open_rows();
  core().zone = ZONE_BAR; core().bar = 0;
  act(ACT_ACCEPT);
  CHECK(core().modal && core().modal_btn == 0);            // Cancel is the default
  act(ACT_ACCEPT); CHECK(!core().modal && core().open);
  Request r;
  CHECK(!pop_request(r));
  core().zone = ZONE_BAR; core().bar = 0; act(ACT_ACCEPT);
  act(ACT_BACK); CHECK(!core().modal && core().open);      // Back cancels too
  act(ACT_ACCEPT); act(ACT_RIGHT); CHECK(core().modal_btn == 1);
  act(ACT_LEFT); CHECK(core().modal_btn == 0); act(ACT_RIGHT);
  act(ACT_ACCEPT);
  CHECK(pop_request(r) && r.what == OVERLAY_REQ_QUIT && !pop_request(r));
  CHECK(access(settings_path().c_str(), F_OK) == 0);       // the settings were saved on the way
  // while the modal is open, other keys do nothing
  fresh(); open_rows(); core().zone = ZONE_BAR; core().bar = 0; act(ACT_ACCEPT);
  int item = core().item; act(ACT_NEXT); act(ACT_DOWN); CHECK(core().item == item && core().sec == OV_GRAPHICS && core().modal);
}

static void test_test_mode() {
  fresh();
  open_rows(); core().sec = OV_CONTROLS; core().item = 1; act(ACT_ACCEPT);   // Test controller and keys
  CHECK(core().test && core().open);
  act(ACT_DOWN); act(ACT_NEXT); CHECK(core().sec == OV_CONTROLS && core().test);   // the menu is frozen
  InputPad p; p.connected = true; p.v[POS_EAST] = 1; post_pad(p); drain(10);
  CHECK(core().test && core().open);                       // east is a game button: it must stay testable
  post_key("W", true, 0); drain(20); CHECK(core().test);   // keys are swallowed and reach the map
  CHECK(input_map_key_is_down(core().map, "W"));
  post_key("Escape", true, 0); drain(30); CHECK(!core().test && core().open);   // Escape ends it
  post_key("Escape", false, 0); drain(35);
  act(ACT_TEST); CHECK(core().test);
  p.v[POS_EAST] = 0; p.v[POS_BACK] = p.v[POS_START] = 1; post_pad(p); drain(40);
  CHECK(!core().test && !core().open);                     // Back + Start leaves the test and the menu
}

static void test_jobs() {
  static int ran = 0; ran = 0;
  static int five = 5;
  overlay_post_game_job([](void *a) { ran += *(int *)a; }, &five);
  CHECK(ran == 0);
  overlay_drain_game_jobs(); CHECK(ran == 5);
  overlay_drain_game_jobs(); CHECK(ran == 5);              // once
  fresh();
  overlay_request(OVERLAY_REQ_OPEN_FOLDER, "/tmp");
  Request r; CHECK(pop_request(r) && r.what == OVERLAY_REQ_OPEN_FOLDER && r.arg == "/tmp");
  // the Open rows ask for their folder
  open_rows(); core().sec = OV_OTHER; core().item = 2; act(ACT_ACCEPT);
  CHECK(pop_request(r) && r.what == OVERLAY_REQ_OPEN_FOLDER && r.arg == g_dir + "/game");
}

static void test_event_queue_cap() {
  fresh();
  for (int i = 0; i < 1000; i++) post_wheel(1);
  size_t n; { std::lock_guard<std::mutex> g(core().lock); n = core().events.size(); }
  CHECK(n == EVENT_QUEUE_MAX);                             // the queue holds at most 256 events
  for (int i = 0; i < 300; i++) post_key("Left", i % 2 == 0, 0);
  { std::lock_guard<std::mutex> g(core().lock); n = core().events.size(); }
  CHECK(n == EVENT_QUEUE_MAX + 300);                       // a key event is never dropped: a key-up must arrive
  drain(10);
  CHECK(!input_map_key_is_down(core().map, "Left"));       // the last key-up arrived
}

// the key column shows the key names, as many as fit; long words in the help break at '/'
static void test_text_helpers() {
  Measure m = [](const std::string &s) { return (float)s.size(); };   // one unit per character
  std::vector<std::string> ks = {"Return", "Keypad Enter", "Space"};
  CHECK(key_names({}, 50, m) == "-");
  CHECK(key_names({"P"}, 50, m) == "P");
  CHECK(key_names(ks, 100, m) == "Return, Keypad Enter, Space");
  CHECK(key_names(ks, 27, m) == "Return, Keypad Enter, Space");
  CHECK(key_names(ks, 26, m) == "Return, Keypad Enter +1");
  CHECK(key_names(ks, 22, m) == "Return +2");           // "Return, Keypad Enter +1" is 23 wide
  CHECK(key_names(ks, 3, m) == "Return +2");            // never less than the first key
  CHECK(key_names({"Return", "A"}, 9, m) == "Return, A");
  CHECK(key_names({"Return", "A"}, 8, m) == "Return +1");
  fresh();
  InputMap &im = core().map;
  int ctl = -1;
  for (int i = 0; i < (int)im.key.size(); i++)
    if (control_is_axis(im.console, i) && !im.key[i].empty()) { ctl = i; break; }
  CHECK(ctl >= 0);
  if (ctl >= 0) {
    im.key[ctl] = {"D", "Right"}; im.key_neg[ctl] = {"A"};
    CHECK(key_text(im, ctl, 100, m) == "A / D, Right");
    CHECK(key_text(im, ctl, 11, m) == "A / D +1");
  }
  CHECK(key_text(im, -1, 100, m) == "");

  auto lines = wrap_text("hello big world", 9, m);
  CHECK(lines.size() == 2 && lines[0] == "hello big" && lines[1] == "world");
  lines = wrap_text("see /a/bb/ccc/dd end", 8, m);        // breaks after '/'
  CHECK(lines.size() == 4 && lines[0] == "see" && lines[1] == "/a/bb/" && lines[2] == "ccc/dd" && lines[3] == "end");
  lines = wrap_text("aaaaaaaaaa", 4, m);                   // no '/': at any character
  CHECK(lines.size() == 3 && lines[0] == "aaaa" && lines[1] == "aaaa" && lines[2] == "aa");
  lines = wrap_text("/xxxxxxxxxx/y", 4, m);
  for (const std::string &l : lines) CHECK(m(l) <= 4);
  { std::string j; for (const std::string &l : lines) j += l; CHECK(j == "/xxxxxxxxxx/y"); }
  CHECK(wrap_text("", 10, m).empty());

  CHECK(home_to_tilde("A Finder window at /home/me/Library/x.", "/home/me") == "A Finder window at ~/Library/x.");
  CHECK(home_to_tilde("at /home/me", "/home/me") == "at ~");
  CHECK(home_to_tilde("at /home/meow/x", "/home/me") == "at /home/meow/x");
  CHECK(home_to_tilde("at /home/me/a and /home/me/b", "/home/me") == "at ~/a and ~/b");
  CHECK(home_to_tilde("at /x", "") == "at /x" && home_to_tilde("at /x", "/") == "at /x");
}

// a narrow (4:3) window: a button's label never runs into the key column, and a long function name is not cut off
static void test_controls_table_fits() {
  g_long_controls = true;
  fresh();
  RecordingDraw d;
  open_rows();
  core().sec = OV_CONTROLS;
  d.em = 0.36f;                                            // Roboto Medium's, as measured in a picture of the menu
  d.clear(); draw_menu(d, 1920, 720);                      // room enough: the pad's own word too
  CHECK(d.has_text("R3 (Right stick click)") && d.has_text("Horn / Siren / Next suspect"));
  d.clear(); draw_menu(d, 960, 720);
  CHECK(d.has_text("R3") && !d.has_text_containing("R3 ("));
  CHECK(d.has_text("Circle (B)"));                         // a label that fits stays whole
  CHECK(!d.text_clipped("Next suspect"));
  g_long_controls = false;
  fresh();
}

static void test_draw_and_mouse() {
  fresh();
  RecordingDraw d;
  open_rows();
  draw_menu(d, 1280, 720);
  CHECK(d.shapes > 10 && d.clips == 0);                    // clips are balanced
  CHECK(d.has_text("Test Racer") && d.has_text("Graphics") && d.has_text("Controls") && d.has_text("Other"));
  CHECK(!d.has_text("Sound"));                             // an empty section is not drawn
  CHECK(d.has_text("Display mode") && d.has_text("Aspect ratio") && d.has_text("Quality"));
  CHECK(d.has_text("Exit Game") && d.has_text("Close Menu"));
  CHECK(d.has_text("What it does") && d.has_text("What you will see") && d.has_text("Watch out"));
  CHECK(d.max_x <= 1280.5f && d.max_y <= 720.5f);

  // item 9: the bottom hint line is never cut off, at any size (its last word is still drawn inside the clip)
  for (float w : {320.0f, 400.0f, 480.0f, 640.0f, 800.0f, 1280.0f}) {
    core().sec = OV_GRAPHICS; core().item = 0;
    d.em = 0.95f;                                          // a wide font (the real one is wider than the default guess)
    d.clear(); draw_menu(d, w, w * 9 / 16);
    CHECK(d.has_text_containing("Enter") && d.text_clipped("Enter") == false);
    d.em = 0.55f;
  }

  // every section, on a small and a big drawable, with the focus on every item
  for (float w : {640.0f, 1280.0f, 2560.0f}) {
    float h = w * 9 / 16;
    for (int s : visible_sections()) {
      core().sec = s;
      int n = (int)items(s).size();
      for (int i = 0; i < n; i++) {
        core().item = i; core().mapi = i % 4;
        d.clear(); draw_menu(d, w, h);
        CHECK(d.shapes > 10 && d.clips == 0 && d.max_x <= w + 0.5f && d.max_y <= h + 0.5f);
        CHECK(d.has_text("What it does"));
      }
    }
  }
  core().sec = OV_CONTROLS; core().item = 0;
  d.clear(); draw_menu(d, 1280, 720);
  CHECK(d.has_text("Accelerate") && d.has_text("Cross (A)") && d.has_text("Handbrake"));

  core().test = true; d.clear(); draw_menu(d, 1280, 720);  // the test and the exit box draw too
  CHECK(d.has_text_containing("Esc"));
  core().test = false; core().modal = true; d.clear(); draw_menu(d, 1280, 720);
  CHECK(d.has_text_containing("Exit Test Racer?") && d.has_text("Cancel"));
  core().modal = false; core().wait_key = true; core().mapi = 1; d.clear(); draw_menu(d, 1280, 720);
  CHECK(d.has_text_containing("press a key"));
  core().wait_key = false;

  // mouse: click a section, an arrow, a button
  core().sec = OV_GRAPHICS; core().item = 0; core().zone = ZONE_ROWS;
  d.clear(); draw_menu(d, 1280, 720);
  auto find = [&](int kind, int a, int b = -1) -> const Hit * {
    for (const Hit &h : core().hits) if (h.kind == kind && h.a == a && (b < 0 || h.b == b)) return &h;
    return nullptr;
  };
  const Hit *hs = find(HIT_SECTION, OV_TWEAKS);
  CHECK(hs != nullptr);
  if (hs) { post_mouse_button((hs->x + 5) / 1280, (hs->y + 5) / 720, true); drain(10); CHECK(core().sec == OV_TWEAKS); }
  core().sec = OV_GRAPHICS; d.clear(); draw_menu(d, 1280, 720);
  const Hit *ha = find(HIT_ARROW, 0, 1);                   // item 0, the right arrow
  CHECK(ha != nullptr);
  if (ha) { post_mouse_button((ha->x + 2) / 1280, (ha->y + 2) / 720, true); drain(20); CHECK(row_value(&row(0)) == 1 && core().item == 0); }
  const Hit *hr = find(HIT_ROW, 1);
  CHECK(hr != nullptr);
  if (hr) { post_mouse_button((hr->x + 3) / 1280, (hr->y + 3) / 720, true); drain(30); CHECK(core().item == 1 && row_value(&row(1)) == 1); }
  const Hit *hb = find(HIT_BAR, 1);
  CHECK(hb != nullptr);
  if (hb) { post_mouse_button((hb->x + 3) / 1280, (hb->y + 3) / 720, true); drain(40); CHECK(!core().open); }
  open_rows(); d.clear(); draw_menu(d, 1280, 720);
  hb = find(HIT_BAR, 0);
  if (hb) { post_mouse_button((hb->x + 3) / 1280, (hb->y + 3) / 720, true); drain(50); CHECK(core().modal); }
  d.clear(); draw_menu(d, 1280, 720);
  const Hit *hm = find(HIT_MODAL, 0);                      // Cancel
  CHECK(hm != nullptr);
  if (hm) { post_mouse_button((hm->x + 3) / 1280, (hm->y + 3) / 720, true); drain(60); CHECK(!core().modal && core().open); }
  // a click on a mapping line starts the capture
  core().sec = OV_CONTROLS; core().item = 1; d.clear(); draw_menu(d, 1280, 720);
  const Hit *hmap = find(HIT_MAP, 2);
  CHECK(hmap != nullptr);
  if (hmap) { post_mouse_button((hmap->x + 3) / 1280, (hmap->y + 3) / 720, true); drain(70); CHECK(core().wait_key && core().mapi == 2 && core().item == 0); }
  core().wait_key = false;
  // wheel: scrolls the rows, never below zero
  core().sec = OV_OTHER; core().item = 0; d.clear(); draw_menu(d, 640, 360);
  post_wheel(-3); drain(80); d.clear(); draw_menu(d, 640, 360);
  CHECK(core().scroll >= 0);
}

// two clicks before the next draw: a section tab, then a row of the old layout. The stale row must not be used.
static void test_stale_mouse_hits() {
  fresh();
  RecordingDraw d;
  open_rows();
  core().sec = OV_OTHER; core().item = 0; core().zone = ZONE_ROWS;
  d.clear(); draw_menu(d, 1280, 720);
  const Hit *hs = nullptr, *hr = nullptr;
  for (const Hit &h : core().hits) {
    if (h.kind == HIT_SECTION && h.a == OV_TWEAKS) hs = &h;
    if (h.kind == HIT_ROW && h.a == 1) hr = &h;            // the second row of Other; Tweaks has one row
  }
  CHECK(hs != nullptr && hr != nullptr);
  if (!hs || !hr) return;
  float sx = (hs->x + 5) / 1280, sy = (hs->y + 5) / 720, rx = (hr->x + 3) / 1280, ry = (hr->y + 3) / 720;
  post_mouse_button(sx, sy, true);
  post_mouse_button(rx, ry, true);                         // same frame: no draw in between
  drain(10);
  CHECK(core().sec == OV_TWEAKS && core().item >= 0 && core().item < (int)items(OV_TWEAKS).size());
}

// ---- the game's own read ----
static InputPad pad_with(int pos, float v) { InputPad p; p.connected = true; p.v[pos] = v; return p; }

static void test_game_read_ports() {
  fresh();
  core().map.keys_mode = KEYS_OFF;
  ConsoleValue out[PS_COUNT];
  CHECK(overlay_input_read_game(0, out) == -1 && overlay_input_ports() == 0);     // no pad, no port
  // post_pad alone (no drain, as when present stalls): the game sees it at once
  post_pad(pad_with(POS_SOUTH, 1));
  CHECK(core().pad_eff.v[POS_SOUTH] == 1 && overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down);
  post_pad(pad_with(POS_SOUTH, 0));
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && !out[PS_CROSS].down);
  CHECK(overlay_input_read_game(1, out) == -1);

  // two pads: the active one is port 0, the other port 1; the active one can change
  InputPad a = pad_with(POS_SOUTH, 1), b = pad_with(POS_EAST, 1);
  InputPad two[2] = {a, b};
  int src[2] = {0, 1};
  post_pads(two, src, 2);
  CHECK(overlay_input_ports() == 2 && port_source(0) == 0 && port_source(1) == 1 && port_source(2) == -1);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down && !out[PS_CIRCLE].down);
  CHECK(overlay_input_read_game(1, out) == PS_COUNT && out[PS_CIRCLE].down && !out[PS_CROSS].down);
  InputPad swapped[2] = {b, a};
  int src2[2] = {1, 0};
  post_pads(swapped, src2, 2);                             // pad 1 was touched last: it is port 0
  CHECK(port_source(0) == 1 && port_source(1) == 0);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CIRCLE].down);
  CHECK(overlay_input_read_game(1, out) == PS_COUNT && out[PS_CROSS].down);
  post_pads(two, src, 1);                                  // the second pad was unplugged
  CHECK(overlay_input_read_game(1, out) == -1 && overlay_input_ports() == 1);
  post_pads(nullptr, nullptr, 0);
  CHECK(overlay_input_ports() == 0);
}

static void test_game_read_inject() {
  fresh();
  core().map.dead_zone = 0;
  setenv("TEST_OVERLAY_PAD", "1:lx=0.5,2:south=1", 1);
  core_init(0);
  clear_env();
  ConsoleValue out[PS_COUNT];
  drain(1500);                                             // the script runs on the render thread...
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_LSTICK_X].axis == std::lround(0.5f * 32767.0f));
  drain(2500);
  post_pad(InputPad());                                    // ...and a pad posted later keeps the injected input
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down);
}

static void test_keys_modes() {
  ConsoleValue out[PS_COUNT];
  for (int mode : {KEYS_OFF, KEYS_NO_PAD, KEYS_ALWAYS}) {
    fresh();
    core().map.keys_mode = mode;
    post_key("W", true, 0);                                // W is Cross
    bool kb_without_pad = mode != KEYS_OFF;
    CHECK(overlay_input_ports() == (kb_without_pad ? 1 : 0));
    if (kb_without_pad) CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down && port_source(0) == SRC_KEYS);
    else CHECK(overlay_input_read_game(0, out) == -1);

    post_pad(pad_with(POS_SOUTH, 0));                      // a pad that is not pressing anything
    int ports = overlay_input_ports();
    CHECK(ports == (mode == KEYS_ALWAYS ? 2 : 1));
    CHECK(overlay_input_read_game(0, out) == PS_COUNT && !out[PS_CROSS].down);   // the keys are never merged into a pad
    if (mode == KEYS_ALWAYS) CHECK(overlay_input_read_game(1, out) == PS_COUNT && out[PS_CROSS].down && port_source(1) == SRC_KEYS);
    else CHECK(overlay_input_read_game(1, out) == -1);
    post_pad(pad_with(POS_EAST, 1));                       // a pad press on the pad port does not touch the keyboard's
    if (mode == KEYS_ALWAYS) CHECK(overlay_input_read_game(1, out) == PS_COUNT && out[PS_CIRCLE].down == 0);
    post_key("W", false, 0);
  }
}

static void test_keys_with_pad() {
  // One player with a pad and the keyboard: both reach port 0, and the keyboard never becomes a second player.
  ConsoleValue out[PS_COUNT];
  fresh();
  overlay_set_keys_mode(KEYS_WITH_PAD);
  CHECK(core().map.keys_mode == KEYS_WITH_PAD);
  CHECK(overlay_input_ports() == 1 && port_source(0) == SRC_KEYS);      // no pad: the keyboard alone
  post_key("W", true, 0);                                  // W is Cross
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down);

  InputPad pads[2] = {pad_with(POS_EAST, 1), pad_with(POS_NORTH, 1)};
  const int sources[2] = {2, 0};
  post_pads(pads, sources, 2);
  CHECK(overlay_input_ports() == 2 && port_source(0) == 2 && port_source(1) == 0);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down && out[PS_CIRCLE].down);
  CHECK(overlay_input_read_game(1, out) == PS_COUNT && !out[PS_CROSS].down && out[PS_TRIANGLE].down);  // the second player's pad alone
  CHECK(overlay_input_read_game(2, out) == -1);
  post_key("W", false, 0);
  for (int i = 0; i < 3; i++) overlay_input_read_game(0, out);
  CHECK(!out[PS_CROSS].down && out[PS_CIRCLE].down);

  post_key("W", true, 0), post_key("W", false, 0);         // a tap between two reads is seen next to the pad, too
  CHECK(overlay_input_read_game(1, out) == PS_COUNT && !out[PS_CROSS].down);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && !out[PS_CROSS].down);

  input_map_set_default(core().map, PS_R2, "R");           // a trigger's key, tapped while the pad holds that trigger past half
  pads[0].v[POS_RT] = 0.6f;
  post_pads(pads, sources, 2);
  post_key("R", true, 0), post_key("R", false, 0);
  for (int want : {255, 255, 153}) CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_R2].value == want);

  post_key("W", true, 0), post_key("W", false, 0);         // a tap, then the pad goes: nothing is lost, nothing is stuck
  post_pads(nullptr, nullptr, 0);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down);
  overlay_input_read_game(0, out);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && !out[PS_CROSS].down);
}

static void test_game_read_latch() {
  fresh();
  core().map.keys_mode = KEYS_NO_PAD;
  ConsoleValue out[PS_COUNT];
  post_pad(pad_with(POS_SOUTH, 0));
  post_pad_press(0, POS_SOUTH);                            // a tap that ended before the game looked
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down && out[PS_CROSS].value == 255);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down);       // min_reads 2: again
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && !out[PS_CROSS].down);
  overlay_set_latch(1, 3);
  post_pad_press(0, POS_SOUTH);
  int n = 0;
  for (int i = 0; i < 5; i++) { overlay_input_read_game(0, out); n += out[PS_CROSS].down; }
  CHECK(n == 3);
  overlay_set_latch(0, 2);                                 // off: the press is lost, as without the latch
  post_pad_press(0, POS_SOUTH);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && !out[PS_CROSS].down);
  overlay_set_latch(1, 2);

  post_pad_press(0, POS_RT);                               // a trigger past a third, now back below half
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_R2].value == 255);
  post_pad_press(0, POS_GUIDE);                            // a button the console has not: nothing
  post_pad_press(0, POS_LX);
  post_pad_press(7, POS_SOUTH);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && !out[PS_CROSS].down);

  // a blocked read clears it: a press made in the menu never arrives later
  post_pad_press(0, POS_SOUTH);
  open_rows();
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && !out[PS_CROSS].down);
  post_pad_press(0, POS_EAST);                             // and nothing is noted while it is blocked
  menu_close(); drain(10);
  CHECK(!input_blocked());
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && !out[PS_CROSS].down && !out[PS_CIRCLE].down);

  // a key tap shorter than a read: the key goes down and up before the game looks
  post_pads(nullptr, nullptr, 0);
  post_key("W", true, 0); post_key("W", false, 0);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && out[PS_CROSS].down);
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && !out[PS_CROSS].down);
  // the keys are off while a pad is connected (mode 1): a tap leaves no press for later
  post_pad(pad_with(POS_SOUTH, 0));
  post_key("W", true, 0); post_key("W", false, 0);
  post_pads(nullptr, nullptr, 0);                          // the pad goes away: the keyboard returns, with no stale press
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && !out[PS_CROSS].down);
  // a source with no port loses its latch
  post_pad(pad_with(POS_SOUTH, 0));
  post_pad_press(0, POS_SOUTH);
  post_pads(nullptr, nullptr, 0);
  overlay_input_read_game(0, out);
  post_pad(pad_with(POS_SOUTH, 0));
  CHECK(overlay_input_read_game(0, out) == PS_COUNT && !out[PS_CROSS].down);
}

static void test_rumble() {
  fresh();
  uint16_t lo = 9, hi = 9;
  CHECK(!rumble_take(0, &lo, &hi));
  overlay_rumble(1, 0x1234, 0xABCD);
  CHECK(!rumble_take(0, &lo, &hi) && rumble_take(1, &lo, &hi) && lo == 0x1234 && hi == 0xABCD);
  CHECK(!rumble_take(1, &lo, &hi));                        // once
  overlay_rumble(0, 0, 0);                                 // stopping is a message too
  CHECK(rumble_take(0, &lo, &hi) && lo == 0 && hi == 0);
  overlay_rumble(9, 1, 1); overlay_rumble(-1, 1, 1);
  CHECK(!rumble_take(9, &lo, &hi));
}

// a control without a default key takes none, and no row offers to reset the keys
static void test_controls_without_keys() {
  g_keyless = true;
  fresh();
  open_rows();
  core().sec = OV_CONTROLS; core().item = 0; core().mapi = 0;
  act(ACT_ACCEPT); CHECK(!core().wait_key);
  for (const Item &i : items(OV_CONTROLS)) CHECK(!i.row || std::string(i.row->label) != "Keyboard keys");
  g_keyless = false;
  fresh();
  bool reset = false;
  for (const Item &i : items(OV_CONTROLS)) reset |= i.row && std::string(i.row->label) == "Keyboard keys";
  CHECK(reset);
}

// an axis row asks for two keys; the lists are saved and read back
static void test_axis_capture() {
  fresh();
  open_rows();
  core().sec = OV_CONTROLS; core().item = 0; core().mapi = 4;       // Steer: two keys
  CHECK(control_at(4)->console_control == PS_LSTICK_X && core().map.key_neg[PS_LSTICK_X][1] == "A");
  act(ACT_ACCEPT); CHECK(core().wait_key && core().wait_half == 0);
  post_key("Z", true, 0); drain(10);                       // the first key is the negative one
  CHECK(core().wait_key && core().wait_half == 1 && input_map_first_key(core().map, PS_LSTICK_X, true) == "Z");
  post_key("Z", false, 0); post_key("X", true, 0); drain(20);
  CHECK(!core().wait_key && input_map_first_key(core().map, PS_LSTICK_X) == "X");
  CHECK(slurp(settings_path()).find("key.left_stick_x.negative=Z|A\n") != std::string::npos);
  act(ACT_ACCEPT); post_key("Escape", true, 0); drain(30); // Escape leaves it as it was
  CHECK(!core().wait_key && input_map_first_key(core().map, PS_LSTICK_X, true) == "Z");
}

static void test_axis_keys_and_ini() {
  fresh();
  core().map.console = CONSOLE_PS;
  input_map_set_default(core().map, PS_LSTICK_X, "Right|D", "Left|A");
  input_map_set_default(core().map, PS_CROSS, "W|Return");
  open_rows();
  input_map_bind(core().map, PS_CROSS, "X");
  input_map_bind_axis(core().map, PS_LSTICK_X, false, "Z");
  settings_save();
  std::string ini = slurp(settings_path());
  CHECK(ini.find("key.cross=X|Return\n") != std::string::npos);
  CHECK(ini.find("key.left_stick_x=") == std::string::npos && ini.find("key.left_stick_x.negative=Z|A\n") != std::string::npos);
  fresh(false);
  CHECK(input_map_keys_text(core().map.key[PS_CROSS]) == "X|Return");
  CHECK(input_map_keys_text(core().map.key[PS_LSTICK_X]) == "Right|D" && input_map_keys_text(core().map.key_neg[PS_LSTICK_X]) == "Z|A");
}

// Choices go from the original or lowest (or off) on the left to the highest on the right (docs/settings-overlay.md).
static bool order_ok(std::initializer_list<const char *> l) {
  static const char *buf[16]; int n = 0;
  for (const char *c : l) buf[n++] = c;
  OverlayRow r{}; r.label = "Row"; r.choices = buf; r.n = n;
  return row_order_problem(&r) == nullptr;
}

static void test_choice_order() {
  CHECK(order_ok({"Off", "On"}));
  CHECK(order_ok({"1x", "1.5x", "2x", "4x"}));
  CHECK(order_ok({"30", "60", "120", "Unlimited"}));
  CHECK(order_ok({"Off", "2x", "4x", "8x", "16x"}));
  CHECK(order_ok({"0%", "50%", "100%"}));
  CHECK(order_ok({"Original", "Modern", "Warm"}));
  CHECK(order_ok({"Original 4:3", "16:9 wide", "16:10"}));     // aspect ratios are not one number: not checked
  CHECK(order_ok({"Window", "Full Screen"}));
  CHECK(!order_ok({"On", "Off"}));
  CHECK(!order_ok({"Bloom", "Bloom + AO", "Off"}));
  CHECK(!order_ok({"60", "30"}));
  CHECK(!order_ok({"4x", "2x", "1x"}));
  CHECK(!order_ok({"Modern", "Original"}));
  CHECK(!order_ok({"30", "Unlimited", "60"}));
  CHECK(!order_ok({"Without a controller", "Always", "Off"}));
}

// ---- layout: the rows never go under the help panel, the focused line always shows ----
static void test_layout_and_scroll() {
  // the parts, for many window shapes: rows end where the help starts, the help ends where the footer starts
  for (float h : {240.0f, 360.0f, 480.0f, 720.0f, 1080.0f, 2234.0f})
    for (float ratio : {1.0f, 4.0f / 3, 1.6f, 16.0f / 9, 21.0f / 9}) {
      Layout L = menu_layout(h * ratio, h);
      CHECK(L.rh > 0);
      CHECK(L.ry + L.rh <= L.hy + 0.01f && L.hy + L.hh <= L.fy + 0.01f && L.fy + L.fh <= L.py + L.ph + 0.01f);
      CHECK(L.hh > 0 && L.hx == L.rx && L.hw == L.rw);
    }
  // scroll_to_show: no move when it shows, minimal move when not, clamped, a tall line shows its top
  CHECK(scroll_to_show(0, 10, 50, 8, 300, 1000) == 0);
  CHECK(scroll_to_show(0, 400, 450, 8, 300, 1000) == 158);
  CHECK(scroll_to_show(500, 100, 150, 8, 300, 1000) == 92);
  CHECK(scroll_to_show(0, 900, 990, 8, 300, 1000) == 698);
  CHECK(scroll_to_show(50, 20, 900, 8, 300, 1000) == 12);
  CHECK(scroll_to_show(0, 0, 10, 8, 300, 100) == 0);

  // every section, every focus, at several sizes: the focused line is inside the rows area, which ends above the help
  fresh();
  RecordingDraw d;
  open_rows();
  for (float w : {640.0f, 960.0f, 1280.0f, 1280.0f, 2560.0f}) {
    float h = w == 960.0f ? 720.0f : w * 9 / 16;           // one 4:3 size
    for (int s : visible_sections()) {
      core().sec = s;
      int n = (int)items(s).size();
      for (int i = 0; i < n; i++)
        for (int m = 0; m < (items(s)[i].pad ? core().ncontrols : 1); m++) {
          core().item = i; core().mapi = m; core().zone = ZONE_ROWS; core().follow = true;
          d.clear(); draw_menu(d, w, h);
          CHECK(core().view_bottom <= core().help_top + 0.01f);
          CHECK(core().focus_valid);
          if (!(core().focus_top >= core().view_top - 0.5f && core().focus_bottom <= core().view_bottom + 0.5f))
            std::fprintf(stderr, "hidden: section %d item %d map %d at %gx%g\n", s, i, m, w, h);
          CHECK(core().focus_top >= core().view_top - 0.5f && core().focus_bottom <= core().view_bottom + 0.5f);
        }
    }
  }
  // moving down with the keys to the last row of every section keeps it in view; so does a window that gets smaller
  for (int s : visible_sections()) {
    core().sec = s; core().item = 0; core().mapi = 0; core().zone = ZONE_ROWS; core().follow = true; core().scroll = 0;
    d.clear(); draw_menu(d, 1280, 720);
    for (int k = 0; k < 40; k++) { act(ACT_DOWN); d.clear(); draw_menu(d, 1280, 720); if (core().zone == ZONE_BAR) break; CHECK(core().focus_bottom <= core().view_bottom + 0.5f && core().focus_top >= core().view_top - 0.5f); }
    core().zone = ZONE_ROWS; core().item = (int)items(s).size() - 1; core().mapi = std::max(0, core().ncontrols - 1); core().follow = true;
    d.clear(); draw_menu(d, 1280, 720);
    d.clear(); draw_menu(d, 640, 360);                    // the window shrinks: no key pressed, the focus must still show
    CHECK(core().focus_top >= core().view_top - 0.5f && core().focus_bottom <= core().view_bottom + 0.5f);
  }
  // leaving the rows (for the bar) must not throw the scroll back to the top
  core().sec = OV_GRAPHICS; core().item = (int)items(OV_GRAPHICS).size() - 1; core().zone = ZONE_ROWS; core().follow = true;
  d.clear(); draw_menu(d, 1280, 720);
  float before = core().scroll;
  act(ACT_NEXT); d.clear(); draw_menu(d, 1280, 720);
  CHECK(core().zone == ZONE_BAR && core().scroll == before);
}

static void test_test_exit_hold() {
  fresh();
  {   // starting the test from a scrolled list: the picture and its status lines are shown from the top
    RecordingDraw d0;
    open_rows(); core().sec = OV_CONTROLS; core().item = (int)items(OV_CONTROLS).size() - 1; core().follow = true;
    d0.clear(); draw_menu(d0, 640, 360); core().scroll = 50;
    act(ACT_TEST); d0.clear(); draw_menu(d0, 640, 360);
    CHECK(core().test && core().scroll == 0 && core().item == 0);
    menu_close();
  }
  fresh();
  open_rows(); act(ACT_TEST);
  InputPad p; p.connected = true;
  p.v[POS_EAST] = 1; post_pad(p); drain(100);
  CHECK(core().test && core().test_hold_t0 == 100);
  drain(600); CHECK(core().test);                          // half a second: still testing
  p.v[POS_EAST] = 0; post_pad(p); drain(700);              // a short press only lit the button
  CHECK(core().test && core().test_hold_t0 < 0 && core().open);
  p.v[POS_EAST] = 1; post_pad(p); drain(2000);
  drain(2999); CHECK(core().test);
  drain(3000); CHECK(!core().test && core().open);         // held for a second: the test ends, the menu stays
  drain(3500); CHECK(!core().test && core().open);         // still held: nothing closes the menu
  p.v[POS_EAST] = 0; post_pad(p); drain(4000);
  CHECK(!core().test && core().open);
  // the hold is drawn as a bar, and the hint names the way out
  RecordingDraw d;
  act(ACT_TEST); p.v[POS_EAST] = 1; post_pad(p); drain(5000); drain(5400);
  d.clear(); draw_menu(d, 1280, 720);
  CHECK(d.has_text_containing("hold") && d.has_text_containing("Esc"));
  CHECK(core().test);
  // a mouse click and Esc still end it
  p.v[POS_EAST] = 0; post_pad(p); drain(5500);
  post_key("Escape", true, 0); drain(5600); CHECK(!core().test && core().open);
}

static void test_folder_notice() {
  fresh();
  open_rows();
  int idx = -1;
  std::vector<Item> it = items(OV_OTHER);
  for (size_t i = 0; i < it.size(); i++) if (it[i].row && std::string(it[i].row->label) == "Saves") idx = (int)i;
  CHECK(idx >= 0);
  core().sec = OV_OTHER; core().item = idx; core().zone = ZONE_ROWS;
  drain(1000);
  act(ACT_ACCEPT);
  Request r; CHECK(pop_request(r) && r.what == OVERLAY_REQ_OPEN_FOLDER);
  CHECK(core().notice.find("Finder") != std::string::npos && core().notice.find("behind") != std::string::npos);
  RecordingDraw d;
  drain(2000); d.clear(); draw_menu(d, 1280, 720);
  CHECK(d.has_text_containing("Opened in Finder"));
  drain(1000 + NOTICE_MS + 10); d.clear(); draw_menu(d, 1280, 720);
  CHECK(!d.has_text_containing("Opened in Finder"));       // it goes away by itself
  // the rows' help says where the window is
  for (const char *label : {"Game files", "Saves", "Logs"})
    for (const Item &x : it)
      if (x.row && std::string(x.row->label) == label) CHECK(std::string(x.row->what).find("behind the game window") != std::string::npos);
}

int main() {
  char tmpl[] = "/tmp/overlay_core_test_XXXXXX";
  if (!mkdtemp(tmpl)) return 2;
  g_dir = std::string(tmpl) + "/Test Racer";
  setenv("HOME", tmpl, 1);                                 // never the real home
  test_sections_and_items();
  test_layout_and_scroll();
  test_test_exit_hold();
  test_folder_notice();
  test_choice_order();
  test_cursor();
  test_navigation();
  test_values_and_restart();
  test_settings_file();
  test_folder_paths();
  test_change_log();
  test_ps1_and_glyphs();
  test_reset_and_keys();
  test_settings_only_changed();
  test_dependent_defaults();
  test_saves_in_order();
  test_failed_save();
  test_script_parsers();
  test_script_runs();
  test_input_block();
  test_open_keys_and_combo();
  test_key_repeat();
  test_zone_change_hold();
  test_exit_modal();
  test_test_mode();
  test_jobs();
  test_event_queue_cap();
  test_text_helpers();
  test_controls_table_fits();
  test_draw_and_mouse();
  test_note();
  test_stale_mouse_hits();
  test_game_read_ports();
  test_game_read_inject();
  test_keys_modes();
  test_keys_with_pad();
  test_game_read_latch();
  test_rumble();
  test_controls_without_keys();
  test_axis_capture();
  test_axis_keys_and_ini();
  std::string c = std::string("rm -rf '") + tmpl + "'";
  if (system(c.c_str())) {}
  return TEST_RESULT();
}
