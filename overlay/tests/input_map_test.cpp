// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
#include <cmath>

#include "../input/input_map.h"
#include "test.h"

using namespace ov;

static InputPad pad() { return InputPad(); }

static void read(int console, const InputPad &p, std::vector<ConsoleValue> &out, InputMap *mp = nullptr) {
  InputMap m;
  input_map_init(m, console);
  if (mp) m = *mp;
  out.assign(m.key.size(), ConsoleValue());
  input_map_read(m, p, out.data());
}

// every console: pressing the pad position gives the console control the default map names
static void test_default_positions() {
  struct Case { int console; int pos; int control; };
  const Case cases[] = {
    {CONSOLE_PS, POS_SOUTH, PS_CROSS}, {CONSOLE_PS, POS_EAST, PS_CIRCLE}, {CONSOLE_PS, POS_WEST, PS_SQUARE},
    {CONSOLE_PS, POS_NORTH, PS_TRIANGLE}, {CONSOLE_PS, POS_L1, PS_L1}, {CONSOLE_PS, POS_R1, PS_R1},
    {CONSOLE_PS, POS_LT, PS_L2}, {CONSOLE_PS, POS_RT, PS_R2}, {CONSOLE_PS, POS_LSTICK, PS_L3},
    {CONSOLE_PS, POS_RSTICK, PS_R3}, {CONSOLE_PS, POS_BACK, PS_SELECT}, {CONSOLE_PS, POS_START, PS_START},
    {CONSOLE_PS, POS_DPAD_UP, PS_UP}, {CONSOLE_PS, POS_DPAD_DOWN, PS_DOWN}, {CONSOLE_PS, POS_DPAD_LEFT, PS_LEFT},
    {CONSOLE_PS, POS_DPAD_RIGHT, PS_RIGHT},
    {CONSOLE_XBOX, POS_SOUTH, XB_A}, {CONSOLE_XBOX, POS_EAST, XB_B}, {CONSOLE_XBOX, POS_WEST, XB_X},
    {CONSOLE_XBOX, POS_NORTH, XB_Y}, {CONSOLE_XBOX, POS_L1, XB_WHITE}, {CONSOLE_XBOX, POS_R1, XB_BLACK},
    {CONSOLE_XBOX, POS_LT, XB_L}, {CONSOLE_XBOX, POS_RT, XB_R}, {CONSOLE_XBOX, POS_BACK, XB_BACK},
    {CONSOLE_XBOX, POS_START, XB_START}, {CONSOLE_XBOX, POS_LSTICK, XB_LCLICK}, {CONSOLE_XBOX, POS_RSTICK, XB_RCLICK},
    {CONSOLE_XBOX, POS_DPAD_UP, XB_UP}, {CONSOLE_XBOX, POS_DPAD_DOWN, XB_DOWN}, {CONSOLE_XBOX, POS_DPAD_LEFT, XB_LEFT},
    {CONSOLE_XBOX, POS_DPAD_RIGHT, XB_RIGHT},
    {CONSOLE_X360, POS_SOUTH, X3_A}, {CONSOLE_X360, POS_EAST, X3_B}, {CONSOLE_X360, POS_WEST, X3_X},
    {CONSOLE_X360, POS_NORTH, X3_Y}, {CONSOLE_X360, POS_L1, X3_LB}, {CONSOLE_X360, POS_R1, X3_RB},
    {CONSOLE_X360, POS_LT, X3_LT}, {CONSOLE_X360, POS_RT, X3_RT}, {CONSOLE_X360, POS_BACK, X3_BACK},
    {CONSOLE_X360, POS_START, X3_START}, {CONSOLE_X360, POS_LSTICK, X3_LCLICK}, {CONSOLE_X360, POS_RSTICK, X3_RCLICK},
    {CONSOLE_X360, POS_DPAD_UP, X3_UP}, {CONSOLE_X360, POS_DPAD_DOWN, X3_DOWN}, {CONSOLE_X360, POS_DPAD_LEFT, X3_LEFT},
    {CONSOLE_X360, POS_DPAD_RIGHT, X3_RIGHT},
    {CONSOLE_PC, POS_SOUTH, X3_A}, {CONSOLE_PC, POS_LT, X3_LT}, {CONSOLE_PC, POS_L1, X3_LB},
  };
  for (const Case &c : cases) {
    CHECK(control_for_pos(c.console, c.pos) == c.control);
    InputPad p = pad();
    p.v[c.pos] = 1.0f;
    std::vector<ConsoleValue> out;
    read(c.console, p, out);
    CHECK(out[c.control].down == 1);
    CHECK(out[c.control].value == 255);
    int others = 0;                               // and nothing else lights up
    for (size_t i = 0; i < out.size(); i++)
      if ((int)i != c.control && out[i].down) others++;
    CHECK(others == 0);
  }
  // an idle pad: nothing down, sticks centred
  std::vector<ConsoleValue> out;
  read(CONSOLE_PS, pad(), out);
  for (int i = 0; i < PS_COUNT; i++) CHECK(!out[i].down);
  CHECK(out[PS_LSTICK_X].value == 128 && out[PS_LSTICK_X].axis == 0);
}

