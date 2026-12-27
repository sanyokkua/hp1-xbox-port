// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// input_map: the player's pad (by position) and keyboard -> the source console's controls.
// The runtime builds its pad report from input_map_read(); the input test shows the same values.
#ifndef OVERLAY_INPUT_MAP_H
#define OVERLAY_INPUT_MAP_H

#include <cstdint>
#include <string>
#include <vector>

namespace ov {

// The places on a standard pad, as SDL's gamepad API names them (never raw joystick buttons).
enum Pos {
  POS_SOUTH, POS_EAST, POS_WEST, POS_NORTH, POS_L1, POS_R1, POS_BACK, POS_START, POS_GUIDE, POS_LSTICK, POS_RSTICK,
  POS_DPAD_UP, POS_DPAD_DOWN, POS_DPAD_LEFT, POS_DPAD_RIGHT,
  POS_BUTTONS,                                   // count of buttons; they read 0 or 1
  POS_LT = POS_BUTTONS, POS_RT,                  // triggers, 0..1
  POS_LX, POS_LY, POS_RX, POS_RY,                // sticks, -1..1, y positive = down (as SDL)
  POS_COUNT
};
enum PadLayout { LAYOUT_XBOX, LAYOUT_PLAYSTATION, LAYOUT_NINTENDO };   // what the pad's face buttons say

// The family of the connected pad, from SDL's gamepad type (the adapters fill it); decides the glyphs and host names.
enum PadFamily { FAMILY_UNKNOWN, FAMILY_XBOX360, FAMILY_XBOXONE, FAMILY_PS3, FAMILY_PS4, FAMILY_PS5, FAMILY_SWITCH, FAMILY_COUNT };
// Axes are -1..1 (a pad may reach -32768/32767 = -1.00003: an adapter must not clamp, the exact consoles need the raw value).
struct InputPad {
  bool connected = false;
  int layout = LAYOUT_XBOX;
  int family = FAMILY_UNKNOWN;
  char name[64] = {};
  float v[POS_COUNT] = {};
  // What input_pad_learn() has seen, per stick (left, right) and per 45-degree direction (0 = right, counted towards
  // down). reach: the learned travel, 0 = not learned yet (reads as full). peak: the largest push of the current swing.
  float reach[2][8] = {};
  float peak[2][8] = {};
};
const float kReachFloor = 0.60f;          // a direction never counts as shorter than this
// Call once per poll for every pad that is in use. A fresh InputPad (a pad plugged in again) has learned nothing.
void input_pad_learn(InputPad &pad);

// PS: PS2 and DualShock games (sticks, L3/R3, pressure). PS1: the digital pad only (no sticks, no L3/R3, no pressure).
// PC: an XInput game. PS1 comes last so the other values stay the same.
enum Console { CONSOLE_PS, CONSOLE_XBOX, CONSOLE_X360, CONSOLE_PC, CONSOLE_PS1, CONSOLE_COUNT };

// The controls of each console, in the order of its list. The enums are what a game table's `console_control` holds.
enum { PS_CROSS, PS_CIRCLE, PS_SQUARE, PS_TRIANGLE, PS_L1, PS_R1, PS_L2, PS_R2, PS_L3, PS_R3, PS_SELECT, PS_START,
       PS_UP, PS_DOWN, PS_LEFT, PS_RIGHT, PS_LSTICK_X, PS_LSTICK_Y, PS_RSTICK_X, PS_RSTICK_Y, PS_COUNT };
// CONSOLE_PS1: the digital pad's own list (a port with a PS1 table uses these, not PS_*).
enum { P1_CROSS, P1_CIRCLE, P1_SQUARE, P1_TRIANGLE, P1_L1, P1_R1, P1_L2, P1_R2, P1_SELECT, P1_START,
       P1_UP, P1_DOWN, P1_LEFT, P1_RIGHT, P1_COUNT };
enum { XB_A, XB_B, XB_X, XB_Y, XB_BLACK, XB_WHITE, XB_L, XB_R, XB_BACK, XB_START, XB_LCLICK, XB_RCLICK,
       XB_UP, XB_DOWN, XB_LEFT, XB_RIGHT, XB_LSTICK_X, XB_LSTICK_Y, XB_RSTICK_X, XB_RSTICK_Y, XB_COUNT };
enum { X3_A, X3_B, X3_X, X3_Y, X3_LB, X3_RB, X3_LT, X3_RT, X3_BACK, X3_START, X3_LCLICK, X3_RCLICK,
       X3_UP, X3_DOWN, X3_LEFT, X3_RIGHT, X3_LSTICK_X, X3_LSTICK_Y, X3_RSTICK_X, X3_RSTICK_Y, X3_COUNT };

struct ConsoleControl {
  const char *name;
  int pos;                  // the pad position it takes its input from by default
  bool pressure;            // the console reads a pressure byte: a digital press reads 255
};
struct ConsoleDef {
  const char *name;
  const ConsoleControl *controls;
  int count;
  bool y_up;                // positive stick Y is up (Xbox, Xbox 360); false: positive is down (PlayStation)
  bool digital_triggers;    // the triggers are buttons that read 0 or 255 (PS1 L2/R2)
  bool exact;               // the original Xbox: triggers are (axis >> 7), Y is (-1 - axis), X the raw axis, as the Xbox
                            // recomp's SDL code did. Others: round(level * 255) and -axis, with -32768 held at -32767.
};
const ConsoleDef &console_def(int console);
int control_for_pos(int console, int pos);   // the control that takes `pos` by default, or -1
bool control_is_axis(int console, int control);
std::string control_key_name(int console, int control);   // "cross", "left_stick_x": the settings.ini name

// Names on the player's own pad. host_pos_name: what the pad family prints at a position ("RB", "R1", "ZR").
// control_label: the console's name, plus the host name in brackets when they differ: "Black (RB)", "Black (R1)", "A".
const char *host_pos_name(int family, int pos);
std::string control_label(int console, int control, int family);

// On-screen prompts in the player's own pad's words; a pure function of the pad family.
enum Glyph { GLYPH_ACCEPT, GLYPH_CLOSE, GLYPH_SECTION_PREV, GLYPH_SECTION_NEXT, GLYPH_CHORD, GLYPH_COUNT };
const char *pad_glyph(int family, int glyph);   // an unknown family reads like an Xbox pad; an unknown glyph is ""

struct ConsoleValue {
  uint8_t down = 0;         // 0 or 1
  uint8_t value = 0;        // 0..255: pressure or trigger; a stick axis is centred on 128
  int16_t axis = 0;         // sticks only: -32767..32767 in the console's direction
};

// Where the keyboard goes. Only KEYS_WITH_PAD merges it into a pad; else a key reaches the game through a port of its own.
enum KeysMode {
  KEYS_OFF = 0,
  KEYS_NO_PAD = 1,                          // the keyboard is port 0, and only while no pad is connected
  KEYS_ALWAYS = 2,                          // the keyboard is a pad of its own: port 0 without a pad, else after the pads
  KEYS_WITH_PAD = 3,                        // the keyboard and the first pad are one player: both on port 0
};

struct InputMap {
  int console = CONSOLE_PS;
  // Stick shaping (the port's own game may have its own, then leave both off and the values pass through unchanged):
  //   dead_zone > 0: a radial zone of this much of the travel; the rest is stretched to the full range.
  //   dead_zone = 0 and stick_range off: each axis passes through as it is (no circle clamp).
  float dead_zone = 0.10f;
  float trigger_zone = 0;                  // analogue triggers: nothing below this much of the way, the rest stretched to the full range
  bool stick_as_dpad = false;              // a console without sticks: the host's left stick also drives the D-pad (opt-in)
  bool stick_range = false;                // stretch each of 8 directions by the travel learned for it (InputPad::reach)
  int keys_mode = KEYS_NO_PAD;
  bool latch = true;                       // a press that begins and ends between two game reads is still seen
  int min_reads = 2;                       // a latched press stays down for this many reads (1..5)
  // Keys per control. A button has any number of keys; a stick axis has `key` for the positive and `key_neg` for the
  // negative direction ("positive" is the console's: up on a Y that is up). One key can sit on several controls.
  std::vector<std::vector<std::string>> key, key_neg, default_key, default_key_neg;
  std::vector<std::string> keys_down;      // keys held now (SDL key names)
};

void input_map_init(InputMap &m, int console);
// keys: "Return|Keypad Enter" (a list, "|" between keys); keys_neg only for an axis. Sets the default and the binding.
void input_map_set_default(InputMap &m, int control, const char *keys, const char *keys_neg = nullptr);
// Replaces the control's first key. A key that another control holds is swapped there for the key this control gave up.
void input_map_bind(InputMap &m, int control, const char *key);
void input_map_bind_axis(InputMap &m, int control, bool positive, const char *key);   // the same, for one direction
void input_map_reset_keys(InputMap &m);
void input_map_set_keys(InputMap &m, int control, const std::string *keys, const std::string *keys_neg);   // settings.ini; null = keep
std::string input_map_keys_text(const std::vector<std::string> &keys);                 // "Return|Keypad Enter"
std::string input_map_first_key(const InputMap &m, int control, bool negative = false);   // "" = none
void input_map_key_event(InputMap &m, const char *key, bool down);
bool input_map_key_is_down(const InputMap &m, const char *key);
bool input_map_key_is_bound(const InputMap &m, const char *key);
// One value per control of the console (m.key.size() of them). use_keys = false: the pad alone.
void input_map_read(const InputMap &m, const InputPad &pad, ConsoleValue *out, bool use_keys = true);

// ---- the press latch ----
// Each press is noted when it happens (any thread, as events arrive); the game's read applies it: the control reads down
// even if it was already up again, and a press stays down for min_reads reads.
struct PressLatch {
  uint32_t pending = 0;                    // presses since the last read (a bit per control)
  uint32_t hold[4] = {};                   // the presses of the last reads, still held down
};
void latch_set(PressLatch &l, int control);
void latch_clear(PressLatch &l);
bool control_is_trigger(int console, int control);
// A latched button reads down and full; a latched trigger reads full when it is below half.
void latch_apply(PressLatch &l, int console, ConsoleValue *out, int min_reads);

}  // namespace ov

#endif
