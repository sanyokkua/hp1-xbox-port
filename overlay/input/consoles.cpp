// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
#include "input_map.h"

#include <cctype>

namespace ov {
namespace {

// PS1 and PS2. The PS2's face buttons, shoulders, D-pad and L2/R2 carry pressure.
const ConsoleControl kPs[PS_COUNT] = {
  {"Cross", POS_SOUTH, true},   {"Circle", POS_EAST, true},  {"Square", POS_WEST, true}, {"Triangle", POS_NORTH, true},
  {"L1", POS_L1, true},         {"R1", POS_R1, true},        {"L2", POS_LT, true},       {"R2", POS_RT, true},
  {"L3", POS_LSTICK, false},    {"R3", POS_RSTICK, false},   {"Select", POS_BACK, false}, {"Start", POS_START, false},
  {"Up", POS_DPAD_UP, true},    {"Down", POS_DPAD_DOWN, true}, {"Left", POS_DPAD_LEFT, true}, {"Right", POS_DPAD_RIGHT, true},
  {"Left stick X", POS_LX, false}, {"Left stick Y", POS_LY, false},
  {"Right stick X", POS_RX, false}, {"Right stick Y", POS_RY, false},
};

// PS1 digital pad: no sticks, no L3/R3, no pressure. Same control names as kPs, so settings.ini keys stay the same.
const ConsoleControl kPs1[P1_COUNT] = {
  {"Cross", POS_SOUTH, false},  {"Circle", POS_EAST, false}, {"Square", POS_WEST, false}, {"Triangle", POS_NORTH, false},
  {"L1", POS_L1, false},        {"R1", POS_R1, false},       {"L2", POS_LT, false},       {"R2", POS_RT, false},
  {"Select", POS_BACK, false},  {"Start", POS_START, false},
  {"Up", POS_DPAD_UP, false},   {"Down", POS_DPAD_DOWN, false}, {"Left", POS_DPAD_LEFT, false}, {"Right", POS_DPAD_RIGHT, false},
};

// Original Xbox: A B X Y Black White L R are analog. Black and White take the shoulders, L and R the triggers.
const ConsoleControl kXbox[XB_COUNT] = {
  {"A", POS_SOUTH, true},       {"B", POS_EAST, true},       {"X", POS_WEST, true},      {"Y", POS_NORTH, true},
  {"Black", POS_R1, true},      {"White", POS_L1, true},     {"L", POS_LT, true},        {"R", POS_RT, true},
  {"Back", POS_BACK, false},    {"Start", POS_START, false}, {"Left stick click", POS_LSTICK, false},
  {"Right stick click", POS_RSTICK, false},
  {"Up", POS_DPAD_UP, false},   {"Down", POS_DPAD_DOWN, false}, {"Left", POS_DPAD_LEFT, false}, {"Right", POS_DPAD_RIGHT, false},
  {"Left stick X", POS_LX, false}, {"Left stick Y", POS_LY, false},
  {"Right stick X", POS_RX, false}, {"Right stick Y", POS_RY, false},
};

// Xbox 360 (and an XInput game on PC).
const ConsoleControl kX360[X3_COUNT] = {
  {"A", POS_SOUTH, false},      {"B", POS_EAST, false},      {"X", POS_WEST, false},     {"Y", POS_NORTH, false},
  {"LB", POS_L1, false},        {"RB", POS_R1, false},       {"LT", POS_LT, false},      {"RT", POS_RT, false},
  {"Back", POS_BACK, false},    {"Start", POS_START, false}, {"Left stick click", POS_LSTICK, false},
  {"Right stick click", POS_RSTICK, false},
  {"Up", POS_DPAD_UP, false},   {"Down", POS_DPAD_DOWN, false}, {"Left", POS_DPAD_LEFT, false}, {"Right", POS_DPAD_RIGHT, false},
  {"Left stick X", POS_LX, false}, {"Left stick Y", POS_LY, false},
  {"Right stick X", POS_RX, false}, {"Right stick Y", POS_RY, false},
};

const ConsoleDef kDefs[] = {
  {"PlayStation", kPs, PS_COUNT, false, false, false},
  {"Xbox", kXbox, XB_COUNT, true, false, true},
  {"Xbox 360", kX360, X3_COUNT, true, false, false},
  {"PC (XInput)", kX360, X3_COUNT, true, false, false},
  {"PlayStation (digital pad)", kPs1, P1_COUNT, false, true, false},
};

}  // namespace

const ConsoleDef &console_def(int console) { return kDefs[console >= 0 && console < CONSOLE_COUNT ? console : 0]; }

int control_for_pos(int console, int pos) {
  const ConsoleDef &d = console_def(console);
  for (int i = 0; i < d.count; i++)
    if (d.controls[i].pos == pos) return i;
  return -1;
}

bool control_is_axis(int console, int control) {
  const ConsoleDef &d = console_def(console);
  return control >= 0 && control < d.count && d.controls[control].pos >= POS_LX;
}

bool control_is_trigger(int console, int control) {
  const ConsoleDef &d = console_def(console);
  return control >= 0 && control < d.count && d.controls[control].pos >= POS_LT && d.controls[control].pos < POS_LX;
}

std::string control_key_name(int console, int control) {
  const ConsoleDef &d = console_def(console);
  std::string s;
  if (control < 0 || control >= d.count) return s;
  for (const char *p = d.controls[control].name; *p; p++) s += *p == ' ' ? '_' : (char)std::tolower((unsigned char)*p);
  return s;
}

namespace {
bool ps_family(int f) { return f == FAMILY_PS3 || f == FAMILY_PS4 || f == FAMILY_PS5; }
}  // namespace

const char *host_pos_name(int family, int pos) {
  bool ps = ps_family(family), sw = family == FAMILY_SWITCH;
  switch (pos) {
    case POS_SOUTH: return ps ? "Cross" : sw ? "B" : "A";
    case POS_EAST: return ps ? "Circle" : sw ? "A" : "B";
    case POS_WEST: return ps ? "Square" : sw ? "Y" : "X";
    case POS_NORTH: return ps ? "Triangle" : sw ? "X" : "Y";
    case POS_L1: return ps ? "L1" : sw ? "L" : "LB";
    case POS_R1: return ps ? "R1" : sw ? "R" : "RB";
    case POS_LT: return ps ? "L2" : sw ? "ZL" : "LT";
    case POS_RT: return ps ? "R2" : sw ? "ZR" : "RT";
    case POS_BACK:
      return family == FAMILY_XBOXONE ? "View" : family == FAMILY_PS3 ? "Select" : family == FAMILY_PS4 ? "Share"
           : family == FAMILY_PS5 ? "Create" : sw ? "Minus" : "Back";
    case POS_START:
      return family == FAMILY_XBOXONE ? "Menu" : family == FAMILY_PS4 || family == FAMILY_PS5 ? "Options" : sw ? "Plus" : "Start";
    case POS_LSTICK: return ps ? "L3" : "Left stick click";
    case POS_RSTICK: return ps ? "R3" : "Right stick click";
    case POS_DPAD_UP: return "Up";
    case POS_DPAD_DOWN: return "Down";
    case POS_DPAD_LEFT: return "Left";
    case POS_DPAD_RIGHT: return "Right";
    case POS_LX: return "Left stick X";
    case POS_LY: return "Left stick Y";
    case POS_RX: return "Right stick X";
    case POS_RY: return "Right stick Y";
    default: return "";
  }
}

std::string control_label(int console, int control, int family) {
  const ConsoleDef &d = console_def(console);
  if (control < 0 || control >= d.count) return "";
  std::string own = d.controls[control].name, host = host_pos_name(family, d.controls[control].pos);
  auto lower = [](std::string s) { for (char &c : s) c = (char)std::tolower((unsigned char)c); return s; };
  return host.empty() || lower(own) == lower(host) ? own : own + " (" + host + ")";
}

const char *pad_glyph(int family, int glyph) {
  switch (glyph) {
    case GLYPH_ACCEPT: return host_pos_name(family, POS_SOUTH);
    case GLYPH_CLOSE: return host_pos_name(family, POS_EAST);
    case GLYPH_SECTION_PREV: return host_pos_name(family, POS_L1);
    case GLYPH_SECTION_NEXT: return host_pos_name(family, POS_R1);
    case GLYPH_CHORD:
      switch (family) {
        case FAMILY_XBOXONE: return "View + Menu";
        case FAMILY_PS3: return "Select + Start";
        case FAMILY_PS4: return "Share + Options";
        case FAMILY_PS5: return "Create + Options";
        case FAMILY_SWITCH: return "- + +";
        default: return "Back + Start";
      }
    default: return "";
  }
}

}  // namespace ov
