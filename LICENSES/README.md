# Licenses

One license text per dependency, named `<License>-<Project>.txt`. The installer copies this folder into the kit
(`Contents/Resources/kit/licenses/`), so whoever has the installer has every text. When a dependency is added, add its text
here and a row to `THIRD_PARTY_NOTICES.md`; when one is removed, remove both.

| File | For | Used by |
|---|---|---|
| `MIT-imgui.txt` | Dear ImGui by Omar Cornut | the settings menu (`overlay/third_party/imgui`) |
| `MIT-stb.txt` | stb by Sean Barrett, inside Dear ImGui | the settings menu (`overlay/third_party/imgui`) |
| `MIT-proggy.txt` | the fonts ProggyClean and ProggyForever by Tristan Grimmer and Disco Hello, inside Dear ImGui | the settings menu (`overlay/third_party/imgui`) |
| `Apache-2.0-Roboto.txt` | Roboto Medium, the build shipped in Dear ImGui's [`misc/fonts`](https://github.com/ocornut/imgui/tree/master/misc/fonts) (Apache License 2.0; `overlay/fonts/LICENSE-Apache-2.0.txt` is the same text) | the settings menu's font |
| `MIT.txt` | the porting kit's own code (MIT) | `installer/`, `overlay/` and every file headed `SPDX-License-Identifier: MIT` |
| `MIT-xboxrecomp.txt`, `NOTICE-xboxrecomp.txt` | xboxrecomp by sp00nz | the lifter and runtime, `engine/xboxrecomp` |
| `LGPL-2.1-xemu.txt` | xemu's APU and its type shim inside xboxrecomp | `engine/xboxrecomp/src/apu` |
| `BSD-capstone.txt` | Capstone | the lifter's disassembler, in the installer's kit |