static void test_triggers() {
  const float levels[] = {0.0f, 0.5f, 1.0f};
  const int want[] = {0, 128, 255};
  for (int i = 0; i < 3; i++) {
    InputPad p = pad();
    p.v[POS_LT] = p.v[POS_RT] = levels[i];
    std::vector<ConsoleValue> out;
    read(CONSOLE_X360, p, out);
    CHECK(out[X3_LT].value == want[i] && out[X3_RT].value == want[i]);
    read(CONSOLE_PS, p, out);
    CHECK(out[PS_L2].value == want[i]);
    read(CONSOLE_XBOX, p, out);
    CHECK(out[XB_L].value == want[i]);
  }
  InputPad p = pad();
  p.v[POS_LT] = 0.1f;                            // a light pull is not "down", but its level is reported
  std::vector<ConsoleValue> out;
  read(CONSOLE_X360, p, out);
  CHECK(out[X3_LT].down == 0 && out[X3_LT].value == 26);
}

static void test_pressure() {
  CHECK(console_def(CONSOLE_PS).controls[PS_CROSS].pressure);
  CHECK(console_def(CONSOLE_XBOX).controls[XB_BLACK].pressure);
  CHECK(!console_def(CONSOLE_X360).controls[X3_A].pressure);
  InputPad p = pad();
  p.v[POS_EAST] = 1;                             // a digital button on a pressure control reads full pressure
  std::vector<ConsoleValue> out;
  read(CONSOLE_PS, p, out);
  CHECK(out[PS_CIRCLE].down == 1 && out[PS_CIRCLE].value == 255);
  read(CONSOLE_XBOX, p, out);
  CHECK(out[XB_B].value == 255);
}

static void test_trigger_zone() {
  InputMap m;
  input_map_init(m, CONSOLE_X360);
  std::vector<ConsoleValue> out(m.key.size());
  auto value = [&](float zone, float t) {
    m.trigger_zone = zone;
    InputPad p = pad();
    p.v[POS_LT] = t, p.v[POS_RT] = 1.0f;
    input_map_read(m, p, out.data());
    CHECK(out[X3_RT].value == 255);              // the end of the way is always reached
    return (int)out[X3_LT].value;
  };
  for (int i = 0; i <= 10; i++) CHECK(std::abs(value(0, (float)i / 10) - i * 255 / 10) <= 1);   // no zone: as it is
  CHECK(value(0.25f, 0.1f) == 0 && value(0.25f, 0.25f) == 0 && !out[X3_LT].down);
  CHECK(std::abs(value(0.25f, 0.625f) - 127) <= 1);     // half of what is left
  CHECK(std::abs(value(0.25f, 0.4f) - 51) <= 1);
  CHECK(value(0.25f, 0.27f) > 0);
}

