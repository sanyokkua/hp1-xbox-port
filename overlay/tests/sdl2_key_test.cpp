// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// Keys are physical keys: a key event whose scancode is W drives the control bound to "W", whatever letter the layout puts on
// that key (AZERTY: the key where QWERTY has W types Z). The mouse pointer: hidden over the game, shown with the menu,
// hidden again after the window gains focus or changes size (overlay_host_cursor). Needs SDL2; compile_check.sh skips
// it without.
#include <SDL.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>

#include "../core/overlay_core.h"
#include "../overlay.h"
#include "../overlay_options.h"
#include "../sdl/sdl_common.h"
#include "test.h"

using namespace ov;

static OverlayControl kControls[] = {
  {PS_CROSS, "Accept", "Return|Keypad Enter", nullptr},
  {PS_R2, "Throttle", "W", nullptr},
  {PS_LSTICK_X, "Steer", "D", "A"},
};
static const OverlayGameInfo kInfo = {"Key Test", "PlayStation 2", OV_PAD_PS, nullptr, 0};

extern "C" {
const OverlayRow *overlay_game_rows(int *n) { *n = 0; return nullptr; }
const OverlayGameInfo *overlay_game_info(void) { return &kInfo; }
const OverlayControl *overlay_game_controls(int *n) { *n = 3; return kControls; }
const char *const *overlay_game_about(void) { return nullptr; }
void overlay_host_quit(void) {}
void overlay_host_fullscreen(int) {}
static std::string g_cursor;                                // the host's cursor calls, in order: "0" hide, "1" show
void overlay_host_cursor(int shown) { g_cursor += shown ? "1" : "0"; }
}

static SDL_Event window_event(Uint8 what) {
  SDL_Event e;
  std::memset(&e, 0, sizeof e);
  e.type = SDL_WINDOWEVENT;
  e.window.event = what;
  return e;
}

static SDL_Event key(SDL_Scancode sc, SDL_Keycode sym, bool down) {
  SDL_Event e;
  std::memset(&e, 0, sizeof e);
  e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
  e.key.keysym.scancode = sc;
  e.key.keysym.sym = sym;
  return e;
}

int main() {
  char tmpl[] = "/tmp/sdl2_key_test_XXXXXX";
  if (!mkdtemp(tmpl)) return 2;
  setenv("HOME", tmpl, 1);
  core_load();
  core_init(0);
  overlay_set_dead_zone(0);
  ConsoleValue v[PS_COUNT];
  int n = PS_COUNT;

  CHECK(std::string(SDL_GetScancodeName(SDL_SCANCODE_W)) == "W" && std::string(SDL_GetScancodeName(SDL_SCANCODE_RETURN)) == "Return");
  SDL_Event e = key(SDL_SCANCODE_W, SDLK_z, true);       // AZERTY: the physical W key types Z
  overlay_sdl_event(&e);
  CHECK(overlay_input_read(v) == n && v[PS_R2].down && v[PS_R2].value == 255);
  e = key(SDL_SCANCODE_W, SDLK_z, false);
  overlay_sdl_event(&e);
  CHECK(overlay_input_read(v) == n && !v[PS_R2].down);

  e = key(SDL_SCANCODE_Z, SDLK_w, true);                 // a key that types W elsewhere is not W: Z is unbound
  overlay_sdl_event(&e);
  CHECK(overlay_input_read(v) == n && !v[PS_R2].down);
  e = key(SDL_SCANCODE_Z, SDLK_w, false);
  overlay_sdl_event(&e);

  e = key(SDL_SCANCODE_A, SDLK_q, true);                 // the physical A key is the negative steer key
  overlay_sdl_event(&e);
  CHECK(overlay_input_read(v) == n && v[PS_LSTICK_X].down && v[PS_LSTICK_X].axis < 0);
  e = key(SDL_SCANCODE_A, SDLK_q, false);
  overlay_sdl_event(&e);

  e = key(SDL_SCANCODE_KP_ENTER, SDLK_KP_ENTER, true);   // a list: either key presses Accept
  overlay_sdl_event(&e);
  CHECK(overlay_input_read(v) == n && v[PS_CROSS].down);
  // the pointer: hidden at the first tick (a still mouse too), shown with the menu, hidden on close; hidden again
  // when the window gains focus or changes size (Cmd+Tab back, full screen, a resolution change), never twice for nothing
  e = key(SDL_SCANCODE_KP_ENTER, SDLK_KP_ENTER, false);
  overlay_sdl_event(&e);
  overlay_main_tick();
  CHECK(g_cursor == "0");
  overlay_main_tick();
  CHECK(g_cursor == "0");
  menu_open();
  overlay_main_tick();
  CHECK(g_cursor == "01");
  e = window_event(SDL_WINDOWEVENT_FOCUS_GAINED);           // with the menu open the pointer stays
  overlay_sdl_event(&e);
  overlay_main_tick();
  CHECK(g_cursor == "01");
  menu_close();
  overlay_main_tick();
  CHECK(g_cursor == "010");
  e = window_event(SDL_WINDOWEVENT_FOCUS_GAINED);
  overlay_sdl_event(&e);
  overlay_main_tick();
  CHECK(g_cursor == "0100");
  e = window_event(SDL_WINDOWEVENT_SIZE_CHANGED);
  overlay_sdl_event(&e);
  overlay_main_tick();
  overlay_main_tick();
  CHECK(g_cursor == "01000");
  CHECK(!cursor_shown());

  std::string c = std::string("rm -rf '") + tmpl + "'";
  if (system(c.c_str())) {}
  return TEST_RESULT();
}
