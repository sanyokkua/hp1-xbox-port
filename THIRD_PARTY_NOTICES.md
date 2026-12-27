# Third-party notices

Harry Potter Sorcerer's Stone for Mac (MIT, `LICENSE`) is built on the work below. The installer ships each one's license text in
`Contents/Resources/kit/licenses/`. One license text per dependency is in `LICENSES/` (see `LICENSES/README.md`).

| Project | What it gives | Where | License |
|---|---|---|---|
| [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) by sp00nz | the Xbox lifter (Python) and runtime: kernel, audio, input, graphics commands | `engine/xboxrecomp`; the kit's lifter and objects | MIT (`LICENSES/MIT-xboxrecomp.txt`, `LICENSES/NOTICE-xboxrecomp.txt`) |
| [xemu](https://github.com/xemu-project/xemu) | the APU (MCPX sound) and its type shim inside xboxrecomp; the shim `apu_shim.h` is (c) 2026 Burnout 3 Static Recompilation Project, based on xemu | `engine/xboxrecomp/src/apu`, `engine/xboxrecomp/src/nv2a/qemu_shim.h`; the kit's objects, linked on the player's Mac | LGPL-2.1-or-later (`LICENSES/LGPL-2.1-xemu.txt`) |
| [Capstone](https://github.com/capstone-engine/capstone) 5 | the lifter's x86 disassembler | `tools/kit.py` puts it into the installer's kit (`py/capstone`) | BSD-3-Clause (`LICENSES/BSD-capstone.txt`) |
| [Dear ImGui](https://github.com/ocornut/imgui) 1.92.9 by Omar Cornut | the overlay's drawing layer: draw list, font atlas, Metal backend. It holds [stb](https://github.com/nothings/stb) by Sean Barrett and the Proggy fonts by Tristan Grimmer and Disco Hello (MIT) | `overlay/third_party/imgui` | MIT (`LICENSES/MIT-imgui.txt`, `LICENSES/MIT-stb.txt`, `LICENSES/MIT-proggy.txt`) |
| [Roboto](https://fonts.google.com/specimen/Roboto) Medium, the copy shipped in Dear ImGui's [`misc/fonts`](https://github.com/ocornut/imgui/tree/master/misc/fonts) (byte-identical) | the settings menu's font, compiled in | `overlay/fonts` | Apache-2.0 (`LICENSES/Apache-2.0-Roboto.txt`) |
| [SDL3](https://github.com/libsdl-org/SDL) 3.4.16 | window, input, gamepads, sound | `tools/build_deps.sh` builds it; `libSDL3.0.dylib` in the app | Zlib (`licenses/SDL3/LICENSE.txt` in the installer's kit) |
| [sdl2-compat](https://github.com/libsdl-org/sdl2-compat) 2.32.74 | SDL2's API on SDL3 (the runtime is written against SDL2) | `tools/build_deps.sh` builds it; `libSDL2-2.0.0.dylib` in the app | Zlib |