static void test_dead_zone_and_y() {
  InputMap m;
  input_map_init(m, CONSOLE_PS);
  m.dead_zone = 0.2f;
  std::vector<ConsoleValue> out(m.key.size());
  InputPad p = pad();
  p.v[POS_LX] = 0.15f;                           // inside: nothing
  input_map_read(m, p, out.data());
  CHECK(out[PS_LSTICK_X].value == 128 && out[PS_LSTICK_X].axis == 0 && !out[PS_LSTICK_X].down);
  p.v[POS_LX] = 0.25f;                           // just outside: starts from zero, not from 0.25
  input_map_read(m, p, out.data());
  CHECK(out[PS_LSTICK_X].down && out[PS_LSTICK_X].axis > 0 && out[PS_LSTICK_X].axis < 3000);
  p.v[POS_LX] = 1.0f;
  input_map_read(m, p, out.data());
  CHECK(out[PS_LSTICK_X].value == 255 && out[PS_LSTICK_X].axis == 32767);
  p.v[POS_LX] = -1.0f;
  input_map_read(m, p, out.data());
  CHECK(out[PS_LSTICK_X].value == 0 && out[PS_LSTICK_X].axis == -32767);

  // Y: SDL says down is positive. PlayStation keeps that; Xbox and Xbox 360 report up as positive.
  p = pad();
  p.v[POS_LY] = -1.0f;                           // stick pushed up
  read(CONSOLE_PS, p, out);
  CHECK(out[PS_LSTICK_Y].value == 0 && out[PS_LSTICK_Y].axis == -32767);
  read(CONSOLE_X360, p, out);
  CHECK(out[X3_LSTICK_Y].value == 255 && out[X3_LSTICK_Y].axis == 32767);
  read(CONSOLE_XBOX, p, out);
  CHECK(out[XB_LSTICK_Y].value == 255);
  p.v[POS_LY] = 1.0f;                            // pushed down
  read(CONSOLE_X360, p, out);
  CHECK(out[X3_LSTICK_Y].value == 0);
  read(CONSOLE_PS, p, out);
  CHECK(out[PS_LSTICK_Y].value == 255);
  p = pad();                                     // the right stick follows the same rules
  p.v[POS_RY] = -1.0f;
  read(CONSOLE_X360, p, out);
  CHECK(out[X3_RSTICK_Y].value == 255);
  // a diagonal is cut by its length, not per axis: 0.15 and 0.15 is 0.21 long, past a 0.2 zone
  InputMap m2;
  input_map_init(m2, CONSOLE_PS);
  m2.dead_zone = 0.2f;
  p = pad();
  p.v[POS_LX] = p.v[POS_LY] = 0.15f;
  input_map_read(m2, p, out.data());
  CHECK(out[PS_LSTICK_X].down);
}

static void test_keys() {
  InputMap m;
  input_map_init(m, CONSOLE_PS);
  input_map_set_default(m, PS_CROSS, "W");
  input_map_set_default(m, PS_SQUARE, "S");
  std::vector<ConsoleValue> out(m.key.size());
  input_map_key_event(m, "W", true);
  input_map_read(m, pad(), out.data());
  CHECK(out[PS_CROSS].down && out[PS_CROSS].value == 255 && !out[PS_SQUARE].down);
  input_map_key_event(m, "W", false);
  input_map_read(m, pad(), out.data());
  CHECK(!out[PS_CROSS].down);

  input_map_bind(m, PS_CROSS, "S");              // S was Square's: the two swap
  CHECK(input_map_first_key(m, PS_CROSS) == "S" && input_map_first_key(m, PS_SQUARE) == "W");
  input_map_bind(m, PS_CIRCLE, "Space");         // a free key just binds
  CHECK(input_map_first_key(m, PS_CIRCLE) == "Space" && input_map_first_key(m, PS_CROSS) == "S");
  input_map_bind(m, PS_CROSS, "S");              // binding the same key again changes nothing
  CHECK(input_map_first_key(m, PS_CROSS) == "S" && input_map_first_key(m, PS_SQUARE) == "W");
  input_map_reset_keys(m);
  CHECK(input_map_first_key(m, PS_CROSS) == "W" && input_map_first_key(m, PS_SQUARE) == "S" && input_map_first_key(m, PS_CIRCLE).empty());

  input_map_key_event(m, "W", true);             // a key and a pad button both work, and a key on a trigger is full
  input_map_set_default(m, PS_L2, "Q");
  input_map_key_event(m, "Q", true);
  input_map_read(m, pad(), out.data());
  CHECK(out[PS_CROSS].down && out[PS_L2].value == 255 && out[PS_L2].down);
  CHECK(control_key_name(CONSOLE_PS, PS_LSTICK_X) == "left_stick_x" && control_key_name(CONSOLE_PS, PS_CROSS) == "cross");
}

