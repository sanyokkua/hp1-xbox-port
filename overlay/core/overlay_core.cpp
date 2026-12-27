// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
#include "overlay_core.h"

#include <spawn.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <new>
#include <sstream>
#include <thread>

extern char **environ;

namespace fs = std::filesystem;

#ifndef OVERLAY_PORT_VERSION
#define OVERLAY_PORT_VERSION "dev"
#endif

namespace ov {
namespace {

Core &C() { return core(); }

const float kPressed = 0.5f;               // a pad button, or a stick pushed this far, counts as pressed
const float kHeld = 0.3f;                  // for "is anything still held" before the game gets its input back

// ---------- small helpers ----------
std::string trim(const std::string &s) {
  size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::map<std::string, std::string> read_ini(const std::string &path) {
  std::map<std::string, std::string> kv;
  std::ifstream f(path);
  for (std::string line; std::getline(f, line);) {
    line = trim(line);
    if (line.empty() || line[0] == ';' || line[0] == '#') continue;
    size_t eq = line.find('=');
    if (eq != std::string::npos) kv[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
  }
  return kv;
}

std::string env_name(const char *suffix) { return std::string(OVERLAY_PREFIX) + suffix; }

int game_index(const OverlayRow *r) {
  return (r >= C().rows && r < C().rows + C().nrows) ? (int)(r - C().rows) : -1;
}

bool row_visible(const OverlayRow *r) { return !r->visible || r->visible(); }

std::string value_text(const OverlayRow *r, int choice) {
  return r->values ? r->values[choice] : std::to_string(choice);
}

int find_choice(const OverlayRow *r, const std::string &text) {
  for (int i = 0; i < r->n; i++)
    if (value_text(r, i) == text) return i;
  return -1;
}

int console_of_pad(int pad) {
  return pad == OV_PAD_XBOX ? CONSOLE_XBOX : pad == OV_PAD_X360 ? CONSOLE_X360 : pad == OV_PAD_KEYBOARD ? CONSOLE_PC
       : pad == OV_PAD_PS1 ? CONSOLE_PS1 : CONSOLE_PS;
}

// ---------- the rows the core adds ----------
enum { B_TEST, B_KEYS, B_GAME, B_SAVES, B_LOGS, B_ABOUT, B_RESET, B_COUNT };

void request(int what, const std::string &arg) {
  std::lock_guard<std::mutex> g(C().lock);
  C().requests.push_back({what, arg});
}

void do_test() { act(ACT_TEST); }
void do_keys() {
  { std::lock_guard<std::mutex> g(C().lock); input_map_reset_keys(C().map); }
  settings_save();
}
// Opens a folder in Finder. The window opens behind a full-screen game, so the menu says so.
void open_folder(const std::string &dir) {
  request(OVERLAY_REQ_OPEN_FOLDER, dir);
  C().notice = "Opened in Finder. It is behind the game window.";
  C().notice_until = C().now + NOTICE_MS;
}
void do_open_game() { open_folder(C().game_dir); }
void do_open_saves() { open_folder(C().saves_dir); }
void do_open_logs() { open_folder(C().logs_dir); }

void set_value(const OverlayRow *r, int choice, bool save);

void do_reset() {
  Core &c = C();
  auto refresh = [&] {   // the game may set a default now (Resolution Scale: the display's best step); settings_save reads the rows under the lock
    std::lock_guard<std::mutex> g(c.lock);
    c.rows = overlay_game_rows(&c.nrows);
  };
  refresh();
  for (int i = 0; i < c.nrows; i++) {
    const OverlayRow &r = c.rows[i];
    if (r.n > 0 && (r.key || r.set)) set_value(&r, r.def, false);
  }
  refresh();             // a default that follows another row (Resolution Scale on Picture) follows its reset value
  for (int i = 0; i < c.nrows; i++) {
    const OverlayRow &r = c.rows[i];
    if (r.n > 0 && r.key && c.cur[i] != std::max(0, std::min(r.n - 1, r.def))) set_value(&r, r.def, false);
  }
  { std::lock_guard<std::mutex> g(c.lock); input_map_reset_keys(c.map); }
  settings_save();
}

int any_control_has_key(void) {
  for (int i = 0; i < C().ncontrols; i++)
    if (C().controls[i].default_key) return 1;
  return 0;
}

void build_builtin() {
  Core &c = C();
  if (!c.info) return;
  std::string *t = c.text;
  t[0] = c.info->title;
  t[1] = "v" + c.port_version + (c.installed.empty() ? "" : " \xC2\xB7 " + c.installed);
  // the three help columns share the About text, so none is too long to show: version, the port's own lines, licences
  t[2] = "Port version " + c.port_version + (c.installed.empty() ? "" : ", installed " + c.installed) +
         (c.installer_version.empty() ? "" : " by installer " + c.installer_version) + ". No game files are part of this port.";
  if (c.default_pause_used) t[2] += " The game keeps running while this menu is open.";
  t[3].clear();
  if (const char *const *about = overlay_game_about())
    for (; *about; about++) t[3] += (t[3].empty() ? "" : " ") + std::string(*about);
  if (t[3].empty()) t[3] = "A port made with the porting kit.";
  t[4] = "Uses SDL (zlib licence), Dear ImGui (MIT licence) and the Roboto font (Apache-2.0 licence).";
  t[5] = "A Finder window at " + c.game_dir + ".";
  t[6] = "A Finder window at " + c.saves_dir + ".";
  t[7] = "A Finder window at " + c.logs_dir + ".";

  OverlayRow z = {};
  c.builtin.assign(B_COUNT, z);
  auto fill = [&](int i, int section, const char *group, const char *label, const char *what, const char *see,
                  const char *risk, void (*action)(void), const char *action_label) {
    OverlayRow &r = c.builtin[i];
    r.section = section; r.group = group; r.label = label; r.what = what; r.see = see; r.risk = risk;
    r.action = action; r.action_label = action_label;
  };
  fill(B_TEST, OV_CONTROLS, nullptr, "Test controller and keys",
       "Shows on the picture what the game receives from your controller and keyboard.",
       "Buttons light up, the sticks move, and the table shows the game action.",
       "None. The game ignores input while the test runs. To end it hold B or Circle for one second, or press Esc.", do_test, "Start test");
  fill(B_KEYS, OV_CONTROLS, nullptr, "Keyboard keys",
       "Puts every keyboard key back to the port's default.", "The table above changes back.",
       "Your own key choices are lost.", do_keys, "Reset to default");
  c.builtin[B_KEYS].visible = any_control_has_key;
  fill(B_GAME, OV_OTHER, "Folders", "Game files", "Opens the folder with the game's files in Finder, behind the game window: Cmd+Tab shows it.",
       t[5].c_str(), "Do not move or rename files there.", do_open_game, "Open");
  fill(B_SAVES, OV_OTHER, nullptr, "Saves", "Opens your saves in Finder, behind the game window: Cmd+Tab shows it.", t[6].c_str(),
       "Copy saves before you change them by hand.", do_open_saves, "Open");
  fill(B_LOGS, OV_OTHER, nullptr, "Logs", "Opens the log files in Finder, behind the game window: Cmd+Tab shows it.", t[7].c_str(), "None.", do_open_logs, "Open");
  fill(B_ABOUT, OV_OTHER, "About", t[0].c_str(), t[2].c_str(), t[3].c_str(), t[4].c_str(), nullptr, t[1].c_str());
  fill(B_RESET, OV_OTHER, nullptr, "All settings", "Puts every setting in this menu back to its default.",
       "All sections change back.", "Key choices and tweaks are reset too.", do_reset, "Reset to default");
}

// ---------- settings ----------
void apply_row(const OverlayRow *r, int choice, bool at_start) {
  if (r->key) setenv(r->key, value_text(r, choice).c_str(), at_start ? 0 : 1);   // a variable set by hand wins at start
  if (r->apply) r->apply(choice, at_start ? 1 : 0);
}

void set_value(const OverlayRow *r, int choice, bool save) {
  int i = game_index(r);
  if (i < 0 || r->n <= 0) return;
  choice = std::max(0, std::min(r->n - 1, choice));
  if (r->key) {
    { std::lock_guard<std::mutex> g(C().lock); C().cur[i] = choice; C().keep[i] = choice; }   // settings_save reads them
    apply_row(r, choice, false);
  } else if (r->set) {
    r->set(choice);
  }
  if (save) settings_save();
  std::fprintf(stderr, "[overlay] %s = %s\n", r->label, r->choices ? r->choices[choice] : std::to_string(choice).c_str());   // setting audits read the logs
}

// ---------- the menu ----------
bool held_any_locked() {
  Core &c = C();
  if (!c.map.keys_down.empty()) return true;
  for (int p = 0; p < POS_COUNT; p++) {
    float limit = p < POS_BUTTONS ? kPressed : kHeld;
    if (std::fabs(c.pad_eff.v[p]) >= limit) return true;
  }
  return false;
}

void update_block() {
  Core &c = C();
  std::lock_guard<std::mutex> g(c.lock);
  if (!c.open && c.pending_release && !held_any_locked()) c.pending_release = false;
  c.blocked = (c.open || c.pending_release) ? 1 : 0;
}

void hold_stop(const std::string &src) {
  if (C().hold_act != ACT_NONE && (src.empty() || C().hold_src == src)) { C().hold_act = ACT_NONE; C().hold_src.clear(); }
}

// The held direction stays held, but repeats no more until it is released (a zone change must not run on into the
// new zone: a held Right that opens a section would go on to change its first setting).
void hold_latch() { if (C().hold_act != ACT_NONE) C().hold_next = 1e300; }

void hold_start(Act a, const std::string &src) {
  Core &c = C();
  if (c.hold_act == a && c.hold_src == src) return;
  c.hold_act = a;
  c.hold_src = src;
  c.hold_next = c.now + REPEAT_FIRST_MS;
  act(a);
}

void fix_focus() {
  Core &c = C();
  std::vector<int> v = visible_sections();
  if (std::find(v.begin(), v.end(), c.sec) == v.end()) { c.sec = v[0]; c.item = 0; c.mapi = 0; }
  int n = (int)items(c.sec).size();
  c.item = std::max(0, std::min(n - 1, c.item));
  c.mapi = std::max(0, std::min(std::max(0, c.ncontrols - 1), c.mapi));
}

void go_section(int d) {
  Core &c = C();
  std::vector<int> v = visible_sections();
  int at = (int)(std::find(v.begin(), v.end(), c.sec) - v.begin());
  c.sec = v[((at + d) % (int)v.size() + (int)v.size()) % (int)v.size()];
  c.item = 0; c.mapi = 0; c.scroll = 0; c.follow = true;
  c.hits.clear();                                           // the rows on screen are the old section's until the next draw
}

void move(int d) {
  Core &c = C();
  if (c.zone == ZONE_SECTIONS) return go_section(d);
  std::vector<Item> it = items(c.sec);
  if (c.zone == ZONE_BAR) return;                           // the bar is its own zone: Left/Right, or LB for the sections
  if (it[c.item].pad && c.mapi + d >= 0 && c.mapi + d < c.ncontrols) { c.mapi += d; return; }
  int n = c.item + d;
  if (n < 0 || n >= (int)it.size()) return;
  c.item = n;
  if (it[n].pad) c.mapi = d > 0 ? 0 : std::max(0, c.ncontrols - 1);
}

void change(int d) {
  Core &c = C();
  if (c.zone == ZONE_BAR) { c.bar = d < 0 ? 0 : 1; return; }
  if (c.zone == ZONE_SECTIONS) {                            // Right goes in; a held Right must not go on to change a value
    if (d > 0) { c.zone = ZONE_ROWS; c.item = 0; c.mapi = 0; hold_latch(); }
    return;
  }
  std::vector<Item> list = items(c.sec);
  if (c.item < 0 || c.item >= (int)list.size()) return;
  Item it = list[c.item];
  if (it.pad || row_n(it.row) <= 0) { if (d < 0) { c.zone = ZONE_SECTIONS; hold_latch(); } return; }   // nothing to change: Left leaves
  set_value(it.row, row_value(it.row) + d, true);
}

// A control without a default key takes none (a PC game reads the keyboard itself).
bool control_has_key(int i) { return i >= 0 && i < C().ncontrols && C().controls[i].default_key; }

void accept() {
  Core &c = C();
  if (c.zone == ZONE_SECTIONS) { c.zone = ZONE_ROWS; c.item = 0; c.mapi = 0; return; }
  if (c.zone == ZONE_BAR) {
    if (c.bar) menu_close(); else { c.modal = true; c.modal_btn = 0; }
    return;
  }
  std::vector<Item> list = items(c.sec);
  if (c.item < 0 || c.item >= (int)list.size()) return;
  Item it = list[c.item];
  if (it.pad) { if (control_has_key(c.mapi)) { c.wait_key = true; c.wait_half = 0; } return; }
  const OverlayRow *r = it.row;
  if (r->action) r->action();
  else if (row_n(r) > 0) set_value(r, (row_value(r) + 1) % row_n(r), true);
}

void modal_act(Act a) {
  Core &c = C();
  if (a == ACT_LEFT) c.modal_btn = 0;
  else if (a == ACT_RIGHT) c.modal_btn = 1;
  else if (a == ACT_BACK) c.modal = false;
  else if (a == ACT_ACCEPT) {
    c.modal = false;
    if (c.modal_btn == 1) { settings_save(); request(OVERLAY_REQ_QUIT, ""); }
  }
}

// ---------- input from the events ----------
bool is_open_key(const char *name, int mods) {
  return !std::strcmp(name, "F1") || (!std::strcmp(name, ",") && (mods & MOD_GUI));
}

Act key_act(const std::string &k, int mods) {
  if (k == "Up" || k == "W") return ACT_UP;
  if (k == "Down" || k == "S") return ACT_DOWN;
  if (k == "Left" || k == "A") return ACT_LEFT;
  if (k == "Right" || k == "D") return ACT_RIGHT;
  if (k == "Return" || k == "Keypad Enter" || k == "Space") return ACT_ACCEPT;
  if (k == "Q" || k == "PageUp") return ACT_PREV;
  if (k == "E" || k == "PageDown") return ACT_NEXT;
  if (k == "Tab") return (mods & MOD_SHIFT) ? ACT_PREV : ACT_NEXT;
  if (k == "Escape" || k == "Backspace") return ACT_BACK;
  return ACT_NONE;
}

bool is_dir(Act a) { return a == ACT_UP || a == ACT_DOWN || a == ACT_LEFT || a == ACT_RIGHT; }

void ui_key(const Event &e) {
  Core &c = C();
  std::string name = e.name;
  if (!e.down) { hold_stop("key:" + name); return; }
  if (is_open_key(e.name, e.mods)) { if (c.open) menu_close(); else menu_open(); return; }
  if (!c.open) return;
  if (c.wait_key) {
    if (name == "Escape" || c.ncontrols <= 0) { c.wait_key = false; return; }
    int ctl = c.controls[c.mapi].console_control;
    bool axis = control_is_axis(c.map.console, ctl);
    {
      std::lock_guard<std::mutex> g(c.lock);
      if (axis) input_map_bind_axis(c.map, ctl, c.wait_half == 1, e.name);
      else input_map_bind(c.map, ctl, e.name);
    }
    if (axis && c.wait_half == 0) { c.wait_half = 1; return; }   // the negative key is in; now the positive one
    c.wait_key = false;
    settings_save();
    return;
  }
  Act a = key_act(name, e.mods);
  if (c.test) { if (name == "Escape") act(ACT_BACK); return; }
  if (a == ACT_NONE) return;
  if (is_dir(a) && !c.modal) hold_start(a, "key:" + name);
  else act(a);
}

void ui_mouse(const Event &e) {
  Core &c = C();
  if (!c.open || c.width <= 0) return;
  if (e.kind == Event::WHEEL) { c.scroll -= e.wheel * 60.0f * c.height / 720.0f; return; }
  if (!e.down) return;
  if (c.test) { c.test = false; return; }
  float px = e.x * c.width, py = e.y * c.height;
  for (size_t i = c.hits.size(); i-- > 0;) {
    const Hit h = c.hits[i];
    if (px < h.x || px >= h.x + h.w || py < h.y || py >= h.y + h.h) continue;
    if (c.modal && h.kind != HIT_MODAL) return;
    switch (h.kind) {
      case HIT_SECTION: c.sec = h.a; c.zone = ZONE_ROWS; c.item = 0; c.mapi = 0; c.scroll = 0; c.wait_key = false; c.hits.clear(); break;   // the layout is stale until the next draw
      case HIT_ROW: c.zone = ZONE_ROWS; c.item = h.a; c.wait_key = false; accept(); break;
      case HIT_ARROW: c.zone = ZONE_ROWS; c.item = h.a; c.wait_key = false; change(h.b ? 1 : -1); break;
      case HIT_MAP: c.zone = ZONE_ROWS; c.item = h.b; c.mapi = h.a; c.wait_key = control_has_key(h.a); c.wait_half = 0; break;
      case HIT_BAR: c.zone = ZONE_BAR; c.bar = h.a; accept(); break;
      case HIT_MODAL: c.modal_btn = h.a; modal_act(ACT_ACCEPT); break;
      default: break;
    }
    c.follow = h.kind != HIT_SECTION;
    return;
  }
}

void ui_pad(const InputPad &p) {
  Core &c = C();
  InputPad &q = c.prev_pad;
  auto pressed = [&](int pos) { return p.v[pos] >= kPressed && q.v[pos] < kPressed; };
  bool both = p.v[POS_BACK] >= kPressed && p.v[POS_START] >= kPressed;
  if (both && !c.combo_down) { if (c.open) menu_close(); else menu_open(); }
  c.combo_down = both;

  // The input test: holding B (east) for a second ends it. A short press only lights the button, so it stays testable.
  if (c.open && c.test && !both && p.v[POS_EAST] >= kPressed) {
    if (c.test_hold_t0 < 0) c.test_hold_t0 = c.now;
    else if (c.now - c.test_hold_t0 >= TEST_EXIT_HOLD_MS) { c.test = false; c.test_hold_t0 = -1; }
  } else {
    c.test_hold_t0 = -1;
  }

  Act dir = ACT_NONE;                                        // the direction held now, by D-pad or left stick
  bool nav = c.open && !c.test && !c.wait_key && !both;
  if (nav) {
    if (p.v[POS_DPAD_UP] >= kPressed || p.v[POS_LY] < -kPressed) dir = ACT_UP;
    else if (p.v[POS_DPAD_DOWN] >= kPressed || p.v[POS_LY] > kPressed) dir = ACT_DOWN;
    else if (p.v[POS_DPAD_LEFT] >= kPressed || p.v[POS_LX] < -kPressed) dir = ACT_LEFT;
    else if (p.v[POS_DPAD_RIGHT] >= kPressed || p.v[POS_LX] > kPressed) dir = ACT_RIGHT;
  }
  if (dir == ACT_NONE) hold_stop("pad");
  else if (c.hold_src != "pad" || c.hold_act != dir) {
    if (c.modal) { hold_stop(""); act(dir); } else hold_start(dir, "pad");
  }

  if (c.open && !both) {
    if (c.wait_key) { if (pressed(POS_EAST)) c.wait_key = false; }
    else if (!c.test) {
      if (pressed(POS_SOUTH)) act(ACT_ACCEPT);
      if (pressed(POS_EAST)) act(ACT_BACK);
      if (pressed(POS_L1)) act(ACT_PREV);
      if (pressed(POS_R1)) act(ACT_NEXT);
    }
  }
  q = p;
}

// ---------- what the game sees ----------
// The active pad with the test script's input on top. Both threads change one of its two parts, so this runs under the lock
// and every change calls it: the game never reads a pad that is older than the last change.
void merge_locked() {
  Core &c = C();
  InputPad p = c.pad_real;
  if (c.inject_used) {
    for (int i = 0; i < POS_COUNT; i++)
      if (std::fabs(c.inject.v[i]) > std::fabs(p.v[i])) p.v[i] = c.inject.v[i];
    if (!p.connected) { p.connected = true; std::strncpy(p.name, c.inject.name, sizeof p.name - 1); }
  }
  c.pad_eff = p;
}

bool keys_active_locked() {
  Core &c = C();
  return c.map.keys_mode == KEYS_ALWAYS || c.map.keys_mode == KEYS_WITH_PAD || (c.map.keys_mode == KEYS_NO_PAD && !c.pad_eff.connected);
}
bool keys_on_pad_locked() { return C().map.keys_mode == KEYS_WITH_PAD && C().pad_eff.connected; }   // the first pad's port has the keys, too

// The pads in port order, then the keyboard when the mode gives it a port. pad == nullptr: the keyboard.
struct Port { int src; const InputPad *pad; };
int build_ports_locked(Port *ports) {
  Core &c = C();
  int n = 0;
  if (c.pad_eff.connected) ports[n++] = {c.src_active, &c.pad_eff};
  for (int i = 0; i < c.n_more; i++)
    if (c.pad_more[i].connected) ports[n++] = {c.src_more[i], &c.pad_more[i]};
  if (keys_active_locked() && !keys_on_pad_locked()) ports[n++] = {SRC_KEYS, nullptr};
  return n;
}

// ---------- the test script ----------
double run_time_s() { return (C().now - C().t0) / 1000.0; }

void script_tick() {
  Core &c = C();
  double t = run_time_s();
  while (c.script_next < c.script.size() && c.script[c.script_next].t <= t) act(c.script[c.script_next++].act);
  while (c.pad_next < c.pad_script.size() && c.pad_script[c.pad_next].t <= t) {
    const PadStep &s = c.pad_script[c.pad_next++];
    std::lock_guard<std::mutex> g(c.lock);
    c.inject.v[s.pos] = s.value;
    c.inject.connected = true;
    std::strncpy(c.inject.name, "script", sizeof c.inject.name - 1);
    c.inject_used = true;
    merge_locked();
  }
}

}  // namespace

// ---------- the one instance ----------
Core &core() {
  static Core c;
  return c;
}

void core_reset() {
  Core &c = core();
  c.~Core();
  new (&c) Core();
}

double core_now_ms() {
  using namespace std::chrono;
  return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

// ---------- setup ----------
void core_set_player_dir(const std::string &dir) { core().player_dir = dir; }

std::string settings_path() { return core().player_dir + "/player/settings.ini"; }

void core_load() {
  Core &c = core();
  c.info = overlay_game_info();
  c.rows = overlay_game_rows(&c.nrows);
  c.controls = overlay_game_controls(&c.ncontrols);
  { std::lock_guard<std::mutex> g(c.lock); input_map_init(c.map, console_of_pad(c.info->pad)); c.map.stick_as_dpad = c.info->stick_as_dpad != 0; }
  for (int i = 0; i < c.ncontrols; i++)
    input_map_set_default(c.map, c.controls[i].console_control, c.controls[i].default_key, c.controls[i].default_key_neg);

  if (c.player_dir.empty()) {
    const char *dir = getenv(env_name("_PLAYER_DIR").c_str());
    const char *home = getenv("HOME");
    c.player_dir = dir ? dir : std::string(home ? home : ".") + "/Library/Application Support/" + c.info->title;
  }
  std::map<std::string, std::string> paths = read_ini(c.player_dir + "/paths.ini");
  auto path = [&](const char *k, const char *fallback) {
    return paths.count(k) && !paths[k].empty() ? paths[k] : c.player_dir + "/" + fallback;
  };
  c.game_dir = path("game", "game");
  c.saves_dir = path("saves", "saves");
  c.logs_dir = path("logs", "logs");
  if (c.info->paths) {                          // the port's own folders (its game-dir variable) beat paths.ini
    OverlayPaths p = {nullptr, nullptr, nullptr};
    c.info->paths(&p);
    if (p.game && *p.game) c.game_dir = p.game;
    if (p.saves && *p.saves) c.saves_dir = p.saves;
    if (p.logs && *p.logs) c.logs_dir = p.logs;
  }
  c.port_version = paths.count("port_version") ? paths["port_version"] : OVERLAY_PORT_VERSION;
  c.installer_version = paths.count("installer_version") ? paths["installer_version"] : "";
  c.installed = paths.count("installed") ? paths["installed"] : "";

  std::map<std::string, std::string> kv = read_ini(settings_path());
  c.cur.assign(c.nrows, 0);
  c.start.assign(c.nrows, -1);
  c.keep.assign(c.nrows, -1);
  std::vector<bool> by_hand(c.nrows, false);
  for (int i = 0; i < c.nrows; i++) {
    const OverlayRow &r = c.rows[i];
    if (!r.key || r.n <= 0) continue;
    int choice = std::max(0, std::min(r.n - 1, r.def));
    if (kv.count(r.key) && find_choice(&r, kv[r.key]) >= 0) choice = c.keep[i] = find_choice(&r, kv[r.key]);
    const char *env = getenv(r.key);                       // a variable set by hand wins for this run
    if (env && find_choice(&r, env) >= 0) { choice = find_choice(&r, env); by_hand[i] = true; }
    c.cur[i] = c.start[i] = choice;
    apply_row(&r, choice, true);
  }
  // A default may follow another row (Resolution Scale: the best step for the Picture shape), and that row's value is
  // known only now: ask the game again, and a row that takes its default (none stored, none set by hand) takes the
  // new one.
  c.rows = overlay_game_rows(&c.nrows);
  for (int i = 0; i < c.nrows; i++) {
    const OverlayRow &r = c.rows[i];
    if (!r.key || r.n <= 0 || c.keep[i] >= 0 || by_hand[i]) continue;
    int d = std::max(0, std::min(r.n - 1, r.def));
    if (d == c.cur[i]) continue;
    c.cur[i] = c.start[i] = d;
    setenv(r.key, value_text(&r, d).c_str(), 1);           // the first pass set the old default's value
    if (r.apply) r.apply(d, 1);
  }
  for (int i = 0; i < (int)c.map.key.size(); i++) {
    std::string k = "key." + control_key_name(c.map.console, i);
    const std::string *keys = kv.count(k) ? &kv[k] : nullptr, *neg = kv.count(k + ".negative") ? &kv[k + ".negative"] : nullptr;
    input_map_set_keys(c.map, i, keys, neg);
  }
  c.loaded = true;
  build_builtin();
}

void core_init(double now_ms) {
  Core &c = core();
  c.now = c.t0 = now_ms;
  c.script = parse_script(getenv(env_name("_OVERLAY_SCRIPT").c_str()));
  c.pad_script = parse_pad_script(getenv(env_name("_OVERLAY_PAD").c_str()));
  c.script_next = c.pad_next = 0;
  for (int i = 0; i < c.nrows; i++)
    if (!c.rows[i].key && c.rows[i].get) c.start[i] = c.rows[i].get();
}

bool settings_save() {
  Core &c = core();
  if (!c.loaded) return false;
  static std::atomic<unsigned> seq{0};
  std::string dir = c.player_dir + "/player", path = settings_path();
  std::string tmp = path + "." + std::to_string((long)getpid()) + "." + std::to_string(seq++) + ".tmp";   // unique per call
  std::error_code ec;
  fs::create_directories(dir, ec);
  std::lock_guard<std::mutex> g(c.lock);                    // c.cur, the map and c.unsaved are used under the lock
  errno = 0;
  bool ok = [&] {
    // the defaults as the next start will see them: one may follow another row changed since (Resolution Scale on
    // Picture), and a choice equal to the old default but not to the new one must be kept
    c.rows = overlay_game_rows(&c.nrows);
    std::ofstream f(tmp, std::ios::trunc);
    if (!f) return false;
    f << "; " << c.info->title << "\n";
    // Only what the player chose (from the file or the menu) and what differs from the default: an untouched row
    // follows its default, also one the game sets at each start (Resolution Scale: the display's best step), and a
    // later default change reaches every player who never chose. A variable set by hand is not stored.
    for (int i = 0; i < c.nrows; i++) {
      const OverlayRow &r = c.rows[i];
      if (r.key && r.n > 0 && c.keep[i] >= 0 && c.keep[i] != std::max(0, std::min(r.n - 1, r.def)))
        f << r.key << "=" << value_text(&r, c.keep[i]) << "\n";
    }
    for (size_t i = 0; i < c.map.key.size(); i++) {      // keys: a control whose list differs (an empty list too)
      std::string name = "key." + control_key_name(c.map.console, (int)i);
      if (c.map.key[i] != c.map.default_key[i]) f << name << "=" << input_map_keys_text(c.map.key[i]) << "\n";
      if (c.map.key_neg[i] != c.map.default_key_neg[i]) f << name << ".negative=" << input_map_keys_text(c.map.key_neg[i]) << "\n";
    }
    f.close();                                              // flushes; a full disk shows here
    if (!f) return false;
    fs::rename(tmp, path, ec);                              // under the lock too: two saves land in the order made
    if (ec) errno = ec.value();
    return !ec;
  }();
  if (!ok) {
    if (!c.unsaved)                                         // once per run of failures
      std::fprintf(stderr, "[overlay] cannot save %s: %s; the next change and the quit try again\n", path.c_str(),
                   std::strerror(errno));
    fs::remove(tmp, ec);
  }
  c.unsaved = !ok;
  return ok;
}

// ---------- queues ----------
static void post_event(const Event &e) {
  Core &c = core();
  std::lock_guard<std::mutex> g(c.lock);
  if (e.kind != Event::KEY && c.events.size() >= EVENT_QUEUE_MAX) return;   // a key-up must never be lost
  c.events.push_back(e);
}

void post_key(const char *name, bool down, int mods) {
  Event e;
  e.kind = Event::KEY;
  std::strncpy(e.name, name, sizeof e.name - 1);
  e.down = down;
  e.mods = mods;
  {
    Core &c = core();
    std::lock_guard<std::mutex> g(c.lock);
    input_map_key_event(c.map, name, down);
    if (down && c.map.latch && !c.blocked && keys_active_locked())      // a tap shorter than a read is still seen
      for (int i = 0; i < (int)c.map.key.size(); i++)
        if (!control_is_axis(c.map.console, i) &&
            std::find(c.map.key[i].begin(), c.map.key[i].end(), name) != c.map.key[i].end())
          latch_set(c.latch[SRC_KEYS], i);
  }
  post_event(e);
}

void post_mouse_button(float fx, float fy, bool down) {
  Event e;
  e.kind = Event::MOUSE_BUTTON;
  e.x = fx; e.y = fy; e.down = down;
  post_event(e);
}

void post_wheel(float dy) {
  Event e;
  e.kind = Event::WHEEL;
  e.wheel = dy;
  post_event(e);
}

void post_pads(const InputPad *pads, const int *sources, int n) {
  Core &c = core();
  std::lock_guard<std::mutex> g(c.lock);
  c.pad_real = n > 0 ? pads[0] : InputPad();
  c.src_active = n > 0 ? sources[0] : 0;
  c.n_more = std::max(0, std::min(n - 1, (int)MAX_PADS - 1));
  for (int i = 0; i < c.n_more; i++) { c.pad_more[i] = pads[i + 1]; c.src_more[i] = sources[i + 1]; }
  merge_locked();
}

void post_pad(const InputPad &pad) {
  int source = 0;
  post_pads(&pad, &source, 1);
}

void post_pad_press(int source, int pos) {
  Core &c = core();
  std::lock_guard<std::mutex> g(c.lock);
  if (!c.map.latch || c.blocked || source < 0 || source >= MAX_PADS) return;
  int control = control_for_pos(c.map.console, pos);
  if (control >= 0 && !control_is_axis(c.map.console, control)) latch_set(c.latch[source], control);
}

void post_release_all() {
  std::lock_guard<std::mutex> g(core().lock);
  core().map.keys_down.clear();
}

bool key_would_be_used(const char *name, bool down, int mods) {
  return down && (is_open_key(name, mods) || core().open_mirror.load());
}

void drain(double now_ms) {
  Core &c = core();
  if (now_ms - c.now > 5000 && !c.script.empty()) c.t0 += now_ms - c.now;  // a test run that was stopped meanwhile: its script stood too
  c.now = now_ms;
  std::deque<Event> evs;
  {
    std::lock_guard<std::mutex> g(c.lock);
    evs.swap(c.events);
  }
  for (const Event &e : evs) {
    if (e.kind == Event::KEY) ui_key(e);
    else ui_mouse(e);
  }
  script_tick();
  InputPad eff;
  { std::lock_guard<std::mutex> g(c.lock); merge_locked(); eff = c.pad_eff; }
  ui_pad(eff);
  if (c.hold_act != ACT_NONE && c.now >= c.hold_next) {
    c.hold_next = std::max(c.hold_next + REPEAT_NEXT_MS, c.now - REPEAT_NEXT_MS + 1.0);
    act((Act)c.hold_act);
  }
  update_block();
}

// ---------- the menu ----------
std::vector<int> visible_sections() {
  std::vector<int> v;
  for (int s = 0; s < OV_SECTION_COUNT; s++)
    if (!items(s).empty()) v.push_back(s);
  if (v.empty()) v.push_back(OV_OTHER);
  return v;
}

std::vector<Item> items(int section) {
  Core &c = core();
  std::vector<Item> v;
  if (!c.loaded) return v;
  auto game = [&]() {
    for (int i = 0; i < c.nrows; i++)
      if (c.rows[i].section == section && row_visible(&c.rows[i])) v.push_back({&c.rows[i], false});
  };
  auto builtin = [&](int i) { if (i < (int)c.builtin.size() && row_visible(&c.builtin[i])) v.push_back({&c.builtin[i], false}); };
  if (section == OV_CONTROLS) {
    v.push_back({nullptr, true});
    builtin(B_TEST);
    game();
    builtin(B_KEYS);
  } else {
    game();
    if (section == OV_OTHER) for (int i = B_GAME; i <= B_RESET; i++) builtin(i);
  }
  return v;
}

int row_n(const OverlayRow *r) { return r->choices ? std::max(0, r->n) : 0; }

int row_value(const OverlayRow *r) {
  int i = game_index(r), n = row_n(r);
  if (i < 0 || n <= 0) return 0;
  int v = r->key ? core().cur[i] : r->get ? r->get() : 0;
  return std::max(0, std::min(n - 1, v));
}

bool row_restart_tag(const OverlayRow *r) {
  int i = game_index(r);
  return i >= 0 && r->restart && core().start[i] >= 0 && row_value(r) != core().start[i];
}

bool row_is_action(const OverlayRow *r) { return r->action != nullptr; }
bool row_is_info(const OverlayRow *r) { return !r->action && row_n(r) <= 0; }

static bool choice_is(const char *c, const char *word) {   // the choice is the word, or starts with it and a space
  size_t n = strlen(word);
  return strncasecmp(c, word, n) == 0 && (c[n] == 0 || c[n] == ' ');
}

static bool choice_number(const char *c, double *out) {    // "2x", "1.5x", "60", "50%"; not "16:9"
  char *end = nullptr;
  double v = strtod(c, &end);
  if (end == c || *end == ':') return false;
  *out = v;
  return true;
}

const char *row_order_problem(const OverlayRow *r) {
  int n = row_n(r);
  bool have_last = false; double last = 0;
  for (int i = 0; i < n; i++) {
    const char *c = r->choices[i];
    if (i > 0 && (choice_is(c, "Off") || choice_is(c, "Original") || choice_is(c, "None")))
      return "Off, None or Original must be the first (leftmost) choice";
    if (i < n - 1 && (choice_is(c, "Unlimited") || choice_is(c, "Max")))
      return "Unlimited or Max must be the last (rightmost) choice";
    double v;
    if (choice_number(c, &v)) {
      if (have_last && v <= last) return "numbers must rise from left to right";
      have_last = true; last = v;
    }
  }
  return nullptr;
}
void row_choose(const OverlayRow *r, int choice) { set_value(r, choice, true); }
const OverlayControl *control_at(int i) { return i >= 0 && i < core().ncontrols ? &core().controls[i] : nullptr; }
int pad_console() { return core().map.console; }

bool cursor_shown() { return core().open_mirror.load() != 0; }

void menu_open() {
  Core &c = core();
  if (c.open) return;
  c.open = true;
  c.open_mirror = 1;
  c.modal = c.test = c.wait_key = false; c.test_hold_t0 = -1;
  c.zone = ZONE_SECTIONS; c.item = 0; c.mapi = 0; c.follow = true;   // the sections column first; the section it was on
  overlay_host_pause(1);
  build_builtin();                                         // About says whether the game can pause
  fix_focus();
  update_block();
}

void menu_close() {
  Core &c = core();
  if (!c.open) return;
  c.open = c.test = c.modal = c.wait_key = false;
  c.open_mirror = 0;
  hold_stop("");
  { std::lock_guard<std::mutex> g(c.lock); c.pending_release = true; }
  overlay_host_pause(0);
  update_block();
}

bool input_blocked() { return core().blocked.load() != 0; }

void act(Act a) {
  Core &c = core();
  switch (a) {
    case ACT_SHOT: c.shot_pending++; return;
    case ACT_OPEN: menu_open(); return;
    case ACT_CLOSE: menu_close(); return;
    case ACT_TEST:
      menu_open();
      c.sec = OV_CONTROLS; c.item = 0; c.mapi = 0; c.scroll = 0; c.follow = true;   // the picture and the status lines are at the top
      c.zone = ZONE_ROWS; c.wait_key = false; c.modal = false; c.test = true; c.test_hold_t0 = -1;
      return;
    default: break;
  }
  if (!c.open || a == ACT_NONE) return;
  c.follow = true;
  if (c.modal) return modal_act(a);
  if (c.test) { if (a == ACT_BACK) c.test = false; return; }
  if (c.wait_key) { if (a == ACT_BACK) c.wait_key = false; return; }
  fix_focus();
  switch (a) {
    // The three zones (sections, a section's rows, the Exit Game / Close Menu bar): LB jumps to the sections, RB to the
    // bar on Close Menu, Back goes one zone up (rows and bar to the sections, the sections close the menu).
    // A zone change latches a held direction, so it does not repeat on into the new zone.
    case ACT_PREV: if (c.zone != ZONE_SECTIONS) { c.zone = ZONE_SECTIONS; hold_latch(); } break;
    case ACT_NEXT: if (c.zone != ZONE_BAR) hold_latch(); c.zone = ZONE_BAR; c.bar = 1; break;
    case ACT_BACK: if (c.zone == ZONE_SECTIONS) menu_close(); else { c.zone = ZONE_SECTIONS; hold_latch(); } break;
    case ACT_UP: move(-1); break;
    case ACT_DOWN: move(1); break;
    case ACT_LEFT: change(-1); break;
    case ACT_RIGHT: change(1); break;
    case ACT_ACCEPT: accept(); break;
    default: break;
  }
}

// ---------- test script parsers ----------
static std::vector<std::pair<double, std::string>> split_steps(const char *s) {
  std::vector<std::pair<double, std::string>> out;
  if (!s) return out;
  std::stringstream ss(s);
  for (std::string part; std::getline(ss, part, ',');) {
    part = trim(part);
    size_t colon = part.find(':');
    if (colon == std::string::npos) continue;
    std::string num = trim(part.substr(0, colon));
    char *end = nullptr;
    double t = std::strtod(num.c_str(), &end);
    if (num.empty() || *end) continue;
    out.push_back({t, trim(part.substr(colon + 1))});
  }
  return out;
}

std::vector<ScriptStep> parse_script(const char *s) {
  static const std::map<std::string, Act> names = {
    {"open", ACT_OPEN}, {"close", ACT_CLOSE}, {"up", ACT_UP}, {"down", ACT_DOWN}, {"left", ACT_LEFT},
    {"right", ACT_RIGHT}, {"accept", ACT_ACCEPT}, {"back", ACT_BACK}, {"prev", ACT_PREV}, {"next", ACT_NEXT},
    {"test", ACT_TEST}, {"shot", ACT_SHOT}};
  std::vector<ScriptStep> v;
  for (auto &p : split_steps(s)) {
    auto it = names.find(p.second);
    if (it != names.end()) v.push_back({p.first, it->second});
  }
  std::stable_sort(v.begin(), v.end(), [](const ScriptStep &a, const ScriptStep &b) { return a.t < b.t; });
  return v;
}

std::vector<PadStep> parse_pad_script(const char *s) {
  static const std::map<std::string, int> names = {
    {"south", POS_SOUTH}, {"east", POS_EAST}, {"west", POS_WEST}, {"north", POS_NORTH}, {"l1", POS_L1}, {"r1", POS_R1},
    {"back", POS_BACK}, {"start", POS_START}, {"guide", POS_GUIDE}, {"lstick", POS_LSTICK}, {"rstick", POS_RSTICK},
    {"up", POS_DPAD_UP}, {"down", POS_DPAD_DOWN}, {"left", POS_DPAD_LEFT}, {"right", POS_DPAD_RIGHT},
    {"dpad_up", POS_DPAD_UP}, {"dpad_down", POS_DPAD_DOWN}, {"dpad_left", POS_DPAD_LEFT}, {"dpad_right", POS_DPAD_RIGHT},
    {"lt", POS_LT}, {"rt", POS_RT}, {"lx", POS_LX}, {"ly", POS_LY}, {"rx", POS_RX}, {"ry", POS_RY}};
  std::vector<PadStep> v;
  for (auto &p : split_steps(s)) {
    size_t eq = p.second.find('=');
    if (eq == std::string::npos) continue;
    auto it = names.find(trim(p.second.substr(0, eq)));
    if (it == names.end()) continue;
    std::string num = trim(p.second.substr(eq + 1));
    char *end = nullptr;
    float value = std::strtof(num.c_str(), &end);
    if (num.empty() || *end) continue;
    v.push_back({p.first, it->second, value});
  }
  std::stable_sort(v.begin(), v.end(), [](const PadStep &a, const PadStep &b) { return a.t < b.t; });
  return v;
}

// ---------- the rest ----------
bool pop_request(Request &r) {
  std::lock_guard<std::mutex> g(core().lock);
  if (core().requests.empty()) return false;
  r = core().requests.front();
  core().requests.erase(core().requests.begin());
  return true;
}

void run_game_jobs() {
  std::vector<std::pair<void (*)(void *), void *>> jobs;
  { std::lock_guard<std::mutex> g(core().lock); jobs.swap(core().jobs); }
  for (auto &j : jobs) j.first(j.second);
}

bool note_shown(double now_ms, std::string &text) {
  Core &c = core();
  std::lock_guard<std::mutex> g(c.lock);
  if (c.note.empty() || c.open) return false;
  if (c.note_end == 0) c.note_end = now_ms + c.note_ms;
  if (now_ms >= c.note_end) { c.note.clear(); return false; }
  text = c.note;
  return true;
}

bool take_shot(std::string &path) {
  Core &c = core();
  if (c.shot_pending <= 0) return false;
  const char *prefix = getenv(env_name("_OVERLAY_SHOT").c_str());
  c.shot_pending--;
  if (!prefix) return false;
  path = std::string(prefix) + std::to_string(c.shot_n++) + ".bmp";
  return true;
}

bool write_bmp(const char *path, int w, int h, const uint8_t *px, bool rgba) {
  FILE *f = std::fopen(path, "wb");
  if (!f) return false;
  uint32_t size = 54 + (uint32_t)w * h * 4, off = 54, hdr = 40, img = (uint32_t)w * h * 4;
  int32_t iw = w, ih = -h;                                 // a negative height: rows run top to bottom
  uint16_t planes = 1, bpp = 32;
  uint8_t head[54] = {'B', 'M'};
  std::memcpy(head + 2, &size, 4);
  std::memcpy(head + 10, &off, 4); std::memcpy(head + 14, &hdr, 4);
  std::memcpy(head + 18, &iw, 4); std::memcpy(head + 22, &ih, 4);
  std::memcpy(head + 26, &planes, 2); std::memcpy(head + 28, &bpp, 2); std::memcpy(head + 34, &img, 4);
  std::fwrite(head, 1, 54, f);
  std::vector<uint8_t> row((size_t)w * 4);
  for (int y = 0; y < h; y++) {
    const uint8_t *s = px + (size_t)y * w * 4;
    for (int x = 0; x < w; x++) {                          // the file wants B G R A
      row[x * 4 + 0] = rgba ? s[x * 4 + 2] : s[x * 4 + 0];
      row[x * 4 + 1] = s[x * 4 + 1];
      row[x * 4 + 2] = rgba ? s[x * 4 + 0] : s[x * 4 + 2];
      row[x * 4 + 3] = 255;
    }
    std::fwrite(row.data(), 1, row.size(), f);
  }
  return std::fclose(f) == 0;
}

}  // namespace ov

// ---------- overlay.h: the parts that need no SDL ----------
using namespace ov;

extern "C" {

void overlay_settings_load(void) { core_load(); }
int overlay_input_blocked(void) { return input_blocked() ? 1 : 0; }

void overlay_note(const char *text, int milliseconds) {
  std::lock_guard<std::mutex> g(core().lock);
  core().note = text ? text : "", core().note_ms = milliseconds, core().note_end = 0;
}

void overlay_post_game_job(void (*fn)(void *), void *arg) {
  std::lock_guard<std::mutex> g(core().lock);
  core().jobs.push_back({fn, arg});
}
void overlay_drain_game_jobs(void) { run_game_jobs(); }
void overlay_request(int what, const char *arg) { request(what, arg ? arg : ""); }

__attribute__((weak)) void overlay_host_pause(int) { core().default_pause_used = true; }

__attribute__((weak)) void overlay_host_open_folder(const char *path) {
  const char *argv[] = {"open", path, nullptr};
  pid_t pid;
  if (posix_spawnp(&pid, "open", nullptr, nullptr, const_cast<char *const *>(argv), environ) != 0) { std::perror("open"); return; }
  std::thread([pid] { int status; waitpid(pid, &status, 0); }).detach();   // reap it: no zombie
}

__attribute__((weak)) int overlay_host_display_pixels(int *, int *) { return 0; }   // unknown display
__attribute__((weak)) void overlay_host_cursor(int) {}                          // SDL_ShowCursor alone

}  // extern "C"

ov::InputMap *overlay_input_map(void) { return &core().map; }

void overlay_set_dead_zone(float zone) {
  std::lock_guard<std::mutex> g(core().lock);
  core().map.dead_zone = zone;
}

void overlay_set_trigger_zone(float zone) {
  std::lock_guard<std::mutex> g(core().lock);
  core().map.trigger_zone = zone;
}

void overlay_set_stick_range(int on) {
  std::lock_guard<std::mutex> g(core().lock);
  core().map.stick_range = on != 0;
}

int overlay_input_read(ov::ConsoleValue *out) {
  Core &c = core();
  std::lock_guard<std::mutex> g(c.lock);
  int n = (int)c.map.key.size();
  if (c.blocked) {                                         // the menu has the input: a neutral pad
    for (int i = 0; i < n; i++) {
      out[i] = ConsoleValue();
      if (control_is_axis(c.map.console, i)) out[i].value = 128;
    }
    return n;
  }
  input_map_read(c.map, c.pad_eff, out);
  return n;
}

void overlay_set_keys_mode(int mode) {
  std::lock_guard<std::mutex> g(core().lock);
  core().map.keys_mode = std::max((int)KEYS_OFF, std::min((int)KEYS_WITH_PAD, mode));
}

void overlay_set_latch(int enabled, int min_reads) {
  std::lock_guard<std::mutex> g(core().lock);
  core().map.latch = enabled != 0;
  core().map.min_reads = std::max(1, std::min(5, min_reads));
}

namespace {
void neutral(Core &c, ConsoleValue *out) {
  for (int i = 0; i < (int)c.map.key.size(); i++) {
    out[i] = ConsoleValue();
    if (control_is_axis(c.map.console, i)) out[i].value = 128;
  }
}
}  // namespace

int overlay_input_read_game(int port, ov::ConsoleValue *out) {
  Core &c = core();
  std::lock_guard<std::mutex> g(c.lock);
  Port ports[MAX_PADS + 1];
  int n = build_ports_locked(ports);
  bool used[MAX_PADS + 1] = {};
  for (int i = 0; i < n; i++) used[ports[i].src] = true;
  const bool with_keys = keys_on_pad_locked();
  if (with_keys) used[SRC_KEYS] = true;
  for (int s = 0; s <= MAX_PADS; s++)                      // a pad or the keyboard with no port keeps no press
    if (!used[s]) latch_clear(c.latch[s]);
  if (port < 0 || port >= n) return -1;
  if (c.blocked) {                                         // a press made in the menu never arrives later
    for (int s = 0; s <= MAX_PADS; s++) latch_clear(c.latch[s]);
    neutral(c, out);
    return (int)c.map.key.size();
  }
  static const InputPad none;
  const Port &p = ports[port];
  input_map_read(c.map, p.pad ? *p.pad : none, out, p.pad == nullptr || (with_keys && port == 0));
  if (c.map.latch) {
    latch_apply(c.latch[p.src], c.map.console, out, c.map.min_reads);
    if (with_keys && port == 0) {                          // the keys' own latch, not hidden by what the pad holds
      ConsoleValue keys[32];                               // as many as the latch has bits
      input_map_read(c.map, none, keys, true);
      latch_apply(c.latch[SRC_KEYS], c.map.console, keys, c.map.min_reads);
      for (int i = 0; i < (int)c.map.key.size(); i++)
        if (!control_is_axis(c.map.console, i) && keys[i].value > out[i].value) out[i] = keys[i];
    }
  }
  return (int)c.map.key.size();
}

int overlay_input_ports(void) {
  Core &c = core();
  std::lock_guard<std::mutex> g(c.lock);
  Port ports[MAX_PADS + 1];
  return build_ports_locked(ports);
}

void overlay_rumble(int port, uint16_t low, uint16_t high) {
  if (port >= 0 && port < MAX_PADS) core().rumble[port] = (1ull << 32) | ((uint64_t)high << 16) | low;
}

namespace ov {
int ports_count() { return overlay_input_ports(); }

int port_source(int port) {
  Core &c = core();
  std::lock_guard<std::mutex> g(c.lock);
  Port ports[MAX_PADS + 1];
  int n = build_ports_locked(ports);
  return port >= 0 && port < n ? ports[port].src : -1;
}

bool rumble_take(int port, uint16_t *low, uint16_t *high) {
  if (port < 0 || port >= MAX_PADS) return false;
  uint64_t v = core().rumble[port].exchange(0);
  if (!v) return false;
  *low = (uint16_t)(v & 0xFFFF);
  *high = (uint16_t)((v >> 16) & 0xFFFF);
  return true;
}
}  // namespace ov
