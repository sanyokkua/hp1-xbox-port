// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The NFS Underground (Xbox) port authors
//
// The report the game reads, built from the kit's input map output for the original Xbox (overlay/input/input_map.h).
// Header only, so the equivalence test can use it as the game does.
#ifndef XBOX_PAD_H
#define XBOX_PAD_H

#include <cstring>

#include "input/input_map.h"
#include "xinput_xbox.h"

// v: one ConsoleValue per Xbox control (ov::XB_COUNT of them). The enum order of A..R is the XBOX_BUTTON_* index.
inline void xbox_gamepad(const ov::ConsoleValue *v, XBOX_GAMEPAD *g) {
  std::memset(g, 0, sizeof *g);
  WORD b = 0;
  if (v[ov::XB_UP].down) b |= XBOX_GAMEPAD_DPAD_UP;
  if (v[ov::XB_DOWN].down) b |= XBOX_GAMEPAD_DPAD_DOWN;
  if (v[ov::XB_LEFT].down) b |= XBOX_GAMEPAD_DPAD_LEFT;
  if (v[ov::XB_RIGHT].down) b |= XBOX_GAMEPAD_DPAD_RIGHT;
  if (v[ov::XB_START].down) b |= XBOX_GAMEPAD_START;
  if (v[ov::XB_BACK].down) b |= XBOX_GAMEPAD_BACK;
  if (v[ov::XB_LCLICK].down) b |= XBOX_GAMEPAD_LEFT_THUMB;
  if (v[ov::XB_RCLICK].down) b |= XBOX_GAMEPAD_RIGHT_THUMB;
  g->wButtons = b;
  for (int k = 0; k < 8; k++) g->bAnalogButtons[k] = v[ov::XB_A + k].value;
  g->sThumbLX = v[ov::XB_LSTICK_X].axis;
  g->sThumbLY = v[ov::XB_LSTICK_Y].axis;
  g->sThumbRX = v[ov::XB_RSTICK_X].axis;
  g->sThumbRY = v[ov::XB_RSTICK_Y].axis;
}

// The Back + Start chord opens the settings menu, so neither button may reach the game while a chord may still be
// forming. Back or Start pressed alone reads up for its first `window_ms`; held longer it reads down as usual, and a
// press let go inside the window reaches the game afterwards as a short press of `tap_reads` reads. Once both are down
// (the chord) neither reaches the game until it is let go. `blocked`: the menu has the input; anything pending is
// dropped. Changes only the Back and Start values of v.
struct XboxChordGuard {
  double since[2] = {-1.0, -1.0};   // when the press began (ms); -1: up
  bool sent[2] = {}, swallowed[2] = {};
  int tap[2] = {};                  // reads left of a short press being delivered
};

inline void xbox_chord_guard(XboxChordGuard &g, ov::ConsoleValue *v, double now_ms, double window_ms, int tap_reads,
                              bool blocked) {
  static const int ctl[2] = {ov::XB_BACK, ov::XB_START};
  if (window_ms <= 0) return;
  bool raw[2] = {v[ctl[0]].down != 0, v[ctl[1]].down != 0};
  if (blocked) {
    for (int b = 0; b < 2; b++) { g.since[b] = raw[b] ? now_ms : -1.0; g.sent[b] = false; g.swallowed[b] = raw[b]; g.tap[b] = 0; v[ctl[b]].down = 0; }
    return;
  }
  if (raw[0] && raw[1]) {                                      // the chord: neither reaches the game
    for (int b = 0; b < 2; b++) { if (g.since[b] < 0) g.since[b] = now_ms; g.swallowed[b] = true; g.tap[b] = 0; }
  }
  for (int b = 0; b < 2; b++) {
    bool out;
    if (raw[b]) {
      if (g.since[b] < 0) { g.since[b] = now_ms; g.sent[b] = g.swallowed[b] = false; }
      out = !g.swallowed[b] && (g.sent[b] || now_ms - g.since[b] >= window_ms);
      if (out) g.sent[b] = true;
    } else {
      if (g.since[b] >= 0 && !g.sent[b] && !g.swallowed[b]) g.tap[b] = tap_reads;   // let go inside the window
      g.since[b] = -1.0;
      g.sent[b] = g.swallowed[b] = false;
      out = g.tap[b] > 0;
      if (out) g.tap[b]--;
    }
    v[ctl[b]].down = out ? 1 : 0;
  }
}

#endif