// item 12: the PS1 digital pad has no sticks, no L3/R3 and no pressure
static void test_ps1_digital() {
  const ConsoleDef &d = console_def(CONSOLE_PS1);
  CHECK(std::string(d.name) == "PlayStation (digital pad)");
  CHECK(control_for_pos(CONSOLE_PS1, POS_LX) < 0 && control_for_pos(CONSOLE_PS1, POS_RY) < 0);
  CHECK(control_for_pos(CONSOLE_PS1, POS_LSTICK) < 0 && control_for_pos(CONSOLE_PS1, POS_RSTICK) < 0);
  for (int i = 0; i < d.count; i++) CHECK(!d.controls[i].pressure && !control_is_axis(CONSOLE_PS1, i));
  CHECK(d.count == 14 && control_for_pos(CONSOLE_PS1, POS_SOUTH) >= 0 && control_for_pos(CONSOLE_PS1, POS_LT) >= 0);
  CHECK(control_key_name(CONSOLE_PS1, control_for_pos(CONSOLE_PS1, POS_SOUTH)) == "cross");   // the same settings.ini names
  // the existing PlayStation table keeps its sticks and pressure
  CHECK(console_def(CONSOLE_PS).count == PS_COUNT && control_for_pos(CONSOLE_PS, POS_LX) == PS_LSTICK_X);

  // a host stick never produces a value for it; the D-pad stays off unless the port asks for it
  InputPad p = pad();
  p.v[POS_LX] = 1.0f; p.v[POS_LY] = -1.0f; p.v[POS_RX] = -1.0f;
  std::vector<ConsoleValue> out;
  read(CONSOLE_PS1, p, out);
  for (const ConsoleValue &v : out) CHECK(!v.down && v.value == 0);
  InputMap m; input_map_init(m, CONSOLE_PS1);
  CHECK(!m.stick_as_dpad);
  // opt in: the left stick drives the D-pad only
  m.stick_as_dpad = true;
  out.assign(m.key.size(), ConsoleValue());
  input_map_read(m, p, out.data());
  int up = control_for_pos(CONSOLE_PS1, POS_DPAD_UP), right = control_for_pos(CONSOLE_PS1, POS_DPAD_RIGHT);
  int down = control_for_pos(CONSOLE_PS1, POS_DPAD_DOWN), left = control_for_pos(CONSOLE_PS1, POS_DPAD_LEFT);
  CHECK(out[up].down && out[right].down && !out[down].down && !out[left].down);
  p = pad(); p.v[POS_RX] = 1.0f;                           // the right stick does nothing
  out.assign(m.key.size(), ConsoleValue()); input_map_read(m, p, out.data());
  for (const ConsoleValue &v : out) CHECK(!v.down);
  p = pad(); p.v[POS_LX] = 0.2f;                           // inside the half-travel threshold: nothing
  out.assign(m.key.size(), ConsoleValue()); input_map_read(m, p, out.data());
  for (const ConsoleValue &v : out) CHECK(!v.down);
  // the default switch is off for every console, and the other consoles ignore it
  InputMap ps; input_map_init(ps, CONSOLE_PS);
  CHECK(!ps.stick_as_dpad);
  // a digital pad's L2/R2 read 0 or 255, never a level
  p = pad(); p.v[POS_LT] = 0.6f;
  read(CONSOLE_PS1, p, out);
  CHECK(out[control_for_pos(CONSOLE_PS1, POS_LT)].value == 255);
}

// item 13: labels name the host button too
static void test_control_labels() {
  CHECK(control_label(CONSOLE_XBOX, XB_BLACK, FAMILY_XBOX360) == "Black (RB)");
  CHECK(control_label(CONSOLE_XBOX, XB_WHITE, FAMILY_XBOXONE) == "White (LB)");
  CHECK(control_label(CONSOLE_XBOX, XB_L, FAMILY_UNKNOWN) == "L (LT)");
  CHECK(control_label(CONSOLE_XBOX, XB_R, FAMILY_XBOX360) == "R (RT)");
  CHECK(control_label(CONSOLE_XBOX, XB_BLACK, FAMILY_PS4) == "Black (R1)");
  CHECK(control_label(CONSOLE_XBOX, XB_L, FAMILY_PS5) == "L (L2)");
  CHECK(control_label(CONSOLE_XBOX, XB_A, FAMILY_XBOXONE) == "A");          // the same name: one
  CHECK(control_label(CONSOLE_XBOX, XB_A, FAMILY_PS4) == "A (Cross)");
  CHECK(control_label(CONSOLE_X360, X3_LB, FAMILY_XBOX360) == "LB");
  CHECK(control_label(CONSOLE_X360, X3_LB, FAMILY_PS4) == "LB (L1)");
  CHECK(control_label(CONSOLE_PS, PS_L1, FAMILY_PS4) == "L1" && control_label(CONSOLE_PS, PS_L1, FAMILY_XBOX360) == "L1 (LB)");
  CHECK(control_label(CONSOLE_PS, PS_SELECT, FAMILY_PS4) == "Select (Share)");
  CHECK(control_label(CONSOLE_PS, PS_SELECT, FAMILY_XBOXONE) == "Select (View)");
  CHECK(control_label(CONSOLE_PS, PS_UP, FAMILY_PS4) == "Up");
  CHECK(control_label(CONSOLE_PS, PS_LSTICK_X, FAMILY_SWITCH) == "Left stick X");
  CHECK(control_label(CONSOLE_PS1, 0, FAMILY_XBOX360) != "");
  // every console x pad family x control: a name, containing the source name, and one name when the two agree
  for (int c = 0; c < 5; c++) {
    const ConsoleDef &d = console_def(c);
    for (int fam = 0; fam < FAMILY_COUNT; fam++)
      for (int i = 0; i < d.count; i++) {
        std::string l = control_label(c, i, fam);
        CHECK(l.compare(0, std::string(d.controls[i].name).size(), d.controls[i].name) == 0);
        size_t open = l.find(" (");
        if (open != std::string::npos) CHECK(l.substr(0, open) != l.substr(open + 2, l.size() - open - 3));
      }
  }
}

