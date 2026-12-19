// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors
//
// xbox_pad.cpp: the Xbox pads of every game of this repo. xinput_device.c (RECOMP_KIT_INPUT) asks here for the report of a port; the values come
// from the porting kit's input map (overlay/), which also holds the keyboard and the press latch.
//
// What the game gets is what it got before the kit: no dead zone (the game has its own), the stick range only where the
// game asks for it (game_stick_range), triggers
// axis >> 7, Y -1 - axis, analog buttons 0 or 255 (the Xbox console's "exact" conversion in input_map.cpp; proof:
// engine/tests/xbox_pad_test.cpp).
//
// Back and Start on port 0 go through the chord guard (xbox_pad.h): the Back + Start chord that opens the settings menu
// never reaches the game, and Back or Start alone reaches it 120 ms late (or at once when let go sooner).
//
// The Vibration row (games/<id>/options.cpp) sets xbox_pad_vibration: 0 keeps the pad's motors still; the game's rumble
// reports are still taken as before, so the game cannot tell.
//
// Dev only: RECOMP_PAD_LOG=1 prints every change of what a port reports; RECOMP_RUMBLE_TRACE=1 every motor speed
// handed to the host.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "common/xbox_pad.h"
#include "core/overlay_core.h"
#include "overlay.h"

using namespace ov;

namespace {

void log_change(int port, const XBOX_GAMEPAD &g) {
  static int on = -1;
  static XBOX_GAMEPAD last[XBOX_MAX_CONTROLLERS];
  static bool had[XBOX_MAX_CONTROLLERS];
  if (on < 0) on = getenv("RECOMP_PAD_LOG") ? 1 : 0;
  if (!on || port < 0 || port >= XBOX_MAX_CONTROLLERS) return;
  if (had[port] && !std::memcmp(&last[port], &g, sizeof g)) return;
  had[port] = true;
  last[port] = g;
  static const auto t0 = std::chrono::steady_clock::now();
  long ms = (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  std::fprintf(stderr, "[pad] %ld port %d btn=%04X a=%d,%d,%d,%d,%d,%d,%d,%d L=%d,%d R=%d,%d\n", ms, port, g.wButtons,
               g.bAnalogButtons[0], g.bAnalogButtons[1], g.bAnalogButtons[2], g.bAnalogButtons[3], g.bAnalogButtons[4],
               g.bAnalogButtons[5], g.bAnalogButtons[6], g.bAnalogButtons[7], g.sThumbLX, g.sThumbLY, g.sThumbRX,
               g.sThumbRY);
}

XboxChordGuard g_guard;
double g_guard_ms = 120.0;

double now_ms() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace

extern "C" {

// Tests: 0 turns the chord guard off.
void xbox_pad_set_chord_window(double ms) { g_guard_ms = ms; }

int game_stick_range(void);   // games/<id>/game.c (common/game_api.h)

// Main thread, after overlay_settings_load.
void game_pad_setup(void) {
  overlay_set_dead_zone(0);                  // no dead zone of ours: the game has its own
  const char *range = getenv("RECOMP_STICK_RANGE");   // dev A/B: 0 or 1 over the game's choice
  overlay_set_stick_range(range && *range ? *range == '1' : game_stick_range());
  const char *latch = getenv("RECOMP_PAD_LATCH"), *reads = getenv("RECOMP_PAD_MIN_READS");
  overlay_set_latch(!(latch && *latch == '0'), reads ? atoi(reads) : 2);
}

// Game thread. 0: no pad on that port.
int game_kit_pad_read(unsigned port, XBOX_GAMEPAD *pad) {
  ConsoleValue v[XB_COUNT];
  if (overlay_input_read_game((int)port, v) != XB_COUNT) return 0;
  if (port == 0) xbox_chord_guard(g_guard, v, now_ms(), g_guard_ms, overlay_input_map()->min_reads, overlay_input_blocked() != 0);
  xbox_gamepad(v, pad);
  log_change((int)port, *pad);
  return 1;
}

volatile int xbox_pad_vibration = 1;
static std::mutex g_rumble_lock;                  // the game thread's reports and the menu's switch, one at a time
static uint16_t g_rumble_low[XBOX_MAX_CONTROLLERS], g_rumble_high[XBOX_MAX_CONTROLLERS];   // the game's last speeds

void game_kit_pad_rumble(unsigned port, unsigned low, unsigned high) {
  static int trace = -1;
  if (trace < 0) trace = getenv("RECOMP_RUMBLE_TRACE") ? 1 : 0;
  std::lock_guard<std::mutex> hold(g_rumble_lock);
  const int on = xbox_pad_vibration != 0;
  if (port < XBOX_MAX_CONTROLLERS) { g_rumble_low[port] = (uint16_t)low; g_rumble_high[port] = (uint16_t)high; }
  if (trace) std::fprintf(stderr, "[pad] rumble port %u: %04X %04X -> host %s\n", port, low, high, on ? "as asked" : "0 (Vibration Off)");
  overlay_rumble((int)port, (uint16_t)(on ? low : 0), (uint16_t)(on ? high : 0));
}

// The Vibration row, live. Off stops a motor that is running now; On plays the game's last speeds again (the game
// sends a speed only when it changes, so a rumble that is still asked for would otherwise stay silent).
void xbox_pad_set_vibration(int on) {
  std::lock_guard<std::mutex> hold(g_rumble_lock);
  xbox_pad_vibration = on;
  for (int p = 0; p < XBOX_MAX_CONTROLLERS; p++)
    if (!on || g_rumble_low[p] || g_rumble_high[p])
      overlay_rumble(p, on ? g_rumble_low[p] : 0, on ? g_rumble_high[p] : 0);
}

int game_kit_pad_present(unsigned port) { return (int)port < overlay_input_ports(); }

}  // extern "C"
