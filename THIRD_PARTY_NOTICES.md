# Third-party notices

Harry Potter Sorcerer's Stone for Mac (GPL-3.0-or-later, `LICENSE`) is built on the work below. The installer ships the license text of each project that has a license
file in `Contents/Resources/kit/licenses/`. nfsu1-sw and nfsu2-ios have none upstream, so there is nothing to ship
for them (see the table). Nothing of reUndr-ps5 is copied: only the public section digests were used, so there is
no text to ship for it either.

| Project | What it gives | Where | License |
|---|---|---|---|
| [nfsu1-sw](https://github.com/antoxa2584x/nfsu1-sw) by antoxa2584x | how the game is recompiled, and the lifter and runtime fixes in `engine/xboxrecomp`. The NFS Underground hooks (not in this repository), the seed notes and the guest kernel and timing code in `engine/xboxrecomp/src/kernel` and `src/platform` were rewritten here in 2026 and are MIT | `engine/` (at `d597e08f`), the kit | no license file upstream; what remains is used here under this project's GPL-3.0-or-later, with credit (see `NOTICE`) |
| [nfsu2-ios](https://github.com/myUdav4iik/nfsu2-ios) by myUdav4iik | generic engine changes applied to `engine/xboxrecomp` in 2026-11 (the NFS Underground port's `docs/PORTING.md`, sections 2 and 3), as far as they remain. Its Apple host and Metal renderer were replaced by our own in 2026-12 | `engine/xboxrecomp` (from `85d2cbf`), the kit's objects | no license file upstream; as above |
| [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) by sp00nz | the Xbox lifter (Python) and runtime: kernel (the case-insensitive path lookup in `kernel_path.c` is from `8f6c290c`), audio, input, USB (the OHCI model and pad; their two-pad, hotplug, bus-address, done-queue, macOS register-route and pad-script parts and `usb_pad_core`/`ohci_core` were written by this project in 2026-12, MIT), the pushbuffer executor (`nv2a_pb_exec.c`, `nv2a_pb_scan.c`, `nv2a_backend.h`; what other ports had added there was written again by this project in 2026-12, MIT, with the vertex-program interpreter `nv2a_vsh.c` and `nv2a_vtx.c`) | the kit's `lift/` and libraries | MIT |
| [xemu](https://github.com/xemu-project/xemu) | the APU (MCPX audio) and its type shim inside xboxrecomp | the kit's libraries (relinked on the player's Mac) | LGPL-2.1-or-later |
| [reUndr-ps5](https://github.com/bystritskiy/reUndr-ps5) by bystritskiy | the disc check by section digests (the reference values) | `mac/xbe_check.py` (written for this port) | MIT |
| [Dear ImGui](https://github.com/ocornut/imgui) 1.92.9 by Omar Cornut | the settings overlay's drawing, Metal backend | `overlay/third_party/imgui` | MIT |
| [nfsu1-android](https://github.com/cherepavel/nfsu1-android) by cherepavel | ideas behind the timer watchdog, R3 next song, the flip-retire read under the interrupt locks, the KeSetTimer race fix and the 16:9 race HUD (our hooks and the interrupt-hold, KeSetTimer and PulseEvent fixes in `engine/xboxrecomp` are written from scratch, from behaviour descriptions) | `engine/xboxrecomp/src/kernel` | GPL-3.0-or-later (as stated in their README) |
| [HP-PS-Xbox-Recomp](https://github.com/MiddleDucky/HP-PS-Xbox-Recomp) by MiddleDucky | facts about this game (addresses, hidden-function entries, the controller, the save signing, the logo movies); no code since 0.2.0 | `games/hp1/seed_functions.json` (addresses), `games/hp1/` (written for this port) | MIT (no text shipped: nothing copied) |
| [Roboto](https://fonts.google.com/specimen/Roboto) Medium | the settings overlay's font, compiled in | `overlay/fonts` | Apache-2.0 |
| [Capstone](https://github.com/capstone-engine/capstone) | the x86 disassembler the lifter uses | the kit's `py/capstone` | BSD-3-Clause |
| [SDL3](https://github.com/libsdl-org/SDL) 3.4.16 | window, input, gamepads, sound | `libSDL3.dylib` | Zlib |
| [sdl2-compat](https://github.com/libsdl-org/sdl2-compat) 2.32.74 | SDL2's API on SDL3 (the runtime is written against SDL2) | `libSDL2-2.0.0.dylib` | Zlib |