// item 14: glyphs follow the connected pad
static void test_glyphs() {
  struct Row { int fam; const char *accept, *close, *prev, *next, *chord; };
  const Row rows[] = {
    {FAMILY_UNKNOWN, "A", "B", "LB", "RB", "Back + Start"},
    {FAMILY_XBOX360, "A", "B", "LB", "RB", "Back + Start"},
    {FAMILY_XBOXONE, "A", "B", "LB", "RB", "View + Menu"},
    {FAMILY_PS3, "Cross", "Circle", "L1", "R1", "Select + Start"},
    {FAMILY_PS4, "Cross", "Circle", "L1", "R1", "Share + Options"},
    {FAMILY_PS5, "Cross", "Circle", "L1", "R1", "Create + Options"},
    {FAMILY_SWITCH, "B", "A", "L", "R", "- + +"},
  };
  CHECK(sizeof rows / sizeof rows[0] == (size_t)FAMILY_COUNT);
  for (const Row &r : rows) {
    CHECK(std::string(pad_glyph(r.fam, GLYPH_ACCEPT)) == r.accept);
    CHECK(std::string(pad_glyph(r.fam, GLYPH_CLOSE)) == r.close);
    CHECK(std::string(pad_glyph(r.fam, GLYPH_SECTION_PREV)) == r.prev);
    CHECK(std::string(pad_glyph(r.fam, GLYPH_SECTION_NEXT)) == r.next);
    CHECK(std::string(pad_glyph(r.fam, GLYPH_CHORD)) == r.chord);
  }
  CHECK(std::string(pad_glyph(99, GLYPH_ACCEPT)) == "A" && std::string(pad_glyph(FAMILY_PS4, 99)) == "");   // out of range: generic / empty
}

// ---- zone 0 and range off: the values pass through ----
static unsigned g_seed = 12345;
static float rnd() { g_seed = g_seed * 1664525u + 1013904223u; return (float)((g_seed >> 8) & 0xFFFF) / 32767.5f - 1.0f; }

static void test_zone_zero_passes_through() {
  for (int console : {CONSOLE_PS, CONSOLE_XBOX, CONSOLE_X360}) {
    InputMap m;
    input_map_init(m, console);
    m.dead_zone = 0;
    const ConsoleDef &d = console_def(console);
    int lx = control_for_pos(console, POS_LX), ly = control_for_pos(console, POS_LY);
    int rx = control_for_pos(console, POS_RX), ry = control_for_pos(console, POS_RY);
    std::vector<ConsoleValue> out(m.key.size());
    int wrong = 0;
    for (int n = 0; n < 100000; n++) {
      InputPad p = pad();
      p.v[POS_LX] = rnd(); p.v[POS_LY] = rnd(); p.v[POS_RX] = rnd(); p.v[POS_RY] = rnd();
      input_map_read(m, p, out.data());
      auto want = [&](float v, bool flip) {
        long raw = std::lround((double)v * 32767.0);
        return (int)(flip ? (d.exact ? -1 - raw : -raw) : raw);
      };
      if (out[lx].axis != want(p.v[POS_LX], false) || out[rx].axis != want(p.v[POS_RX], false)) wrong++;
      if (out[ly].axis != want(p.v[POS_LY], d.y_up) || out[ry].axis != want(p.v[POS_RY], d.y_up)) wrong++;
    }
    CHECK(wrong == 0);
  }
  // a diagonal is not pulled onto the circle at zone 0, and is at zone 0.1
  InputMap m;
  input_map_init(m, CONSOLE_X360);
  m.dead_zone = 0;
  InputPad p = pad();
  p.v[POS_LX] = 0.9f; p.v[POS_LY] = 0.9f;
  std::vector<ConsoleValue> out(m.key.size());
  input_map_read(m, p, out.data());
  CHECK(out[X3_LSTICK_X].axis == std::lround(0.9f * 32767.0f) && out[X3_LSTICK_Y].axis == -std::lround(0.9f * 32767.0f));
  m.dead_zone = 0.1f;
  input_map_read(m, p, out.data());
  CHECK(out[X3_LSTICK_X].axis == 23170 || out[X3_LSTICK_X].axis == 23169);      // 0.7071 of the travel
  CHECK(out[X3_LSTICK_X].axis < std::lround(0.9f * 32767.0f));
}

