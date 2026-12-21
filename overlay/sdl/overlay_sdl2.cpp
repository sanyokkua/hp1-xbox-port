// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// The SDL2 adapter (sdl2-compat works too): SDL events and game controller state in, core input out.
// Build this or overlay_sdl3.cpp.
#include <SDL.h>

#include <algorithm>
#include <cstdio>

#include "../overlay.h"
#include "sdl_common.h"

static int g_cursor_again;   // set by window events, read by overlay_main_tick (both on the main thread)

using namespace ov;

namespace {

SDL_Window *g_window = nullptr;
PadSet g_pads;
SDL_GameController *g_controller[PadSet::MAX] = {};
SDL_JoystickID g_id[PadSet::MAX] = {};

int mods_of(Uint16 m) { return ((m & KMOD_SHIFT) ? MOD_SHIFT : 0) | ((m & KMOD_GUI) ? MOD_GUI : 0); }

void open_pad(int index) {
  SDL_GameController *gc = SDL_GameControllerOpen(index);
  if (!gc) return;
  SDL_JoystickID id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(gc));
  for (int i = 0; i < PadSet::MAX; i++)
    if (g_controller[i] && g_id[i] == id) {                 // already open: SDL returned the same one and counted
      SDL_GameControllerClose(gc);                          // the open, so one close drops this second reference
      return;
    }
  int slot = g_pads.add();
  if (slot < 0) { SDL_GameControllerClose(gc); return; }
  g_controller[slot] = gc;
  g_id[slot] = id;
}

void close_pad(SDL_JoystickID id) {
  for (int i = 0; i < PadSet::MAX; i++)
    if (g_controller[i] && g_id[i] == id) {
      SDL_GameControllerClose(g_controller[i]);
      g_controller[i] = nullptr;
      g_pads.remove(i);
    }
}

float axis(SDL_GameController *gc, SDL_GameControllerAxis a) { return axis_to_float(SDL_GameControllerGetAxis(gc, a)); }
float trigger(SDL_GameController *gc, SDL_GameControllerAxis a) { return trigger_to_float(SDL_GameControllerGetAxis(gc, a)); }

// SDL's button -> the pad position; -1 for a button the map does not know.
int pos_of_button(Uint8 button) {
  switch (button) {
    case SDL_CONTROLLER_BUTTON_A: return POS_SOUTH;
    case SDL_CONTROLLER_BUTTON_B: return POS_EAST;
    case SDL_CONTROLLER_BUTTON_X: return POS_WEST;
    case SDL_CONTROLLER_BUTTON_Y: return POS_NORTH;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return POS_L1;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return POS_R1;
    case SDL_CONTROLLER_BUTTON_BACK: return POS_BACK;
    case SDL_CONTROLLER_BUTTON_START: return POS_START;
    case SDL_CONTROLLER_BUTTON_LEFTSTICK: return POS_LSTICK;
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return POS_RSTICK;
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return POS_DPAD_UP;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return POS_DPAD_DOWN;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return POS_DPAD_LEFT;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return POS_DPAD_RIGHT;
    default: return -1;
  }
}

int slot_of(SDL_JoystickID id) {
  for (int i = 0; i < PadSet::MAX; i++)
    if (g_controller[i] && g_id[i] == id) return i;
  return -1;
}

// (SDL3 needs no hint: its gamepad buttons are SOUTH/EAST/WEST/NORTH, by position.)
// SDL2 has no button label call: the pad's type says which letters its face buttons carry.
int layout_of(SDL_GameController *gc) {
  switch (SDL_GameControllerGetType(gc)) {
    case SDL_CONTROLLER_TYPE_PS3: case SDL_CONTROLLER_TYPE_PS4: case SDL_CONTROLLER_TYPE_PS5: return LAYOUT_PLAYSTATION;
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
      return LAYOUT_NINTENDO;
    default: return LAYOUT_XBOX;
  }
}

// The pad family for glyphs and host names, from SDL's controller type.
int family_of(SDL_GameController *gc) {
  switch (SDL_GameControllerGetType(gc)) {
    case SDL_CONTROLLER_TYPE_XBOX360: return FAMILY_XBOX360;
    case SDL_CONTROLLER_TYPE_XBOXONE: return FAMILY_XBOXONE;
    case SDL_CONTROLLER_TYPE_PS3: return FAMILY_PS3;
    case SDL_CONTROLLER_TYPE_PS4: return FAMILY_PS4;
    case SDL_CONTROLLER_TYPE_PS5: return FAMILY_PS5;
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return FAMILY_SWITCH;
    default: return FAMILY_UNKNOWN;
  }
}

