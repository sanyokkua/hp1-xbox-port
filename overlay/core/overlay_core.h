// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// overlay_core: the menu's state and rules. No SDL, no GPU, no ImGui: the tests run it headless.
//
// Threads: the main thread posts events (post_*). The render thread calls drain(), which runs them, the key repeat and
// the test script, and calls the game table's callbacks. overlay_draw.cpp lays out and draws from this state.
#ifndef OVERLAY_CORE_H
#define OVERLAY_CORE_H

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "../input/input_map.h"
#include "../overlay.h"
#include "../overlay_options.h"
#include "draw.h"

namespace ov {

enum Act { ACT_NONE, ACT_OPEN, ACT_CLOSE, ACT_UP, ACT_DOWN, ACT_LEFT, ACT_RIGHT, ACT_ACCEPT, ACT_BACK, ACT_PREV, ACT_NEXT,
           ACT_TEST, ACT_SHOT };
enum Zone { ZONE_SECTIONS, ZONE_ROWS, ZONE_BAR };
enum { MOD_SHIFT = 1, MOD_GUI = 2 };
enum { REPEAT_FIRST_MS = 380, REPEAT_NEXT_MS = 110, EVENT_QUEUE_MAX = 256 };
enum { TEST_EXIT_HOLD_MS = 1000, NOTICE_MS = 4000 };   // hold B (east) this long to end the input test; how long a notice stays
enum { MAX_PADS = 4, SRC_KEYS = MAX_PADS };   // sources of presses: the adapter's pad slots, then the keyboard

// What the last drawn frame put where, so a click can be turned into an action.
enum HitKind { HIT_SECTION, HIT_ROW, HIT_ARROW, HIT_MAP, HIT_BAR, HIT_MODAL, HIT_PANEL };
struct Hit { float x, y, w, h; int kind, a, b; };

// One line of a section: a table row, or the controller diagram with its mapping table.
struct Item { const OverlayRow *row; bool pad; };

struct Event {
  enum Kind { KEY, MOUSE_BUTTON, WHEEL } kind = KEY;
  char name[32] = {};
  bool down = false;
  int mods = 0;
  float x = 0, y = 0;   // mouse: 0..1 of the window
  float wheel = 0;
};

struct Request { int what; std::string arg; };
struct ScriptStep { double t; Act act; };
struct PadStep { double t; int pos; float value; };

struct Core {
  // the game's table and what was learned at load
  const OverlayRow *rows = nullptr; int nrows = 0;
  const OverlayGameInfo *info = nullptr;
  const OverlayControl *controls = nullptr; int ncontrols = 0;
  std::vector<int> cur, start;                // per game row: the chosen value and the one this run started with
  std::vector<int> keep;                      // per game row: the value settings.ini stores (the file's or the menu's), -1 none;
                                              // written only while it differs from the row's default
  std::vector<OverlayRow> builtin;            // the rows the core adds
  std::string text[8];                        // what the built-in rows point at
  std::string player_dir, port_version, installer_version, installed, game_dir, saves_dir, logs_dir;
  bool loaded = false;
  bool default_pause_used = false;
  bool unsaved = false;                       // the last settings_save failed: what it should hold is only in memory (under `lock`)

  // menu state (render thread)
  bool open = false, test = false, modal = false, wait_key = false, follow = true;
  int wait_half = 0;                          // an axis row waits for two keys: 0 the negative, 1 the positive
  int modal_btn = 0;                          // 0 Cancel, 1 Exit Game
  int sec = OV_GRAPHICS, zone = ZONE_ROWS, item = 0, mapi = 0, bar = 1;   // bar: 0 Exit Game, 1 Close Menu
  float scroll = 0;
  float laid_h = 0;                           // the height at the last layout: a resize makes the focus follow again
  // Where the last frame put the rows area, the help panel and the focused line (window pixels), for the tests.
  float view_top = 0, view_bottom = 0, help_top = 0, focus_top = 0, focus_bottom = 0;
  bool focus_valid = false;
  double test_hold_t0 = -1;                   // the input test: when B (east) went down, -1 when it is up
  std::string notice;                         // a short confirmation shown in the footer
  double notice_until = 0;
  float width = 0, height = 0;                // of the last drawn frame
  std::vector<Hit> hits;

  // key repeat
  int hold_act = ACT_NONE; std::string hold_src; double hold_next = 0;
  double now = 0, t0 = 0;
  bool combo_down = false;                    // Back+Start was down at the last pad update

  // test script
  std::vector<ScriptStep> script; size_t script_next = 0;
  std::vector<PadStep> pad_script; size_t pad_next = 0;
  InputPad inject; bool inject_used = false;
  int shot_pending = 0, shot_n = 0;