// ---- the original Xbox is exact: the pad's own number ----
static void test_xbox_exact() {
  InputMap m;
  input_map_init(m, CONSOLE_XBOX);
  m.dead_zone = 0;
  std::vector<ConsoleValue> out(m.key.size());
  InputPad p = pad();
  read(CONSOLE_XBOX, p, out, &m);
  CHECK(out[XB_LSTICK_Y].axis == -1 && out[XB_RSTICK_Y].axis == -1 && out[XB_LSTICK_X].axis == 0);   // at rest Y is -1
  p.v[POS_LX] = -32768.0f / 32767.0f;                      // an adapter that does not clamp
  p.v[POS_LY] = -32768.0f / 32767.0f;
  input_map_read(m, p, out.data());
  CHECK(out[XB_LSTICK_X].axis == -32768 && out[XB_LSTICK_Y].axis == 32767);
  p.v[POS_LY] = 1.0f;
  input_map_read(m, p, out.data());
  CHECK(out[XB_LSTICK_Y].axis == -32768);
  InputMap m360;                                           // the others hold -32768 at -32767 and rest at 0
  input_map_init(m360, CONSOLE_X360);
  m360.dead_zone = 0;
  p = pad();
  p.v[POS_LX] = -32768.0f / 32767.0f;
  out.assign(m360.key.size(), ConsoleValue());
  input_map_read(m360, p, out.data());
  CHECK(out[X3_LSTICK_X].axis == -32767 && out[X3_LSTICK_Y].axis == 0);
  for (int v : {0, 1, 127, 128, 255, 256, 16383, 16384, 32766, 32767}) {     // triggers: axis >> 7
    InputPad t = pad();
    t.v[POS_LT] = (float)v / 32767.0f;
    t.v[POS_RT] = (float)v / 32767.0f;
    read(CONSOLE_XBOX, t, out);
    CHECK(out[XB_L].value == (v >> 7) && out[XB_R].value == (v >> 7));
  }
}

// ---- the learned range ----
static float read_lx(const InputMap &m, const InputPad &p) {
  std::vector<ConsoleValue> out(m.key.size());
  input_map_read(m, p, out.data());
  return (float)out[PS_LSTICK_X].axis / 32767.0f;
}

static void test_stick_range() {
  InputMap m;
  input_map_init(m, CONSOLE_PS);
  m.dead_zone = 0;
  m.stick_range = true;
  InputPad p = pad();
  CHECK(std::fabs(read_lx(m, p)) < 0.001f);
  p.v[POS_LX] = -0.5f; CHECK(std::fabs(read_lx(m, p) + 0.5f) < 0.001f);       // nothing learned: as it is
  p.v[POS_LX] = -0.73f; input_pad_learn(p);                // a worn stick: left only gets to 0.73
  p.v[POS_LX] = 0; input_pad_learn(p);                     // back to centre ends the swing
  p.v[POS_LX] = -0.73f; CHECK(std::fabs(read_lx(m, p) + 1.0f) < 0.001f);      // now that is full
  p.v[POS_LX] = -0.365f; CHECK(std::fabs(read_lx(m, p) + 0.5f) < 0.001f);
  p.v[POS_LX] = 0.5f; CHECK(std::fabs(read_lx(m, p) - 0.5f) < 0.001f);       // right was not learned
  m.stick_range = false;                                   // off: unchanged
  p.v[POS_LX] = -0.73f; CHECK(std::fabs(read_lx(m, p) + 0.73f) < 0.001f);
  m.stick_range = true;

  InputPad full = pad();                                   // a full pad stays as it is
  full.v[POS_LX] = 1.0f; input_pad_learn(full); full.v[POS_LX] = 0; input_pad_learn(full);
  full.v[POS_LX] = 0.8f; CHECK(std::fabs(read_lx(m, full) - 0.8f) < 0.001f);

  InputPad low = pad();                                    // the floor: a swing that stopped at 0.45 counts as 0.6
  low.v[POS_LX] = 0.45f; input_pad_learn(low); low.v[POS_LX] = 0; input_pad_learn(low);
  low.v[POS_LX] = 0.45f; CHECK(std::fabs(read_lx(m, low) - 0.75f) < 0.001f);
  low.v[POS_LX] = 0.6f; CHECK(std::fabs(read_lx(m, low) - 1.0f) < 0.001f);

  InputPad gentle = pad();                                 // a swing under the threshold learns nothing
  gentle.v[POS_LX] = 0.3f; input_pad_learn(gentle); gentle.v[POS_LX] = 0; input_pad_learn(gentle);
  gentle.v[POS_LX] = 0.3f; CHECK(std::fabs(read_lx(m, gentle) - 0.3f) < 0.001f);

  p = InputPad();                                          // a pad plugged in again forgets
  p.v[POS_LX] = -0.73f; CHECK(std::fabs(read_lx(m, p) + 0.73f) < 0.001f);

  m.dead_zone = 0.1f;                                      // with a zone: the zone first, then the learned reach
  InputPad z = pad();
  z.v[POS_LX] = 0.8f; input_pad_learn(z); z.v[POS_LX] = 0; input_pad_learn(z);
  z.v[POS_LX] = 0.8f; CHECK(std::fabs(read_lx(m, z) - 1.0f) < 0.001f);
  z.v[POS_LX] = 0.45f; CHECK(std::fabs(read_lx(m, z) - 0.5f) < 0.001f);
  z.v[POS_LX] = 0.09f; CHECK(read_lx(m, z) == 0.0f);
}