void fill(SDL_GameController *gc, InputPad &p) {
  static const struct { int pos; SDL_GameControllerButton button; } buttons[] = {
    {POS_SOUTH, SDL_CONTROLLER_BUTTON_A}, {POS_EAST, SDL_CONTROLLER_BUTTON_B}, {POS_WEST, SDL_CONTROLLER_BUTTON_X},
    {POS_NORTH, SDL_CONTROLLER_BUTTON_Y}, {POS_L1, SDL_CONTROLLER_BUTTON_LEFTSHOULDER}, {POS_R1, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER},
    {POS_BACK, SDL_CONTROLLER_BUTTON_BACK}, {POS_START, SDL_CONTROLLER_BUTTON_START}, {POS_GUIDE, SDL_CONTROLLER_BUTTON_GUIDE},
    {POS_LSTICK, SDL_CONTROLLER_BUTTON_LEFTSTICK}, {POS_RSTICK, SDL_CONTROLLER_BUTTON_RIGHTSTICK},
    {POS_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_UP}, {POS_DPAD_DOWN, SDL_CONTROLLER_BUTTON_DPAD_DOWN},
    {POS_DPAD_LEFT, SDL_CONTROLLER_BUTTON_DPAD_LEFT}, {POS_DPAD_RIGHT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT}};
  for (const auto &b : buttons) p.v[b.pos] = SDL_GameControllerGetButton(gc, b.button) ? 1.0f : 0.0f;
  p.v[POS_LX] = axis(gc, SDL_CONTROLLER_AXIS_LEFTX);
  p.v[POS_LY] = axis(gc, SDL_CONTROLLER_AXIS_LEFTY);
  p.v[POS_RX] = axis(gc, SDL_CONTROLLER_AXIS_RIGHTX);
  p.v[POS_RY] = axis(gc, SDL_CONTROLLER_AXIS_RIGHTY);
  p.v[POS_LT] = trigger(gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
  p.v[POS_RT] = trigger(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
  p.connected = true;
  p.layout = layout_of(gc);
  p.family = family_of(gc);
  const char *name = SDL_GameControllerName(gc);
  std::snprintf(p.name, sizeof p.name, "%s", name ? name : "controller");
}

}  // namespace

extern "C" {

void overlay_init(SDL_Window *window) {
  SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");   // by position: A is south on every pad (default is 1)
  g_window = window;
  for (int i = 0; i < SDL_NumJoysticks(); i++)
    if (SDL_IsGameController(i)) open_pad(i);
  core_init(core_now_ms());
}

int overlay_sdl_event(const SDL_Event *e) {
  switch (e->type) {
    case SDL_KEYDOWN: case SDL_KEYUP: {
      // The physical key, as SDL names its scancode ("W" is the key where QWERTY has W, on any layout): the table, the
      // settings.ini and the capture in Controls all use these names.
      const char *name = SDL_GetScancodeName(e->key.keysym.scancode);
      bool down = e->type == SDL_KEYDOWN;
      int mods = mods_of(e->key.keysym.mod);
      bool used = key_would_be_used(name, down, mods);
      if (!e->key.repeat) post_key(name, down, mods);      // the core does its own repeat
      return used ? 1 : 0;                                  // key-ups always pass, so the game sees keys released
    }
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: {
      int w = 1, h = 1;
      if (g_window) SDL_GetWindowSize(g_window, &w, &h);
      if (e->button.button == SDL_BUTTON_LEFT)
        post_mouse_button((float)e->button.x / std::max(1, w), (float)e->button.y / std::max(1, h), e->type == SDL_MOUSEBUTTONDOWN);
      return core().open_mirror.load();
    }
    case SDL_MOUSEWHEEL:
      post_wheel((float)e->wheel.y);
      return core().open_mirror.load();
    case SDL_MOUSEMOTION:
      return core().open_mirror.load();
    case SDL_CONTROLLERDEVICEADDED: open_pad(e->cdevice.which); return 0;
    case SDL_CONTROLLERDEVICEREMOVED: close_pad(e->cdevice.which); return 0;
    case SDL_CONTROLLERBUTTONDOWN: {
      int slot = slot_of(e->cbutton.which), pos = pos_of_button(e->cbutton.button);
      if (slot >= 0 && pos >= 0) post_pad_press(slot, pos);   // a tap between two game reads is still seen
      return input_blocked() ? 1 : 0;                         // releases always pass
    }
    case SDL_CONTROLLERAXISMOTION:
      if (e->caxis.value > kTriggerLatch &&
          (e->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || e->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)) {
        int slot = slot_of(e->caxis.which);
        if (slot >= 0) post_pad_press(slot, e->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? POS_LT : POS_RT);
      }
      return 0;
    case SDL_WINDOWEVENT:
      if (e->window.event == SDL_WINDOWEVENT_FOCUS_LOST) post_release_all();
      if (e->window.event == SDL_WINDOWEVENT_FOCUS_GAINED || e->window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
          e->window.event == SDL_WINDOWEVENT_SHOWN)
        g_cursor_again = 1;                                 // the pointer may be back over the game: hide it again
      return 0;
    default: return 0;
  }
}

void overlay_main_tick(void) {
  // The pointer: over the menu only, never over the game. SDL hides it only where the mouse moves next (macOS cursor
  // rects), so a still mouse stayed visible over the game after the start or a switch to full screen; the host's
  // overlay_host_cursor hides it at once. Again after the window gains focus or changes size.
  static int shown = -1;
  int want = cursor_shown() ? 1 : 0;
  if (want != shown) {
    SDL_ShowCursor(want ? SDL_ENABLE : SDL_DISABLE);
    shown = want;
    overlay_host_cursor(want);
    g_cursor_again = 0;
  } else if (g_cursor_again) {
    g_cursor_again = 0;
    if (!want) overlay_host_cursor(0);
  }
  for (int i = 0; i < PadSet::MAX; i++)
    if (g_controller[i]) fill(g_controller[i], g_pads.now[i]);
  g_pads.update();
  const InputPad *pads[PadSet::MAX];
  int slots[PadSet::MAX];
  int n = g_pads.order(pads, slots);
  InputPad copy[PadSet::MAX];
  for (int i = 0; i < n; i++) copy[i] = *pads[i];
  post_pads(copy, slots, n);
  for (int port = 0; port < PadSet::MAX; port++) {         // the rumble the game asked for, on the pad behind that port
    uint16_t low, high;
    if (!rumble_take(port, &low, &high)) continue;
    int src = port_source(port);
    if (src >= 0 && src < PadSet::MAX && g_controller[src]) SDL_GameControllerRumble(g_controller[src], low, high, 1000);
  }
  run_requests();
}

}  // extern "C"
