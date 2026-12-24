<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The porting kit authors -->
# overlay/: the settings overlay

One in-game settings menu, the same code and layout in every port, drawn over the game's frame. Our own code (MIT),
drawn through Dear ImGui's draw list. The spec is [docs/settings-overlay.md](../../../docs/settings-overlay.md); the
rules (what the player gets) are in [docs/principles.md](../../../docs/principles.md#2-overlay-menu).

## Files

| Path | What it is |
|---|---|
| `overlay.h` | Host API (C): load, init, SDL event, main tick, present, input block, game jobs, requests, host hooks |
| `overlay_options.h` | The game table: `OverlayRow`, `OverlayGameInfo`, `OverlayControl`, section and pad enums |
| `example_options.cpp` | The model table, "Sample Racer (PS2)": a row of every kind (keyed, game-owned, action, dynamic, restart, tweak) |
| `core/overlay_core.{h,cpp}` | State, focus, navigation, key repeat, values, `settings.ini`, `paths.ini`, test script, input block, job and request queues. No SDL, no GPU, no ImGui |
| `core/resolution_scale.{h,cpp}` | Resolution Scale help: each step's size and tier, the picture's lines on the display, the best step. Pure |
| `core/draw.h` | Our small draw API (rect, round rect, line, circle, triangle, text, clip) |
| `core/overlay_draw.cpp` | Layout and drawing of the whole menu, the controller and keyboard diagrams, and the click targets |
| `core/draw_imgui.cpp` | The draw API on `ImDrawList` and the font atlas (Roboto, compiled in). The only file that draws through ImGui |
| `input/input_map.{h,cpp}`, `input/consoles.cpp` | Pad (by position) and keys to the source console's controls; `input_map_read()` |
| `sdl/overlay_sdl3.cpp`, `sdl/overlay_sdl2.cpp` | SDL events and gamepad state to core input. Build one. `sdl_common.h` is shared |
| `metal/overlay_metal.mm`, `vulkan/overlay_vulkan.cpp` | Render on the frame before present, and write the BMP shot. Build one |
| `overlay.cmake` | Picks `OVERLAY_BACKEND` (`metal`/`vulkan`) and `OVERLAY_SDL` (`2`/`3`), compiles the font in, adds the test targets |
| `third_party/imgui`, `fonts/` | Dear ImGui (MIT) and Roboto (Apache-2.0), untouched, one version across ports |
| `tests/` | Headless tests and `compile_check.sh` |

## Wiring a port (spec section 10)

1. `overlay/` comes with the kit's layers (`tools/kit_sync.py pull <port> --layers ...` in the kit): `common` has the Metal
   backend and the SDL2 adapter, `vulkan` adds the Vulkan backend and the SDL3 adapter. Never edit or delete a file of it
   in a port: `kit.lock` tracks them. The build compiles only the backend and adapter it names (step 3).
2. Write `<game>_options.cpp` from `example_options.cpp`: the game info, the controls list (function and default key per
   console control) and the rows. Every visible row needs its three help parts and a proof (`docs/settings-audit.md`).
3. CMake, in the runtime's `CMakeLists.txt`:
   ```cmake
   set(OVERLAY_BACKEND vulkan)                       # or metal (the common layer alone: metal)
   set(OVERLAY_SDL 3)                                # or 2 (the common layer alone: 2)
   set(OVERLAY_TARGET my_game)
   set(OVERLAY_OPTIONS_SRC src/my_game_options.cpp)
   include(overlay/overlay.cmake)                    # also sets OVERLAY_SOURCES for the installer's build list
   target_compile_definitions(my_game PRIVATE OVERLAY_PREFIX="GAME")   # <PREFIX>; without it the variables are PORT_*
   ```
   Link SDL, and for Vulkan put the Vulkan headers on the include path.
4. Host code:
   - `overlay_settings_load()` before the window and the runtime (reads `settings.ini`, sets the environment variables);
   - `overlay_init(window)` after the window exists;
   - `overlay_sdl_event(&e)` for every SDL event first; skip the event when it returns 1;
   - `overlay_main_tick()` every main-loop pass;
   - `overlay_present_metal(cmd, texture)` or `overlay_present_vulkan(...)` before present;
   - `overlay_drain_game_jobs()` at the game thread's frame boundary;
   - build the pad report from `overlay_input_read_game(port, out)` (it is neutral while the menu has the input), or check
     `overlay_input_blocked()` yourself;
   - provide `overlay_host_quit()` and `overlay_host_fullscreen(int)`; provide `overlay_host_pause(int)` if the port can
     pause (else About says the game keeps running); `overlay_host_open_folder` has a default.
5. Add the "Settings... (F1)" app menu item with Cmd+, (send the key to `overlay_sdl_event`).
6. Metal shots need `framebufferOnly = NO` on the layer. Vulkan shots need `TRANSFER_SRC` usage on the swapchain.

The player folder is `~/Library/Application Support/<title>/`, or `<PREFIX>_PLAYER_DIR`. `settings.ini` is in
`player/`; `paths.ini` (written by the installer) is read from the folder itself. `settings.ini` holds only what the
player chose that differs from the default (rows and key lists): an untouched row follows its default at each start,
also a default the game sets then (Resolution Scale: the display's best step); a choice set back to the default is
dropped; a variable set by hand wins for the run and is not stored.

## Testing it

```sh
tests/compile_check.sh                     # compiles everything with -Wall -Wextra -Werror, links each
                                           # backend with each SDL adapter, builds and runs the four tests
                                           # SDL2, SDL3 and the Vulkan headers are optional: a missing one is skipped
                                           # ("skipped: no X"); set SDL3_INCLUDE, SDL3_LIB, SDL2_INCLUDE, SDL2_LIB,
                                           # VULKAN_INCLUDE to say where they are
tests/cmake_version_check.sh               # OVERLAY_PORT_VERSION: a preset wins, else <project root>/VERSION, else dev
tests/sdl2_key_test.cpp                    # keys are scancodes, through the SDL2 adapter (needs SDL2)
cmake -DOVERLAY_BUILD_TESTS=ON ...         # the same tests through ctest (see overlay.cmake)
```

- `input_map_test`: every default position mapping, trigger scaling, pressure, dead zone, Y direction, key swap.
- `overlay_core_test`: navigation in every zone, hidden empty sections, values, restart tag, `settings.ini` round
  trip, environment wins at start, scripts, input block, key repeat timing (time is injected), exit box, mouse.
- `example_table_test`: the sample table follows the rules and the whole menu draws with it.
- `resolution_scale_test`: step sizes, tier names, the picture's lines on a display, the best step and the help text
  (the worked examples of the spec's Resolution Scale section).

Without a person, in a running port: `<PREFIX>_OVERLAY_SCRIPT="8:open,9:shot,10:down,11:shot"`,
`<PREFIX>_OVERLAY_PAD="2:south=1,3:south=0"`, `<PREFIX>_OVERLAY_SHOT=/tmp/shot_` (spec section 9).