// ---- key lists ----
static void test_key_lists() {
  InputMap m;
  input_map_init(m, CONSOLE_XBOX);
  m.dead_zone = 0;
  input_map_set_default(m, XB_A, "Return|Keypad Enter");
  input_map_set_default(m, XB_START, "Return|P");
  input_map_set_default(m, XB_LSTICK_X, "Right|D", "Left|A");
  input_map_set_default(m, XB_LSTICK_Y, "Up", "Down");
  input_map_set_default(m, XB_UP, "Up");
  std::vector<ConsoleValue> out(m.key.size());
  CHECK(m.key[XB_A].size() == 2 && m.key[XB_LSTICK_X][1] == "D" && m.key_neg[XB_LSTICK_X][0] == "Left");
  CHECK(input_map_keys_text(m.key[XB_START]) == "Return|P");
  input_map_key_event(m, "Return", true);                  // one key on two controls
  input_map_read(m, pad(), out.data());
  CHECK(out[XB_A].down && out[XB_START].down && out[XB_A].value == 255);
  input_map_key_event(m, "Return", false);
  input_map_key_event(m, "Keypad Enter", true);            // any of a control's keys
  input_map_read(m, pad(), out.data());
  CHECK(out[XB_A].down && !out[XB_START].down);
  input_map_key_event(m, "Keypad Enter", false);

  InputPad p = pad();
  p.v[POS_LX] = 0.5f;
  input_map_key_event(m, "Left", true);                    // a key is full travel and beats the stick
  input_map_read(m, p, out.data());
  CHECK(out[XB_LSTICK_X].axis == -32767);
  input_map_key_event(m, "D", true);                       // both sides: nothing
  input_map_read(m, p, out.data());
  CHECK(out[XB_LSTICK_X].axis == 0 && !out[XB_LSTICK_X].down);
  input_map_key_event(m, "A", true);                       // two keys against one: the side with more keys wins
  input_map_read(m, p, out.data());
  CHECK(out[XB_LSTICK_X].axis == -32767);
  input_map_key_event(m, "A", false);
  input_map_key_event(m, "Left", false); input_map_key_event(m, "D", false);
  input_map_read(m, p, out.data());
  CHECK(out[XB_LSTICK_X].axis == std::lround(0.5f * 32767.0f));        // keys up: the stick again
  input_map_key_event(m, "Up", true);                      // up on a Y that is up: as the Xbox keyboard gave it
  input_map_read(m, pad(), out.data());
  CHECK(out[XB_LSTICK_Y].axis == 32766 && out[XB_UP].down);
  input_map_key_event(m, "Up", false); input_map_key_event(m, "Down", true);
  input_map_read(m, pad(), out.data());
  CHECK(out[XB_LSTICK_Y].axis == -32768);
  input_map_key_event(m, "Down", false);
  input_map_key_event(m, "A", true);                       // pad only: the keys are ignored
  input_map_read(m, pad(), out.data(), false);
  CHECK(out[XB_LSTICK_X].axis == 0);
  input_map_key_event(m, "A", false);

  // a bind replaces the first key and swaps only the entry that clashes
  input_map_bind(m, XB_A, "Escape");
  CHECK(m.key[XB_A][0] == "Escape" && m.key[XB_A][1] == "Keypad Enter" && m.key[XB_START][0] == "Return");
  input_map_bind(m, XB_A, "P");                            // P is Start's second key: Start takes A's old first key there
  CHECK(m.key[XB_A][0] == "P" && m.key[XB_START][1] == "Escape" && m.key[XB_START][0] == "Return");
  input_map_bind(m, XB_A, "Keypad Enter");                 // its own second key: moves up, no duplicate
  CHECK(m.key[XB_A].size() == 1 && m.key[XB_A][0] == "Keypad Enter");   // no duplicate
  input_map_bind_axis(m, XB_LSTICK_X, false, "Z");
  CHECK(m.key_neg[XB_LSTICK_X][0] == "Z" && m.key_neg[XB_LSTICK_X][1] == "A" && m.key[XB_LSTICK_X][0] == "Right");
  input_map_bind_axis(m, XB_LSTICK_X, true, "Z");          // the same key on the other side: that side takes it, this side gets the old one
  CHECK(m.key[XB_LSTICK_X][0] == "Z" && m.key_neg[XB_LSTICK_X][0] == "Right");
  CHECK(input_map_key_is_bound(m, "Z") && !input_map_key_is_bound(m, "Q"));
  input_map_reset_keys(m);
  CHECK(input_map_keys_text(m.key[XB_A]) == "Return|Keypad Enter" && m.key_neg[XB_LSTICK_X][1] == "A");
  input_map_set_default(m, XB_B, " W | W |S ");             // blanks and doubles are dropped
  CHECK(input_map_keys_text(m.key[XB_B]) == "W|S");
}

