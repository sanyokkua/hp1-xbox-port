// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
//
// What a host provides, so that compile_check.sh can link each backend and SDL adapter together. It is never run.
#include "../overlay.h"

extern "C" {
void overlay_host_quit(void) {}
void overlay_host_fullscreen(int) {}
}

int main() {
  overlay_settings_load();
  overlay_drain_game_jobs();
  return overlay_input_blocked();
}