  // shared with other threads (under `lock`)
  std::mutex lock;
  std::deque<Event> events;
  InputPad pad_real, pad_eff;                 // the active pad as read, and with the test script's input merged in
  InputPad pad_more[MAX_PADS - 1];            // the other connected pads, in port order after the active one
  int src_active = 0, src_more[MAX_PADS - 1] = {}, n_more = 0;
  PressLatch latch[MAX_PADS + 1];             // per source: a pad slot, or SRC_KEYS
  std::atomic<uint64_t> rumble[MAX_PADS] = {};     // per game port: (1 << 32) | high << 16 | low, 0 = nothing new
  InputMap map;
  std::vector<Request> requests;
  std::string note; int note_ms = 0;          // the game's line on the picture, and how long it stays
  double note_end = 0;                        // 0: not shown yet, its time starts with its first picture
  std::vector<std::pair<void (*)(void *), void *>> jobs;
  std::atomic<int> blocked{0}, open_mirror{0};   // read by other threads without the lock
  bool pending_release = false;
  InputPad prev_pad;
};

Core &core();
void core_reset();                            // a fresh state (the tests); keeps nothing

// ---- setup ----
void core_set_player_dir(const std::string &dir);   // else <PREFIX>_PLAYER_DIR, else ~/Library/Application Support/<title>
void core_load();                             // overlay_settings_load
void core_init(double now_ms);                // overlay_init: starts the script clock, reads the test variables
std::string settings_path();
bool settings_save();                         // atomic: a temporary file, then rename; only what differs from the defaults

// ---- the main thread posts, the render thread drains ----
void post_key(const char *name, bool down, int mods);
void post_mouse_button(float fx, float fy, bool down);
void post_wheel(float dy);
void post_pad(const InputPad &pad);           // the one pad (port 0); sets what the game reads at once
// All connected pads, the active one first; sources[i] is the adapter's slot of pads[i] (n may be 0). The game reads the
// first as port 0, the others as ports 1.., then the keyboard as the last port when the keys mode gives it one.
void post_pads(const InputPad *pads, const int *sources, int n);
void post_pad_press(int source, int pos);     // a pad button went down, or a trigger went past a third: for the latch
void post_release_all();                      // the window lost focus: no key stays held
bool key_would_be_used(const char *name, bool down, int mods);   // for overlay_sdl_event's return value
void drain(double now_ms);

// ---- the menu ----
void act(Act a);
std::vector<int> visible_sections();
std::vector<Item> items(int section);
int row_n(const OverlayRow *r);               // the number of choices now (a dynamic row can change it)
int row_value(const OverlayRow *r);
bool row_restart_tag(const OverlayRow *r);
bool row_is_action(const OverlayRow *r);
bool row_is_info(const OverlayRow *r);
// The choice order rule: the original or lowest (or off) on the left, rising to the right. NULL when the row keeps it,
// else why not. Checks "Off"/"Original" first, "Unlimited" last and numbers rising; words it cannot rank pass.
const char *row_order_problem(const OverlayRow *r);
void row_choose(const OverlayRow *r, int choice);   // keyed: store, environment, apply, save. Game-owned: set()
const OverlayControl *control_at(int i);
int pad_console();                            // the console of the game's pad
void menu_open();
void menu_close();
bool input_blocked();
bool cursor_shown();                          // the mouse pointer: over the menu only, hidden over the game
double core_now_ms();                         // a steady clock, for the adapters

// ---- the game's ports ----
int ports_count();                            // how many pads the game sees now
int port_source(int port);                    // the adapter's pad slot behind a port, SRC_KEYS for the keyboard, -1 none
bool rumble_take(int port, uint16_t *low, uint16_t *high);   // main thread: a new rumble the game asked for

// ---- test script ----
std::vector<ScriptStep> parse_script(const char *s);
std::vector<PadStep> parse_pad_script(const char *s);

// ---- the rest ----
bool pop_request(Request &r);
void run_game_jobs();
bool take_shot(std::string &path);            // a "shot" was asked for: the BMP path to write
bool write_bmp(const char *path, int w, int h, const uint8_t *pixels, bool rgba);   // 32-bit, top-down

// overlay_draw.cpp
void draw_menu(Draw &d, float width, float height);
bool note_shown(double now_ms, std::string &text);           // the game's line, while its time runs and the menu is closed
bool draw_note(Draw &d, float width, float height, double now_ms);   // false: nothing to draw

// Where the parts of the menu go for a window of W x H (pure: the tests check it for many sizes). The rows area ends where
// the help panel starts, so no row is ever drawn under the panel; the footer comes after the panel.
struct Layout {
  float px, py, pw, ph;                       // the panel
  float header_h, footer_h, sections_w, help_h;
  float rx, ry, rw, rh;                       // the rows area
  float hx, hy, hw, hh;                       // the help panel (directly under the rows)
  float fx, fy, fw, fh;                       // the footer
};
// help_lines: lines of text the help strip must hold (4 to 16; the strip grows, the rows area shrinks).
Layout menu_layout(float W, float H, int help_lines = 4);
// The scroll (rows-area pixels) that shows the line [top, bottom] with `pad` around it, changing `scroll` as little as
// possible; `total` is the height of all rows. Never below 0 nor past the end. A line taller than the view shows its top.
float scroll_to_show(float scroll, float top, float bottom, float pad, float view, float total);

// Text helpers of the layout (pure: the width of a text comes from `measure`, so the tests need no font).
using Measure = std::function<float(const std::string &)>;
// "Return, Keypad Enter": as many key names as fit in `width`, then " +N" for the rest. At least the first name is shown.
std::string key_names(const std::vector<std::string> &keys, float width, const Measure &measure);
// The keys of a control for the table: its names; an axis: "negative / positive", each half in half of the width.
std::string key_text(const InputMap &m, int ctl, float width, const Measure &measure);
// Lines of at most `width`: breaks at spaces; a word that is too long breaks after a '/', else at any character.
std::vector<std::string> wrap_text(const std::string &s, float width, const Measure &measure);
// The home folder written as "~" (`home` is the folder, no trailing slash).
std::string home_to_tilde(const std::string &s, const std::string &home);

}  // namespace ov

#endif