// ---- the press latch ----
static void test_press_latch() {
  PressLatch l;
  std::vector<ConsoleValue> out(XB_COUNT);
  latch_set(l, XB_A);                                      // a tap between two reads
  latch_apply(l, CONSOLE_XBOX, out.data(), 1);
  CHECK(out[XB_A].down == 1 && out[XB_A].value == 255);
  out.assign(XB_COUNT, ConsoleValue());
  latch_apply(l, CONSOLE_XBOX, out.data(), 1);
  CHECK(out[XB_A].down == 0);                              // once with min_reads 1

  latch_clear(l);
  latch_set(l, XB_START);                                  // min_reads 2: down for two reads
  for (int read = 0; read < 4; read++) {
    out.assign(XB_COUNT, ConsoleValue());
    latch_apply(l, CONSOLE_XBOX, out.data(), 2);
    CHECK(out[XB_START].down == (read < 2 ? 1 : 0));
  }
  latch_clear(l);
  latch_set(l, XB_B);                                      // min_reads 3 and a second press while holding
  out.assign(XB_COUNT, ConsoleValue()); latch_apply(l, CONSOLE_XBOX, out.data(), 3); CHECK(out[XB_B].down);
  latch_set(l, XB_X);
  out.assign(XB_COUNT, ConsoleValue()); latch_apply(l, CONSOLE_XBOX, out.data(), 3); CHECK(out[XB_B].down && out[XB_X].down);
  out.assign(XB_COUNT, ConsoleValue()); latch_apply(l, CONSOLE_XBOX, out.data(), 3); CHECK(out[XB_B].down && out[XB_X].down);
  out.assign(XB_COUNT, ConsoleValue()); latch_apply(l, CONSOLE_XBOX, out.data(), 3); CHECK(!out[XB_B].down && out[XB_X].down);

  latch_clear(l);
  CHECK(control_is_trigger(CONSOLE_XBOX, XB_R) && !control_is_trigger(CONSOLE_XBOX, XB_A) && !control_is_trigger(CONSOLE_XBOX, XB_LSTICK_X));
  latch_set(l, XB_R);                                      // a trigger: full when it reads below half now, as it is when above
  out.assign(XB_COUNT, ConsoleValue()); out[XB_R].value = 100;
  latch_apply(l, CONSOLE_XBOX, out.data(), 1);
  CHECK(out[XB_R].value == 255 && out[XB_R].down);
  latch_set(l, XB_R);
  out.assign(XB_COUNT, ConsoleValue()); out[XB_R].value = 200;
  latch_apply(l, CONSOLE_XBOX, out.data(), 1);
  CHECK(out[XB_R].value == 200);
  latch_clear(l);
  latch_set(l, XB_LSTICK_X);                               // an axis has no press
  out.assign(XB_COUNT, ConsoleValue());
  latch_apply(l, CONSOLE_XBOX, out.data(), 2);
  CHECK(out[XB_LSTICK_X].down == 0);
  latch_set(l, 99); latch_set(l, -1);                      // out of range: ignored
  CHECK(l.pending == 0);
}

int main() {
  test_ps1_digital();
  test_control_labels();
  test_glyphs();
  test_zone_zero_passes_through();
  test_xbox_exact();
  test_stick_range();
  test_key_lists();
  test_press_latch();
  test_default_positions();
  test_triggers();
  test_pressure();
  test_dead_zone_and_y();
  test_trigger_zone();
  test_keys();
  return TEST_RESULT();
}
