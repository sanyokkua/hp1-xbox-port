// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// What the two SDL adapters share: running the main-thread requests, and choosing which of several pads is "the" pad.
#ifndef OVERLAY_SDL_COMMON_H
#define OVERLAY_SDL_COMMON_H

#include <cmath>
#include <cstring>

#include "../core/overlay_core.h"

namespace ov {

// Fullscreen, opening a folder and quitting must happen on the main thread; the menu only asks.
inline void run_requests() {
  Request r;
  while (pop_request(r)) {
    if (r.what == OVERLAY_REQ_FULLSCREEN_ON) overlay_host_fullscreen(1);
    else if (r.what == OVERLAY_REQ_FULLSCREEN_OFF) overlay_host_fullscreen(0);
    else if (r.what == OVERLAY_REQ_OPEN_FOLDER) overlay_host_open_folder(r.arg.c_str());
    else if (r.what == OVERLAY_REQ_QUIT) overlay_host_quit();
  }
}

// SDL's axis values are int16 (-32768..32767). The pad carries them as value / 32767, not clamped, so a console that wants the
// pad's own number gets it back exactly (input_map.cpp: round(v * 32767)). A trigger reads 0..32767.
inline float axis_to_float(int16_t v) { return (float)v / 32767.0f; }
inline float trigger_to_float(int16_t v) { return v > 0 ? (float)v / 32767.0f : 0.0f; }
const int kTriggerLatch = 10922;     // a trigger past a third of its travel is a press for the latch

// Up to four open pads. The first is the active one until another is touched; the active one is the game's port 0 and the
// one the menu reads. PadSet::MAX == MAX_PADS.
struct PadSet {
  enum { MAX = MAX_PADS };
  InputPad now[MAX], before[MAX];
  bool used[MAX] = {};
  int active = -1;

  int add() {
    for (int i = 0; i < MAX; i++)
      if (!used[i]) { used[i] = true; now[i] = before[i] = InputPad(); if (active < 0) active = i; return i; }
    return -1;
  }
  void remove(int i) {
    used[i] = false;
    now[i] = before[i] = InputPad();
    if (active == i) { active = -1; for (int k = 0; k < MAX; k++) if (used[k]) { active = k; break; } }
  }
  // Call after the adapter has filled now[i] for every used pad: learns the sticks' travel, picks the active pad.
  void update() {
    for (int i = 0; i < MAX; i++) {
      if (!used[i]) continue;
      for (int p = 0; p < POS_COUNT; p++)
        if (std::fabs(now[i].v[p] - before[i].v[p]) > 0.25f) active = i;
      input_pad_learn(now[i]);
      before[i] = now[i];
    }
  }
  // The used pads, the active one first, then by slot: what the game sees as ports 0, 1, ... Returns how many.
  int order(const InputPad **pads, int *slots) const {
    int n = 0;
    if (active >= 0) { pads[n] = &now[active]; slots[n++] = active; }
    for (int i = 0; i < MAX; i++)
      if (used[i] && i != active) { pads[n] = &now[i]; slots[n++] = i; }
    return n;
  }
};

}  // namespace ov

#endif
