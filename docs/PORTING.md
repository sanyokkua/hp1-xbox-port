# How the port was made

A log of the steps, the decisions and what went wrong. It follows the NFS Underground ports
([nfsu2-xbox-port](https://github.com/sanyokkua/nfsu2-xbox-port), [nfsu-xbox-port](https://github.com/sanyokkua/nfsu-xbox-port)),
which were made first with the same engine; this file says where Harry Potter differs. A PS2 port of the same game was tried
before this one; its recompiler's instruction bugs (sticks, floors, timing) made the Xbox version, on a proven stack, the better
path.

## Sources (pinned)

| What | Where | Pin |
|---|---|---|
| Engine, overlay menu, installer | [sanyokkua/nfsu2-xbox-port](https://github.com/sanyokkua/nfsu2-xbox-port) | `d23c105` (v0.1.0): xboxrecomp, nfsu2-sw and nfsu2-ios (`85d2cbf`), NFSU2Deadware's patches |
| This game's facts | [MiddleDucky/HP-PS-Xbox-Recomp](https://github.com/MiddleDucky/HP-PS-Xbox-Recomp) (MIT, Windows, D3D8 on D3D12) | `f475af9c` |
| Disc | Xbox USA, `default.xbe` title `0x45410037`, XDK 5659, entry `0x153DD1`, `.text` 1,570,612 bytes | section digests in `mac/xbe_check.py` |

HP-PS-Xbox-Recomp plays the game from start to finish on Windows. Its hand-written addresses are for the **European** executable:
in the library sections after `.text` (D3D, DSOUND, XPP, data) the USA address is the European one + 0x20; `.text` functions
shift by -0x5E0..+0x8E0, so they were matched by bytes.

**0.2.0 (2026-12-19):** the engine, installer and tools are the FlatOut port's tree (`d0f4f3a`, which came from the NFS
Underground port); the table above is the 0.1.x base. The old `engine/src/recomp_manual.c` (nfsu2-sw's XDK hooks, HP-PS-Xbox-Recomp's
controller and logo-skip code, our traces and tweaks) and `engine/src/apple/apple_game_state.*` were removed in `d53eb9d`;
`games/hp1/` was written from a fact sheet (addresses, behaviour), without code, and checked with the clean-room name gate. HP-PS is
credited for facts only (NOTICE).

## 1. The disc

- An XISO (partition at 0): `default.xbe` (3.2 MB), 75 `.hog` archives, 18 `.xmv` movies, `disk.txt`; 1.8 GB.
- As on the NFS Underground disc, the image's `.text` doesn't match its own stored digest (a media patch by the tool that made
  the image), so the check compares the title, each section's size and stored digest, and every other section's data
  (`mac/xbe_check.py`, 13 sections).

## 2. Lift, build, the XDK glue

- **Lift:** the NFS Underground 2 port's `regen.sh` with HP1's executable: 59 s, about 6,000 functions, 27 C files. The XDK
  functions the engine hooks (memmove, `D3D_BlockOnTime`, the vblank and PGRAPH interrupt handlers, the DSOUND DSP post, the
  AC'97 reset) were found in HP1's executable by masked byte signatures of the same functions in the NFSU1 and NFSU2 executables
  (`tools/sigmatch.py`; both agreed, each hit unique). Linked the first time.
- **NFSU2-only parts removed** from the engine: the Switch and iOS hosts, the VP6 movie player (HP1 decodes its own XMV movies),
  the HUD mover, the network card, the text patch, the texture and prompt packs.

## 3. Bring-up, in the order the bugs appeared

Each was a black screen, a hang or a crash.

1. **Cutscene stuck on its loading screen:** the loader built every path as `\Device\CdRom0\(null)a001_0001.banr`. XAPI keeps a
   per-thread table keyed by the thread id; the runtime gave every thread one shared thread object and no id. Now each thread has
   its own object and id (`xbox_memory_layout.c`, `kernel_bridge.c`).
2. **Black cutscene after loading:** `fucompi; lahf; test ah, 0x44; jp` picks "draw the scene or black". The lifter built `lahf`
   only after SSE compares. Now x87 compares set the flags `lahf` reads.
3. **Menu invisible:** its per-frame callback sits right after a jump table, which the disassembler read as code, so the
   function was missing (`[ICALL] Failed to resolve VA 0x00023BD0` every frame). Seeded (`engine/config/seed_functions.json`).
   Later crashes of the same kind (Ollivanders, the Flipendo scene) were fixed the same way; one bad seed in the middle of an
   instruction cut a function in two and blacked out the Hogwarts arrival for 90 s: check every seed is an instruction start.
4. **The controller never opened:** (0.1.x) replaced XAPI's XInput with HP-PS-Xbox-Recomp's direct design, fed from the runtime's pad
   report (so the keyboard, scripted input and the menu's neutral pad still apply). Rumble completes at once: the game waited
   forever the first time Harry was hit.
5. **White walls, then black rooms:** the Metal renderer had no fixed-function lighting (the NFS games use vertex programs).
   Added the chip's lighting per vertex, and the emission from the vertex colour for HP1's pre-lit rooms.
6. **Black Remembrall, hint boxes and save screens:** the game drew them, but the renderer rebuilt and cleared the screen surface
   mid-frame (the 3D scene and the UI came with different clip widths). Now a surface is reused or grown with its pixels kept.
7. **Tiled shadows, then mirrored ones:** HP1 projects character shadows with texture-coordinate generation and a texture
   matrix, which the renderer passed through as plain coordinates (a copy of the shadow on every floor plank). Both are in the
   vertex shader now; behind the projector (q <= 0) the lookup falls outside the texture, so no mirrored wedges.
8. **The kernel import scan overwrote code:** the scan before the import table took the XPP section's bytes for 7 imports. Only
   ordinals below 512 now: 110 of 110 imports bridged.
9. **x87 80-bit operands (2026-11-23, from the Chamber of Secrets port):** `fld xword ptr [m80]` was lifted as a 4-byte
   float and `fstp m80` as a no-op. The CRT's asin/acos load π/2 that way for |x| = 1 (≈ 0 instead), which in CoS turned
   Harry 90° when the stick pointed straight along an axis. The lifter now emits `recomp_ld_f80` / `recomp_st_f80`
   (`recomp_types.h`), with a unit test; in HP1 21 loads and 4 stores changed (`/* fld tbyte */`, `/* fstp tbyte */`).
   Relift, build and `tools/smoke.sh` pass.

10. **Engine fixes from the Chamber of Secrets port (2026-11-23, released in 0.1.2):** From `hpcos-xbox-port` (its notes:
   XBOX360_PORTING_NOTES.md section 14), commits a324956, e448ada, 84cc945, 582dc61, 0013c4f, 8e7050a:
   - **Texture border colour in the shader** (CoS `ca756e0`): border addressing (mode 4) samples clamp-to-edge and the
     fragment shader returns the stage's `SET_TEXTURE_BORDER_COLOR` outside [0, 1] (`nv2a_samp`, `Nv2aMslFs.bc/bm`). A
     `[metal] border addressing` line names each stage and colour a title uses. Checked: New Game to Ollivanders and walking
     there, and `HP1_START_LEVEL=20` (Hogwarts, Harry on the floor): no stage with border addressing in these scenes; the
     frames before and after match (differences only where the run's timing differed). The old sampler gave opaque white or
     black for border colours with alpha >= 0x80, which the shader now returns exactly.
   - **LB = White, RB = Black** and the **press latch** (CoS `dcc5179`, `12f88fc`): the bumpers were swapped in
     `xinput_device.c` in every port of this engine; the keyboard keeps Q = White, E = Black (`apple_keyboard.c`). Presses
     are latched from SDL's controller events between two reads (`RECOMP_PAD_LATCH=0` off) and held for
     `RECOMP_PAD_MIN_READS` reads (default 2). `RECOMP_PAD_SCRIPT` does not go through SDL events, so scripted runs do not
     exercise the latch; needs a pad in a play test.
   - **Runtime** (CoS `dcc5179`, `f38f328`, `cf6d9c2`): the handle table under a spinlock; a read on a handle closed within
     2 s returns `STATUS_END_OF_FILE`; `NtSetEvent` waits (2 ms at most) until the waiter it releases has queued for the
     guest lock (`RECOMP_WAKE_HANDOFF=0` off, `RECOMP_EVT_TRACE=1`).
   - **No feedback copy** for a render target bound on a stage no combiner reads (CoS `9178756`, `nv2a_psh_reads_tex`).
   - **Not ported:** HP1 sets neither CONTROL0 bit 16 nor the fog unit in the scenes run, so the W-buffer depth, the AO's
     linear mode and the fog unit are not ported. The InsertCallback latch hold is not needed: this tree has no clear-value
     latch (only CoS's XDK 5028 calls back through it). Viewport constants 58/59 from `SET_VIEWPORT_*`: this XDK writes the
     constants itself. The worker wait, loader callbacks, file-cache hold, DirectSound address tag, 2D tile seams, cutscene
     skip and left-stick range are CoS's own code or tuning.
   - Verified: `cmake --build build/release`; `tools/smoke.sh` OK; the Metal shader test (408 shader pairs, 8 recorded by
     the run, 0 failures); frame throughput as before. The runtime's own unit tests (`engine/xboxrecomp/tests/kernel_*`)
     need `pkg-config`, not installed on this Mac: not run.

11. **Runtime lifetime fixes and the stub check** (CoS `58773a1`, `33a2b93`, the check from `6ce58e0`, 2026-11-24):
    - A skipped wild indirect call pops only the return address when the call site is followed by `add esp, N`
      (`recomp_icall_skip_esp`, all four `RECOMP_ICALL_SAFE*` failure paths); before, esp ended N bytes high.
    - Timers signal inside `g_timer_lock` and before the DPC; `KeSetTimer` resets inside the lock; 256 slots, a log when
      full. Handle tokens are handed out next-fit (65536 slots) on top of this tree's locked table (`84cc945`): a late
      read on a closed token now finds no handle instead of the next file. A Ke shadow whose memory reads as the guest's
      own event/semaphore is dropped; KeInitializeEvent/Mutant/Semaphore insert the shadow after the header.
    - Win32 objects: `obj_get` takes a reference; open handles counted apart from references; `CloseHandle` drops one
      handle once; `DuplicateHandle` adds one; registry 262144 slots with a log. NtReadFile/NtWriteFile hold the fd
      (`w32_handle_get_fd`/`w32_handle_put`) and use `pread`/`pwrite` at an offset. The heap refuses sizes larger than
      itself. Not ported: CoS's factory region (0x104), spawner guard, entity diagnostics.
    - **Stub check:** `tools/stubcheck.py` (`.text` range read from the XBE) classes every stub in
      `recomp_stubs_unresolved.c`; `tools/relift.sh` (new here: regen + check + build) fails on real code. HP1 had
      **26 of 40 stubs** at real instruction starts; 3 more are data (a 0x08-byte table in `.text`, a D3DX table) reached
      only from misdecodes, listed with a note in `engine/config/stub_not_code.json`. Real ones included shared exits
      (0x14DA67 `pop edi; pop esi; ret`, and `ret` at 0xC6540, 0x189478), the CoS freeze class. 38 seeds in 3 rounds
      (each split turns jumps across it into new stubs: epilogues at 0x80525, 0x104641, 0x105221, 0x10D914, 0x10F281);
      now 17 stubs, 0 real. Seeds added with `tools/addseed.py`.
    - Verified: relift + build; `tools/smoke.sh` OK (75 s); a 150 s scripted New Game (`build/script_floor.txt`) into
     Diagon Alley (hpm01) with clean exit and no wild calls, in a throwaway HOME.

12. **Pad hotplug abort** (CoS `e64d110`, 2026-11-24): the app aborted in `SDL_NumJoysticks` (`pointer being freed was not
    allocated`) when a controller disconnected: `xbox_InputGetState` -> `xbox_InputInit` rescanned on the game's thread while
    sdl2-compat refreshed the same unlocked pad list on the main thread. `xbox_input_rescan()` now opens and closes pads on
    the main thread (at start and on JOYDEVICEADDED/REMOVED, `apple_main.c`); the game's thread reads them under `g_pad_lock`
    and no longer calls `SDL_GameControllerUpdate`; rumble takes the lock. Stress switch `NFSU2_PAD_HOTPLUG_TEST=<ms>`
    attaches and detaches a virtual pad. Verified: `tools/smoke.sh` OK; `NFSU2_PAD_HOTPLUG_TEST=37 tools/smoke.sh 120`
    OK (about 1,600 cycles, no abort).

## 3a. Backports from the PoA port (2026-11-24, released in 0.1.3)

- Disasm `_prune_data_call_targets`: relift with it, `functions.json` identical (6082 starts, same 17 stubs): no start dropped
  or added. Disasm tests: 62 passed.
- Kernel: `XC_FACTORY_AV_REGION` (0x103) = 0x00400100. This build is fixed to the NTSC-US disc (`region_profile.h`), so there is
  no region to pick. `XC_FACTORY_GAME_REGION` (0x104) is still unanswered here (PoA and CoS answer 1); not changed, no symptom.
- `tools/stubcheck.py` range: `.text` plus D3D, XGRPH, DSOUND, XMV, D3DX, XPP (raw data only). 17 stubs, 0 real code: nothing to seed.
- `tools/smoke.sh 75`: OK, 5 frames, last mean 50.

## 3b. Second backport round from the PoA port (2026-11-24)

- **MSL 3.0** (`nv2a_metal.m`, log `shader language 3.0`): `tools/smoke.sh 75` in a fresh HOME, before vs after: program
  compiles 204 / 179 / 126 / 747 ms -> 60 / 43 / 42 / 184 ms (first-seen shaders at frames 4, 205, 501, 505); no `shader failed`;
  the same cutscene scene renders alike. The rest of the 50+ ms `[hitch]` lines are not shader compiles (loading, 0 programs).
- **`tools/immscan.py`**: 903 immediate refs to code, none at a non-function start after padding. 0 hits, as the earlier scan.
- **Learned stick range: not applicable.** This port never had `stick_range` (no fixed 0.65): only the radial dead zone
  (`STICK_DEADZONE`) on both sticks, so walking is not squeezed. Not ported.

## 3c. Executor fixed-function batches (PoA round 3, 2026-11-25)

PoA's fix to `nv2a_pb_exec.c` (`batch_is_ffp` no longer excludes inline batches; `prim_min_vertices`; SET_VERTEX_DATA4F(3)
diffuse) applied. A/B: the same scripted route on one binary with the new rule and with `RECOMP_INLINE_FF=0`, throwaway
HOME and a clone of the game folder, frame dumps every 200-250 frames, 160 s and 245 s runs: logos, title menu, language
screen, Diagon Alley arrival cuts, Ollivanders (cut and wand room), then free play with the HUD and the Remembrall hint box.
A temporary counter logged every inline/immediate batch and every batch of fewer than 3 vertices reaching the rasteriser:
**0 in both runs (about 400 s of play)**, so the new rule never ran and the frames match (differences are only cutscene timing
between runs; the later gameplay frames differ by under 1 % of sampled pixels). Not reached: the pause screen, the barrel
room (free movement in Diagon Alley), so the open "barrel shadow strips" issue is unchanged and unexplained here. The
change is kept because PoA validated it against xemu and nothing here uses the path; if a scene ever draws wrong,
`RECOMP_INLINE_FF=0` is the quick test.

## 3d. Metal fixes from the PoA port (round 4, 2026-11-25)

Three fixes in `nv2a_metal.m` / `nv2a_metal_msl.c`, one commit each; the PoA-only skin second-layer matcher is not taken.
Route: the 160 s scripted New Game to Ollivanders (`build/script_floor.txt` plus presses), throwaway HOME, frame dumps every
200 frames, each switch on and off. Runs differ in cutscene timing, so frames are compared where the scene is static.
- **P8 hash** (`bytes_hash_all`): no P8 texture changed in the route (`RECOMP_TEX_CHANGES=1`: 249 changes, all format 0x24),
  so nothing to compare; HP1 has no P8 subtitle canvas that we know of. Harmless and cheap (one pass over w*h bytes per P8
  texture lookup).
- **Polygon offset slope** x target scale: used in the route (`[mtl] polygon offset in use (scale -0.250 -> -0.500; target scale
  2.00)`). Frames with it and with `RECOMP_MTL_ZSLOPE=0` show no visible difference (the wand room differs only by moving
  wands). The barrel room was not reached, so the "barrel shadow strips" issue is still not tested against it.
- **Texgen maps**: no draw in the route uses 0x8511/0x8512/0x2402 (no `[mtl] texgen map mode` line), no shader failed, frames
  match with `RECOMP_MTL_TEXGEN_MAPS=0`. HP1 never logged a "not generated" warning, so this was never visible here.

## 3e. NV2A renderer fixes from the PoA port (round 5, 2026-11-25)

From the PoA port's xemu audit; one commit per fix, each with an off switch. Route: the 100 s scripted run (start, A presses,
sticks), throwaway HOME, frame dumps every 300 frames, each switch off in turn plus two baseline runs (frames differ by
cutscene timing, so pixel diffs are noise; the frames were compared by eye).
- **Depth clamp per pixel** (`RECOMP_MTL_ZCLAMP_PIXEL=0`) and **clip-range cull** (`RECOMP_MTL_ZCULL=0`): used all the time here:
  `ZMIN_MAX_CONTROL` is 1 (CULL), clip range 0..0xFFFFFF, and 3800 draws per route have vertices in front of the near plane
  (26300 draw hits; the big floors and walls). No missing or bent geometry in any frame; Diagon Alley, Ollivanders and the cuts
  look the same with each switch off. The W-buffer (CONTROL0 bit 16) is not emulated here, so the cull is skipped when it is set.
- **Stencil op 0 = ZERO**: HP1 never enables the stencil test in the route (no `st` field in 466k draw-log lines): no effect.
- **Alpha test rounding** (`RECOMP_ATEST_ROUND=0`): in `gl_psh.c`, shared by the MSL path; frames the same by eye.
- **No normal flip in lighting** (`RECOMP_FF_FLIP_NORMALS=1`): 435k of 466k draws are lit; character and room lighting look the
  same with and without the flip in the frames checked. Default off, as in PoA.
- Draw log: `[dl]` shows `zmm`/`clip`/`st`; `RECOMP_MTL_ZCLAMP_LOG=1` lists draws with vertices before the near or past the far plane.
- Not taken: PoA's `RECOMP_DL_ATTRS`, `RECOMP_MTL_SKIP_TEX`, `RECOMP_GL_DUMP_SURF` debug aids and the extra `[dlt]` texgen output.

## 3f. Renderer fixes from the GoF port (2026-11-26, released in 0.1.4)

- **Linear textures hashed in full** (GoF `8acec1d`): HP1's XMV movies are 640x480 YUY2 (format 0x24) linear textures in four
  rotating buffers. A dev log per buffer compared the sampled hash with a full one: the sample missed 1 of 192 frame changes
  in the logos and 2 of 1931 in the 60 s intro (`frontend.xmv`); each miss shows that buffer's frame from four frames
  earlier. No freezes like GoF's (0.2 s screenshots: no repeated frames inside a movie). Cost: one pass over 600 KB a frame.
- **`present()` lays the frame out in the drawable's own size** (GoF `c5131c0`): the same code here; only visible on a real
  display going full screen.
- Not taken: the `gof-backports` branch (lifter, disassembler, kernel timers, tools). HP1 imports neither `NtCreateTimer` nor
  `NtSetTimerEx`; its generated code has no untranslated SSE instruction; the new `stubcheck.py` stops `relift.sh` at
  `0x187664` and the audit (`PORTING_DOCS/archive/gof-backport-audit-2026-11-25/hp1_*`) shows its old seeds stand in for the
  missing alias handling, so the lift would need re-seeding and a full replay for no symptom seen here.
- Verified: `tools/smoke.sh` OK; a 165 s scripted New Game (`build/script_floor.txt` plus presses) through the logos and the
  intro into Ollivanders, no `[ICALL] Failed`, clean exit.

## 3g. Overlay audit (2026-11-28)

Every row of the settings overlay, proven in the running game (dev build, M1 Pro, 2560x1440 window unless noted), in a
throwaway HOME and game copy. Rows were changed live with `NFSU2_OVERLAY_SCRIPT` (open, next, down, left/right, shot) or
set at launch (`settings.ini` written before the run, or the env var). Most shots are from Hogwarts (`HP1_START_LEVEL=20`)
with the game's pause menu up, so the scene stands still under the overlay; numbers are luma, "edge" (mean |dx| of green)
and per-cell |diff| of the presented frame (`NFSU2_OVERLAY_SHOT`). Sound from `RECOMP_AUDIO_DUMP` (after the volume stage).

| Row | How proven | Evidence | Verdict |
|---|---|---|---|
| Display | live Window -> Full Screen -> Window | `[metal] drawable 3456x2234` after Full Screen, `3456x2104` after Window (from 2560x1440) | works |
| Resolution Scale | live 3x -> 2x -> 3x | `[MTL] rendering at 2x`, then `3x`; shot differs from the one before (strip PSNR 29.8 dB vs 35 dB between two unchanged shots) | works |
| Picture | A/B at launch, opening cutscene at 30 s | Fit: 4:3 with bars at the sides; Fill: stretched over the window. **Was wrong:** Fit showed the 4:3 picture stretched to 16:9 (below) | fixed, works |
| Frame Rate | A/B at launch (`HP1_FPS` title vs 60), `RECOMP_FPS_LOG=1` | Original already 59.6-60.1 fps in the front end, the intro cutscenes, the pause menu and walking in Hogwarts; at "60" the same, and the interval rewrite (`[fps] flip interval N -> 1`) never fired: the title asks for every vblank | **hidden** (did nothing) |
| Anti-Aliasing | live On/Off x3, paused | left strip edge 0.141 (On) / 0.142 (Off), lower part 0.158 / 0.160, the same in all three pairs; unchanged shots identical | works (small at 3x) |
| Anisotropic Filtering | live 16x/Off x2 closed-menu shots, at 3x and at 1x | 3x: floor and walls unchanged (most of the room's textures, 512x512, have no mipmaps, and 3x is magnified); 1x: angled walls change by 0.1-0.5 levels per cell, same-setting shots do not | works on mipmapped textures only; help text now says so |
| Effects | live Bloom -> Bloom + AO -> Off, x2 | `[post] ... ambient occlusion on, bloom 0.35` / `off, bloom 0.00`; lower-strip luma 24.84 (Bloom) -> 22.30 (AO) -> 24.46 (Off), repeatable | works |
| Gamma | live Original/Modern/Warm x2 | `[post] gamma modern` / `warm`; strip luma 27.39 / 31.44 / 23.17, repeatable to 0.03 | works |
| Master Volume | live 100 -> 0 -> 100 % in the intro cutscene | output RMS 400-1100 before, 0 from 29.0 to 32.5 s (at 0 %), back to 200-600 after | works |
| Vibration | `RECOMP_RUMBLE_TRACE=1` | the game sends its output report (`PAD1: rumble 0000 0000` at start), scaled by the row in `usb_gamepad_output`, then `SDL_GameControllerRumble`; no non-zero rumble reached by script (spells, walking) | proven to SDL; motors not tried |
| Keyboard as Controller | launch with no pad: default vs `NFSU2_KEYBOARD=0` | `[keyboard] on: ...` (virtual pad on port 0) vs no virtual pad | kept; keys into the game need a person |
| Skip Logo Movies | `HP1_SKIP_LOGOS=1` | `[movie] skipped movies/ea_english.thp`, `splashwb.thp (Skip Logo Movies)`, title 5 s after start | works |
| Skip Cutscenes | `HP1_SKIP_CUTSCENES=1`, New Game | `[cutscene] cut 1 skipped`, ..., `fast-forward`, `back to normal speed after 0.6 s` | works |
| Skip Save Messages | `HP1_FAST_SAVES=1`, New Game | `[save] storage message wait skipped (Skip Save Messages)` | works |
| Performance Overlay | live On, menu closed | box top left: `60` fps, `20` ms | works |
| Logs | live Open (a `logs/` folder next to the run's `player/`) | Finder opened the window "logs" | works |
| settings.ini | Anisotropic Filtering set to 8x, restart | file `aniso=8`; next start `[overlay] settings: ... aniso=8 ...` | works |

Found and fixed:
- **Picture Fit stretched the picture to 16:9.** The runtime answers a 16:9 TV by default (`RECOMP_WIDESCREEN`); HP1 ignores
  the flag and draws 4:3, so `present()` widened it a third (the subtitles visibly wider; the same frame with
  `RECOMP_WIDESCREEN=0` is 4:3 with bars). `engine/src/main.c` now defaults `RECOMP_WIDESCREEN=0`, as GoF (`630ab53`).
- **Frame Rate removed:** the row could not change anything (above). `HP1_FPS=60` stays as a test switch.
- **Anisotropic Filtering help** said "sharper floors and walls"; it now says textures with mipmaps, little change from 2x up.

## 3h. Crash after the Ollivanders cutscene (2026-11-29, released in 0.1.6)

The player's crash reports (0.1.5, twice in a row from a save in Diagon Alley): right after `cut\hpm04a.hog` the log shows
`[ICALL] Failed to resolve VA 0x00042082`, `KeBugCheck`, then SIGSEGV in `sub_0014D4F0` (the script interpreter).

- `0x42082` is one arm of a switch in `sub_00041D10` (`movzx ecx, byte [eax+0x421EC]; jmp [ecx*4+0x42180]`, 27 arms,
  one of them `0x41D34`, before the rest). Three stub-check seeds from 2026-11-24 (`0x41D48`, `0x41D5A`, `0x41DD3`) cut
  the function in pieces; the piece holding the jump started after `0x41D34`, and the lifter ends a table at the first
  arm outside its function, so it kept 11 arms. The other 16 went to `RECOMP_ITAIL`, which has no function at `0x42082`.
- Fix: the three seeds are gone; `sub_00041D10` spans `0x41D10-0x42180` and its switch has all 27 arms. The stub check
  then flags `0x41D48` from the alias copies `sub_00041D78`/`sub_00041D90`, which nothing jumps to (only the dispatch
  table lists them); it is in `engine/config/stub_not_code.json` with that reason.
- Checked: relift, stub check (0 real code), smoke 75 s, and the player's own save played with `tools/run_watch.sh`
  through `hpm04a`, `hpm04b`, the boats and the night cutscenes into Hogwarts with no `ICALL Failed`.
- `tools/run_watch.sh`: the dev build (or `--app`, the installed one) in `build/play`, the terminal showing only crashes,
  ICALL failures, KeBugCheck and archive/movie loads with seconds since start; the crash block printed at exit.

## 3i. Picture 4:3 / 16:9 / Screen (Hor+, 2026-12-19)

- **TV shape.** The title reads XC_VIDEO once (XGetVideoFlags 0x18DD0B); the hook clears the widescreen bit, so the
  title stays 4:3 while the host keeps widescreen on and widens the picture itself.
- **3D, render-only.** The camera's horizontal scale (+0xE4) is divided by aspect/(4/3) only for the world render
  (0x178440 returning to 0x141970/0x141995, closed when 0x177C60 returns to 0x1419B1), the cutscene render (0x1410E2 to
  0x1410FB) and the menus' 3D via 0x178880 (8 callers). The frustum planes are built from the same value, so culling
  matches. Not widened: the Mirror of Erised (0xF012D, 0xF0B45), the Fat Lady effect (0xE6C2E), 0xDE9BB. The spell
  lock-on (0x153080) and the boss slot test (0xBDF70) run after the pass with the stock value; they close it and log if
  it is ever still open.
- **2D.** One 640x480 stream (Begin 0x1654E0, flush 0x1655F0, End 0x165700). The flush hook hands each element to the
  shared `wideview.c` (`wv_flush_verts`, new, game-neutral). What the five HUD functions draw (0x151D50, 0x11A00,
  0x1A630, 0x14FB70, Remembrall 0x52400; each called once, from the level frame) goes to the edge its x is on; all else
  stays in the centred 4:3 area; full-width rects (letterbox bars, fades) stay full width; the movie frame (rect
  returning to 0x164418) and the loading picture (0x147CBD) are pillarboxed.
- **Proof.** A seeded recorded walk in level 6 replayed at 4:3, 16:9 and 16:10 (and with the kernel widescreen flag off):
  step logs (tick, level, mode, both RNGs, Harry's transform) identical over 1957 ticks. Memory snapshots at the same
  ticks differ across shapes only in timing noise and the 3D projection matrix at 0x35A450 (read only by the renderer).
  Presented-frame shots at 16:9 and 16:10 of logos, intro cut, main menu, loading, play, hint box, Back menu, pause and
  save screens: nothing cut or stretched. Not seen yet: the Mirror of Erised, the lock-on reticle.
- **No Square Pixels row.** HP1 draws 1280 columns (2x across); square surfaces would size it to 640 x aspect, fewer
  columns, a softer picture (A/B shot). Forced off in view.c.
- **No Detail Distance row.** The character hide test (3000 at 0x1454E9, stand-ins to 8000) never hid anyone in levels
  6-10 (count at 0x35679C stayed 0), so no shot can show it. `HP1_DETAIL=<percent>` stays as a research switch.

## 3j. Recordings froze at the door after the Ollivanders save point (proof runs only, 2026-12-19)

- Symptom: two pad recordings (`tools/record_play.sh`, so `HP1_SEED` and the load sync on) froze at the same tick of
  level 6 when Harry walked from the save point through the door into the next room; the host kept presenting.
- Cause (stacks of the hung replay): the load sync made every resource poll `0x1686B0` take the game's blocking wait.
  At `0x14AEE9` the game polls with its wait flag off from inside its frame while it holds the engine lock
  `0x35A93C`; the loader thread (`0x168B30` -> `0x18EFE0`) needs that lock to finish the room's load. Deadlock in
  proof runs only: normal play polls there and is not affected.
- Fix: the kernel counts the guest critical sections each thread holds (`xbox_cs_held`). With a lock held the poll
  answers "not loaded" and the sync waits at the thread's next lock-free point (a stopwatch read or a tick start; the
  present still holds a lock), so loads still come in on the same pass in every run (`hp1_poll_plan`, unit test).
- Evidence: the recording's replay is identical over its 6884 ticks and runs on (two runs identical over 7548 ticks);
  `runs/rc2` replay identical (5295 ticks); with `HP1_SYNC_LOADS_UNTIL=6890` (sync off from just before the door, as in
  normal play) the replay passes the door too.

## 3k. Wild indirect calls and stack corruption after many rumbles (2026-12-19)

- Symptom: long sessions logged calls through pointers that are not code (`0x00356970`, `0x001A20E0`, floats
  `0x3F800000`/`0x3F5CA456`, contiguous-heap addresses), skipped with eax=0; an owner recording's replay then hung in
  level 9 (IRQL hold, no more ticks). Every target differed from run to run with the same world state.
- Diagnostics added first (shared engine): ICALL failure logs print the guest return address and callers, ICALL and
  UNIMPL messages are counted per site (1st, 10th, 100th hit) instead of the first 50 lines, recorded runs list every
  unhandled NV2A method. They showed one call site for all targets: `0x1F68E1`, XPP's URB completion (`URB+8`), from
  the DPC's done-queue walk.
- Cause: the rumble function `0x167A00` keeps its `XINPUT_FEEDBACK` on the stack, creates an event, calls
  XInputSetState and waits on the event (INFINITE); it never closes the event. XInputSetState references the event
  with ObReferenceObjectByHandle, whose guest-object table had 256 slots. From the 257th rumble on the reference failed,
  XInput cleared the feedback's event, the wait on handle 0 returned at once, and the transfer completed into the dead
  stack frame: the routine read from `URB+8` was whatever the stack held, and the completion wrote its status there.
  The original Xbox never fails that reference. The Ke shadow table had the same kind of wall at 4096 (each leaked
  event keeps a shadow): KeSetEvent would stop reaching the host event and the wait would never return.
- Fix: the object table has a slot per handle-table slot (65536, `ob_handle_obj.h`); the shadow table is hashed and
  twice that size (`ke_shadow_map.h`). Unit tests in `test_kernel_parts`.
- Evidence: in the owner's session log `ObReferenceObjectByHandle: object table full` comes right before the first
  wild call; a per-TD trace showed the URB intact (routine `0x1F59F0`) for every rumble before it and stale after.
  With the fix the owner's 40434-tick session replays IDENTICAL to the end, no hang, 0 failed indirect calls (22
  before). The world state did not change, so this was not what made the screen dark after the Dark Arts cut.
- Also: `0x00072340` (entity class 36 destroy step) seeded (on the black-screen branch). Ruled out for the wild calls:
  the OHCI list walk racing the driver (walk under the guest lock changed nothing).

## 3l. Black world after the Dark Arts class with Skip Cutscenes on (2026-12-19)

- Symptom (owner, all Tweaks on): back in the corridors after the Defence Against the Dark Arts challenge (lv9 -> lv8),
  Quirrell's "Class dismissed" plays, then the screen stays black except the house-points shield; the game goes on.
  The title itself stops drawing the world: ~3 pushbuffer draws a frame, `[post] scene effects ran in 0 of 600`.
- Why only the HUD: the render `0x141770` skips the world while the screen fade `0xDC710()` is 0.0 (fully out) and draws
  only the fade quad `0xDC960` and the HUD. Fade state `[0x342D58]` (-1 out, +1 in), start/end `[0x342D50]`/`[0x342D60]`
  on the per-frame clock `[0x36EABC]`. A cut (mode `[0x3566E0]` 9) fades out 0.1 s at its start; its end (`0x140F50`
  after the cut update `0xD4660` set mode 2) fades back in, `0xDC870(0.1)` at 0x140F8A.
- Cause: Skip Cutscenes fast-forwards letterboxed scenes by calling the game tick `0x140CE0` 8 times a call. The game
  calls it only in play (mode 2: the mode switch 0x141CE4, a cut's end 0x140FA0). After the class the first tick of a
  burst started the dada cut (mode 9); the other ticks of the burst ran the level script on inside the cut, up to its
  next command, a help message (`0x29190` -> `0x140A80(5)`: mode 5, previous mode 9). The message's end `0x140E70`
  always returns to mode 2, so the cut never reached its end and its fade-in: the fade stayed out. Memory snapshots:
  mode 2 / fade +1 / letterbox 1, then mode 5 with previous mode 9, fade -1 from 11.7 to 11.8 s, then mode 2 with the
  fade still -1 to the end of the session.
- Fix: a repeat runs only while the mode is still 2 (`hp1_ff_repeat`, hooks.c `sub_00140CE0`, unit test). With Skip
  Cutscenes off nothing changes (one tick a call). Every fast-forward that started a cut had run up to 7 ticks inside
  it, from the first scene of level 6 on, so recordings made with 0.2.0 and Skip Cutscenes on no longer replay the same
  with the fix: `HP1_FF_OLD_UNTIL=<frame>` (proof tool, devtools.c) keeps the old repeats up to a title frame.
- Not the cause: the missed function `0x72340` (the ghost face's destroy step, seeded; `tools/ptrscan.py` now also finds
  frameless starts after int3 padding), nor the stack corruption of 3k (the session replays IDENTICAL with that fix and
  is still black).
- Evidence: the owner's session (40434 ticks, Skip Cutscenes on), replayed on the build without the fix: IDENTICAL to
  the end and black after the cut (scene effects in 0 of 600 frames for the last 3000 frames, ~1800 draws per 600
  frames). With the fix and `HP1_FF_OLD_UNTIL=93276` (the old repeats until the lv8 load after the class): identical
  over 39014 ticks up to the dada cut; at tick 271 of that level the recording is already in the help message (mode
  5) and the replay plays the cut (mode 9, 3 ticks) and then the message; the fade stays in (+1), scene effects run
  in 597-600 of 600 frames to the end (~66000-100000 draws per 600 frames) and the shots show the classroom with
  Harry. Without `HP1_FF_OLD_UNTIL` the session splits from tick 4 (the first fast-forwarded cut of level 6). `runs/rc2`
  (Skip Cutscenes off) replays IDENTICAL (5295 ticks).

## 3m. Shared fixes from the Chamber of Secrets migration (2026-12-20)

The CoS port started from this repo's 0.2.0 shared tree; its shared-code fixes came back unchanged (the shared trees
are equal again, `engine/` and `overlay/`): the lifter's switch-arm extents and flag-read alias filter; the NV2A fog
unit, W-buffer depth, AO on W-buffer depth, alpha 1 for render targets read through a format without alpha, the XDK
5028 clear-value latch, `XC_FACTORY_GAME_REGION`, `xbox_gil_is_main`/`xbox_vblank_count`, the live bridge handle count;
frame dumps that compose the video overlay; the window title from `game_title()`; two game-layer switches left off
here (`nv2a_mtl_quad_clamp`, `nv2a_mtl_overlay_43`); `game_stick_range()` (HP1: 0, as before); `copy_rest` in
`mac/copy_disc.py` (HP1 does not set it).

- **Lift:** same 5,928 lifted function bodies, byte for byte. Five alias entries are gone: `0x20010`, `0x20028`,
  `0x200A9`, `0x200BE`, `0x41E54`. Each opened on a flag read (`jbe`/`jle`) after a flag-setting fall-in, so it ran on
  the never-set `_flags` fallback; no lifted code called them (dispatch table only). No switch changed:
  `tools/switchaudit.py` and `tools/ptrscan.py` print the same as before; stubcheck 21 stubs, 0 real code.
- **What HP1 uses:** the clear-value latch (4 `NOP(9)` pairs at boot) and one render target read through R5G6B5
  (format 05) at the first level start, now with alpha 1. No fog unit, no W-buffer, no video overlay (HP1's XMV movies
  are drawn by the title as textures), so the fog/W-buffer/AO/overlay changes do not reach it.
- **Evidence:** `runs/rc2` (5295 ticks, Skip Cutscenes off) replays IDENTICAL on the old and the new build; the shots at
  8 steps (`HP1_SHOT_STEPS`, presented picture) are byte-identical. The owner's 40434-tick session (owner settings: 4x,
  FXAA, bloom, modern gamma; `HP1_FF_OLD_UNTIL=93276`): old and new replays have the same state over all 39,075 ticks
  they ran (both identical to the recording up to tick 39,014, the split 3l explains); of 9 shots 4 are byte-identical,
  5 differ only in the FPS counter's digits (a 66 x 66 pixel corner, timing). The final build's rc2 replay: IDENTICAL,
  all 8 shots byte-identical to the old build's. Open: one rc2 run of an intermediate build (the final code minus the
  off-by-default `nv2a_mtl_overlay_43` switch) had its step-2000 shot, inside Ollivanders' cut, differ in 36 % of pixels
  by a mean of 2.9 levels (no visible change) with the same step log; the final build and a second old-build run
  matched at that step. A shot timing variance inside cuts, not tracked down.
  Movies: 45 s boots, 74 frame dumps each (WB logo, the intro), byte-identical old vs new. ctest 28/28, Python tests,
  72 lifter script tests, `installer/test.sh` (136), `tests/shared_neutral.sh` pass.

## 3n. Backport from the Chamber of Secrets port, the rest (2026-12-20)

3m has the shared fixes that reach HP1. Branch `backport/from-hpcos` also took the later ones from `hpcos-xbox-port` (commits
`f147b88..f89a791`): the lifter's switch-arm extents and flag-read alias filter, the NV2A fog unit, W-buffer depth and AO on it,
the clear-value latch, alpha 1 for render targets read without alpha, frame dumps with the video overlay, the window title,
`game_stick_range()` (HP1: 0), `copy_rest`, the live handle count, `XC_FACTORY_GAME_REGION`, the APU fast-forward clock and the
executor draw drop (HP1 uses neither), and `AGENTS.md`. HP1 reaches only the latch and the alpha-1 rule; the others are code HP1
does not call.

- **Proof:** the lifted function bodies are byte-identical to before (5,928; five unused alias entries gone, 3m); `runs/rc2`
  replays identical over 5,295 ticks; the owner's session replays with the same state as the old build over all ticks both ran
  and splits from its recording at the same tick, 39,014, as before (3l explains that split). The numbers and the one
  unexplained shot are in 3m.
- **Docs only on this step:** README, NOTICE, THIRD_PARTY_NOTICES.md, LICENSES/ (HP-PS's and NFSU2Deadware's texts dropped, our MIT
  text added: the code files cite `LICENSES/MIT.txt`) and CHANGELOG follow the 0.2.0 tree.

## 3o. Flag reads with no source, from the Chamber of Secrets port (2026-12-20)

The lifter fix of `hpcos-xbox-port` (branch `fix/flag-reads`, merges `312d628` and `dba7774`; its PORTING 3p has the
classes and the rules) taken as is: `engine/xboxrecomp/tools/` (lifter, translator, disasm alias rules, tests),
`recomp_types.h` (the per-thread `g_call_*` flag slots), `xbox_memory_layout.c`, the conformance tools and
`tools/switchaudit.py`. `engine/` is again equal to hpcos's, file for file. What it does: blocks no path enters (a body's
bytes past its last `ret`) are not lifted; `adc`/`sbb` give OF and the 8/16-bit carry at the operand width; flags are
handed across a call only where every path sets them exactly; an alias decoded inside an instruction or named only by a
test/arithmetic immediate is dropped.

- **HP1's lift** (full regen, disasm included): `if (_flags` conditions 216 -> 206: 199 in D3DX data decoded as code
  (`sub_001F20D0`), 1 REPNE (`sub_00187FE0`, assigned there), 6 in alias entries named by data words (`sub_00020010`,
  `00020020`, `00020028`, `000200A9`, `000200BE`, `00041E54`), each with a lift-time WARNING. Of 5,973 bodies 629 change
  (439 lose dead blocks; 19 hand flags across a call), 5 data-word alias entries are added, none gone; no body opens on
  `if (_flags`.
- **stubcheck:** three stubs (0x41371, 0x41D48, 0xDFC9A) were called only from dead blocks in alias bodies, which are no
  longer lifted; with no caller left the tool classed them `BOUNDARY` (real code) and stopped the build. It now classes a
  stub no lifted body calls as `unref` (not counted): 21 stubs, 0 real code; the old lift classes as before.
- **Proof:** 0 compile errors; lifter tests: the same 11 known failures, 634 passed (568 before); ctest 28/28;
  `shared_neutral` ok; `switchaudit` unchanged (431 switches, 2 short, both in alias copies); smoke 75 s OK, the frame dumps
  show the Leaky Cauldron yard cut (Quirrell, Harry) and the brick wall to Diagon Alley. `runs/rc2` replays IDENTICAL
  (5,295 ticks); the owner's session (`HP1_FF_OLD_UNTIL=93276`) is identical over 39,014 ticks and splits at tick 271 of
  the lv8 start, the dada cut, as before (3l). No `flag read on entry` or `flags read, none handed over` in any run.

## 3p. Water and stutter report against the backport (2026-12-20)

A play test of the backport build showed a grey, streaky lake (on foot, after a level reload) and short stutters at room
changes and with Lumos in dark rooms. Both were checked against main by replaying the same recorded session (37,180 ticks,
three level starts):

- **Lake:** the on-foot lake shots are byte-identical on main, on the backport, and on the backport with the alpha-1 read off
  (`RECOMP_MTL_XALPHA=0`); every replay identical to the recording. Pre-existing, not from the backport. From the broom the
  lake shows ripples; on foot, at a low angle, it turns into horizontal streaks. Cause found and fixed in 3q.
- **Stutter:** three timed replays of the first 13,000 ticks (fix branch with the clear-value latch on, latch off, main), each
  identical to the recording: 81, 81 and 84 hitches, 44-45 of the 45 hitches of 100 ms or more at the same ticks as main's.
  The latch's waits for the GPU callback (logged from 2 ms) were 76, at most 3 ms, 215 ms in all. Pre-existing, not from the
  latch. `RECOMP_PB_CLEAR_LATCH=0` is a diagnostic only: the game's trap handler reads the latched registers.
- **Fixed:** the alpha-1 view cache (`g_opaque`) kept each source texture alive (the view retains its parent, so the weak key
  never cleared); it is now emptied at each flip.

## 3q. The lake: PROJECT3D without the divide by q (2026-12-21)

The original Xbox draws the lake as a smooth, dark blue-teal surface with the sky, hills and trees softly reflected and
the shallows lighter at the shores (an Xbox longplay of the flying lesson). Ours drew a grey-blue, high-frequency noise
from the broom and grey horizontal streaks on foot (3p).

**Draw state** (`RECOMP_MTL_BUMP_LOG=1`, a new dev log: every draw set-up with a bump / dot stage and the draws that read
its target), flying lesson, replay of the owner's session:

- Ripple pass: a 4-vertex quad (vertex program) into a 256x256 target: stage 0 PROJECT2D on a 256x256 Q8W8V8U8 map (format
  0x3A, no sign bits), stage 1 BUMPENVMAP (mode 6) on the reflection render target, bump matrix words 0.02, 0, 0.02, 0;
  combiner stage 0 = T1.
- Lake: a 7008-vertex strip, fixed function, into the frame: stages 0, 1, 2 all **PROJECT3D (mode 2)** on 2D textures
  (stage 0 the rippled reflection target, stages 1 and 2 an 8-bit palette texture), eye-linear texgen on S, T, R, the
  texture matrix on for all three; combiners R0 = C0 T0 + C1 T1 + C0 T2, alpha the vertex alpha; blend ONE / ZERO.

**Cause:** the pixel shader sampled mode 2 at (s, t), without the divide by q. With a projective texture matrix q grows with
the distance, so the reflection and the colour textures were sampled at coordinates many tiles wide: the noise from the air,
the streaks at a low angle. NV2A's PROJECT3D divides (s, t, r) by q like PROJECT2D divides (s, t) (xemu samples it with
`textureProj` on a 2D sampler for a 2D texture; facts only). The renderer's test that said "PROJECT3D ignores q" was wrong.

**Fix** (`mtl_translate.c`): mode 2 samples (s/q, t/q) as mode 1 does, with the same behind-the-projector rule. Also emulated
now, as the ripple pass uses it: BUMPENVMAP / BUMPENVMAP_LUMINANCE (stage t samples at (s, t) + M (du, dv), (du, dv) = the
source stage's blue and green; NV2A word order m00, m01, m11, m10; an unsigned source is read as two's complement, as the
hardware does; luminance = red * scale + offset clamped to [0, 1] on rgb) and textures with SET_TEXTURE_FILTER sign bits
(28..31: A, R, G, B) upload as RGBA16Float with signed channels (not DXT, not over 2048x1024, not render targets). The bump
pass alone changed the lake by a few pixels; the divide is what fixed it.

**Evidence:** the owner's session replayed in full at 4x (37,180 ticks, three level starts), before (main 460c5c9) and
after: both IDENTICAL to the recording. Of 123 shots at fixed steps, 100 differ only in the FPS counter (bottom right);
the other 23 differ only where water is: the lake from the broom (segments 1 and 2), the moat seen past the battlements,
the lake on foot after the reload (segment 3). The water is now a smooth, dark blue-teal surface with the hills, sky and
lamp posts reflected, matching the Xbox longplay of the flying lesson at the same places; on foot the shallows show the
lake bed through (the Xbox's look near the shores; the lake draw itself is opaque, blend ONE / ZERO: the lighter shallows
come from its colour textures, which were sampled at the wrong place too). Unit tests: bump-environment render tests
(matrix, negative offsets, unsigned source as two's complement, luminance), the sign conversion, PROJECT3D's divide.

**Not done:** volume textures (mode 2 on a 3D texture still samples 2D), the dot-product and BRDF modes (still sampled as
plain 2D), signed render-target reads. FlatOut, NFSU, NFSU2 and Chamber of Secrets have the same old mode-2 line in their
copy of `mtl_translate.c` (released, not changed): an A/B there is needed before taking this.

## 3r. Code audit: our own code (2026-12-20)

**Checked:** the lifter's instruction semantics (an HP1 scan of every risky form: narrow mul/imul/div, shifts and rotates
by CL, movsx/movzx sources, string ops, x87 `fprem`/`sahf`), the kernel bridge, executor, vertex shader slices, Metal
renderer, APU glue, the Apple host, overlay, step lock and the HP1 hooks. Tools: clang `-Wall -Wextra` (59 warnings) and
clang-tidy (bugprone, clang-analyzer, concurrency) on our 145 non-generated files; ASan+UBSan (UBSan also on the lifted
code) and TSan builds, the unit tests and owner5 replays under each; Metal API validation; `leaks`/`heap` on a running
replay; six independent read-only reviews (Codex). Every finding was checked in the code before acting.

**Fixed** (test named where one is possible):
- lifter: `movsx r32, bp/sp` zero-extended (4 HP1 sites); one-operand `mul`/`imul` at byte and word width wrote
  edx:eax as 32-bit (`imul dl` at 0x397A7, 0x39A0D, 0x40041); shift and rotate counts were not masked to 5 bits (a shift
  by CL >= 32 is C undefined behaviour; 180 HP1 sites); the `idiv` dividend shifted a negative int. Test
  `test_lifter_narrow_semantics.py` (compiled sweeps under UBSan, 9 of 11 failed before). Re-lift: 721 changed lines.
- lifter tests: the 11 tests failing since registers moved into locals run again (shared C stand-ins,
  `c_test_stubs.py`); 656/656 pass.
- vertex shader fast form: constant indices are range-checked (read past the 192-entry constant file). `test_nv2a_exec`.
- DPC busy: the executor's poll could read idle between dequeue and run (dequeue cleared `Inserted` first); now both
  are read under the DPC lock and `running` is set before `Inserted` is cleared.
- `GlobalMemoryStatusEx` leaked a Mach port reference per call (`mach_host_self()` twice, never deallocated).
  `test_win32_compat`.
- KeTickCount: the tick thread and the ack pass each stored a sampled `GetTickCount()`; a preempted writer moved the
  guest's clock back. `ke_tick_publish` stores forward only. `test_kernel_parts`.
- GPU semaphore target: set on the game thread, read on the executor thread as a plain static; now atomic, and the guest
  write is range-checked.
- APU: the idle frame thread could miss the resume broadcast (the register write signals without `d->lock`); it now
  re-checks every 10 ms.
- Apple host: an autorelease pool around the once-a-second display poll. Overlay: the second SDL open of a pad that is
  already open is closed (the reference kept the pad open after unplugging).
- HP1 view: the movie-rect log key cast guest floats to int on every frame, before its log gate.
- 16 `%lu`/`%ld` log arguments that are 32-bit (`DWORD`/`LONG`) are cast.
- step lock: the pad replay loader checked no hex digit (an uninitialised byte on a bad line) and grew one record at a
  time, losing the table on failure. `test_steplock_logic`.

**After the review of these fixes** (Codex, read-only, 2026-12-20), fixed with tests first:
- lifter `div`/`idiv`: the divisor was read after EAX was written (wrong for `div eax`, `idiv edx`, or a divisor addressed
  through EAX/EDX); the 8- and 16-bit forms divided as 32-bit. Now the divisor is read once, every width divides AX or
  DX:AX, and a zero divisor or a quotient that does not fit (#DE on the console) calls `recomp_div_fault` (logged per site
  at hits 1, 10, 100...) and goes on with quotient 0 and remainder the dividend's low part: what the arm64 divide gave
  before, now without undefined C. HP1: 209 divides (91 `div`, 118 `idiv`), none with divisor EAX/EDX or a narrow form,
  so no HP1 result changes.
- `mul`/`imul` set CF=OF ("the product does not fit") at every width, and `rol`/`ror` CF, only at the sites whose flags
  some path reads (`_mul_flag_sites` follows fall-through and jump targets until a reader or a new setter; an `fcomi`
  is a new setter, `inc`/`dec` keep CF). A branch from a setter that did not keep them takes the generic path, as
  before (a first version read an undeclared `_cf`). HP1: 35 imul sites, all in D3DX data decoded as code; 0 rotate.
- Shifts and rotates whose count masks to 0 change neither the destination nor the flags (a count in a register is
  guarded, an immediate one is a no-op and no flag setter; 185 HP1 guards); `rol`/`ror` give CF; `shld`/`shrd` at 16 bits take a count
  of 16; narrow `shl` and `imul r, r/m` multiply unsigned (no signed overflow left for `-fwrapv`).
  `test_lifter_divshift_semantics.py` (UBSan, no `-fwrapv`; 59 subtests failed before). Lifter tests 670/670.
- DPC busy: the lock taken on every executor poll is gone. One count holds the GPU DPC's queue entries (taken at
  insert under the queue lock, given back after the run or at removal) and its runs; the reader loads that word
  (`dpc_busy.h`). Two words read one after the other could each be caught in its gap when the DPC queues itself
  again from its own routine. The clear latch logs its change count, poll count and longest wait at each new maximum.
- APU `pause_requested` and the mixer count are atomic. The 10 ms re-check stays (taking `d->lock` in the register
  write is not shown to be deadlock-free).
- KeTickCount: the init goes through `ke_tick_publish` (it could overwrite a newer tick); a never-written slot read against a host clock past 2^31 ms (24.8 days up)
  looked 2^31 behind and refused every tick. Now only samples up to a minute behind are refused.
- GPU semaphore: written only where guest memory is mapped now (`xbox_GuestSpanMapped`: real mirror views, contiguous
  and tiled windows, committed extended VMA), not the nominal windows, and with `memcpy` (an unaligned word).
- Step lock: a pad replay with a bad row, a line longer than a row, a read error or no memory is turned off and says
  so (a skipped row applied the next change early); a last row with no line end (cut off) is left out. Rows are
  parsed with range checks (`sl_pad_row`, `test_steplock_logic`).
- Tests: the Mach port test fails when `mach_port_get_refs` fails; the narrow-semantics test fails when its UBSan build
  fails instead of building without it.

**Proof of the follow-up** (rebased on main 4c496b1): ctest 28/28, lifter tests 670/670, stubcheck 21 stubs, 0 real code;
the owner5 replay identical to the recording up to tick 6101 (bounded run). In it the clear latch saw 28,672 changes and
86,273 GPU-DPC polls (about 400 a second, now without a lock); its longest wait was 3 ms (10 waits of 2 ms or more);
no divide fault.

**Open after the second review:** a guest `#DE` goes on (the console would stop the title; logged per site); a shift
by a register count that is 0 at run time keeps the old flags but a following branch reads them in the shift's form
(`_fa == 0` on the earlier setter's snapshot; HP1: 1 site, data); the lift has no PF and no one-bit OF for shifts and
rotates, and no CF for `shld`/`shrd`; a tick sample delayed over a minute can still move KeTickCount back; the guest
can free extended VMA between the semaphore check and the write. The replay loader itself has no unit seam (its row
parser does).

**Open** (found, not changed): texture/palette/surface spans are not range-checked like vertex spans (water path, other
branch); a replay diverges when the process is paused for memory sampling (something depends on wall-clock time; timing
branch); the vendored xemu APU shifts `3 << 30` in int (UBSan) and trusts the ADPCM block size; the timer thread is not
joined at quit; the Metal pipeline and depth-stencil caches have no eviction (bounded by states); `g_gil_contended` and the
kernel-depth table are volatile hints without atomics (TSan); the critical-section and guest-heap tables have no
reclaim (never full in HP1 logs); one "object table full" in a 562k-line recording; the lifter gaps that no HP1 code
reaches (overflow/parity/adjust flags of several ops, narrow `xadd`/`cmpxchg`, x87 precision control, SSE rounding);
TSan also shows the wide-view 2D hook moving guest vertices on the game thread while the executor reads that ring, and the
OHCI worker reading controller registers the guest writes.
The full table is kept outside the repository.

**Proof:** ctest 28/28 (also under ASan+UBSan: one report, the vendored APU shift); lifter tests 656/656; stubcheck 21
stubs, 0 real code. owner5 replays against the recording: main identical up to tick 6024, the fixed build up to tick 6044,
the ASan build up to 3065, the TSan build up to 1544, Metal API validation up to 3036 with no validation message. In the
ASan replay UBSan reports only the vendored APU mask shifts (4 sites), nothing in the lifted code. Memory (footprint only,
the replay stays identical): 900 MB at tick 1542, 934 MB at 3562, 938 MB at 5641; `leaks`: 0 leaks at tick 1543 and 5945,
52-54 MB in malloc. A replay paused by `heap`/`vmmap`/`leaks` leaves the recording about 20 ticks later: not a proof run.
## 3s. Stutters: rumble waits, the event hand-off, guest-lock overhead (2026-12-20)

The stutter report of 3p, taken apart per thread. Method: `RECOMP_HITCH_PROF=<file>` (new, off by default, `mac_perf.m`)
takes the stack of every thread once a millisecond while a flip is 25 ms late and writes them out for each frame of 50 ms
or more; `tools/hitch_report.py <binary> <file>` symbolises them (per thread: leaf, first own frame, guest function and
kernel call). Replays of the owner's session (first 13,000 ticks, game lock held), each identical to the recording.

Causes, in the order of their cost (1x, 54 frames of 100 ms or more on main):

1. **Rumble waits (30 of the 54).** While a rumble plays, the title sends a report and waits with no timeout for it to
   complete (0x167A00, 3k), several times a frame. On the console that is a millisecond or two. Here each one took a pass of
   the OHCI thread (4 ms tick), then the completion DPC that XInput's ISR queues waited for the timer thread's next pass,
   which comes at the next vblank (up to 16.7 ms), and a done list held back while the last one was unacknowledged waited
   another tick. Frames of 133-198 ms every two or three frames for as long as the rumble lasts (flips 5029-5053,
   12656-12660, 13416-13425, 16365-16391). Fixed in two steps:
   - `xbox_DpcQueueKick` (kernel_bridge.c): after the OHCI ISR returns, a queued DPC wakes the timer thread, which runs it
     at once (as the Xbox runs a DPC as soon as the processor drops below DISPATCH_LEVEL). Not from `KeInsertQueueDpc`
     itself: the ISR is still running then, with the guest lock let go for the kernel call (Codex review). The frames fell
     to 66-83 ms.
   - OHCI (ohci.c): the controller thread makes a pass at once when the driver writes ControlListFilled/BulkListFilled or
     acknowledges a done list, and retries an interrupt held back by the guest's IRQL after 1 ms. The frame clock, the
     periodic list (the pads' reports) and every count stay per 4 ms tick. The rumble frames are gone.
2. **The NtSetEvent hand-off (12 load frames, and the vblank DPC).** `gil_wake_handoff` (from Chamber of Secrets) spins
   until the woken waiter leaves its wait, judged by the event's count of waiters dropping. HP1's resource loader (0x168B30)
   and the game thread wait again on the same event at once, so the count reads the same and every set spun its full 2-3 ms:
   70% of the loader thread's time in a 150 ms load frame. Now it watches the event's count of satisfied waits
   (`w32_event_wakes`, win32_compat.c), which moves even when the waiter is back at once. Unit test `test_wakes`.
3. **Guest-lock overhead on the game thread (steady state).** `gl_acquire` turned thread cancellation off and on at every
   kernel call; `pthread_setcancelstate` is a system call on macOS: 14.6% of the game thread's wall time. Now only around
   the condition wait and its one log line. The kernel dispatcher's summary clock is read every 256th call (was 1.5%).

Codex reviewed the changes twice (gpt-6.2-sol, high). Taken from it: the DPC wake moved from `KeInsertQueueDpc` to after
the ISR; the hand-off's counts are read inside `SetEvent` under the event's lock (an earlier signal taken by a poll does
not count); the periodic list is owed per tick until a pass can run it, so control traffic cannot starve the pads'
reports; the stuck-source count stays per tick; the kick comes after a reset in the same write and only for a done list
that was really retired; the profiler reads frames through `vm_read_overwrite`. Left as they were (older than this
work, no effect seen): the timer thread can still drain a DPC on its own pass while the ISR that queued it is inside a
kernel call with the guest lock let go; the OHCI thread's status snapshot can set again a bit the driver has just
cleared; `w32_lookup` takes no reference on the object.

Proof (before the branch was rebased onto main fc3c90a): three runs of each build alternated (main 460c5c9 and this
branch, the same lift), 1x, the first 13,000 ticks of the
owner's session, flip intervals from `RECOMP_FRAME_CSV` after the boot's first 300 flips. Every replay identical to the
recording (up to tick 13012-13055).

| | main (3 runs) | fix (3 runs) |
|---|---|---|
| frames over 33.4 ms | 558, 578, 570 | 188, 327, 335 |
| frames of 50 ms or more | 91, 79, 89 | 24, 20, 26 |
| frames of 100 ms or more | 54, 54, 54 | 10, 10, 10 |
| time in frames of 50 ms or more | 11.4, 11.0, 12.0 s | 2.5, 2.3, 2.6 s |
| frame p95 / p99 / p99.9 | 19.7 / 35.4 / 148-152 ms | 16.9 / 33.4 / 33.5-49.7 ms |
| seconds with fewer than 24 world steps | 13.3-13.8% | 0.2-0.4% |
| game thread, % of a core | 13.9-15.2 | 10.1-10.2 |
| other threads but the kick thread | 24-25 | 17 |

The ten frames of 100 ms or more left are the boot (flips 307-308; the worst, 600 ms, is main's 317 + 269 ms of flips
308-309 in one) and the first level load (flips 1732-1734, 117-133 ms) and the end of the segment (a load at flip ~32731).
The clear-value latch no longer waits at all (36-80 waits of 2 ms or more on main, 0).

The branch with the Codex-review changes (still on 460c5c9) again, alternated with main 460c5c9: frames of 100 ms or more 10 and 10 against
54, p99.9 33.7-50.0 against 150.9 ms, every replay identical. Shots every 300 steps (43, 1x): identical to main's except
three of a ghost's translucent effect (steps 9600-10200, 150 pixels), which differ as much between two runs of the same
build; the FPS counter left out.

At 8x (two runs each, the same build against main 460c5c9): frames of 100 ms or more 53 and 56 -> 10 and 10, time in frames of 50 ms or more
44.7 and 44.1 s -> 36.2 and 34.9 s, p95 32.0 / 31.6 -> 17.0 ms. What is left at 8x is the GPU: 464 of the 572 frames of
50 ms or more are in the one heavy room (flips 16000-17000).

After the rebase onto main fc3c90a (lake fix and code audit; fresh lift of both): two runs each alternated, first 13,000
ticks: frames of 100 ms or more 53, 54 -> 10, 10; frames of 50 ms or more 78, 88 -> 24, 18; p99.9 166 / 149 -> 33.7 ms;
seconds with fewer than 24 steps 13.8 / 13.2% -> 0.6 / 0.4%; game thread 13.8-14.0 -> 9.8-10.3% of a core. The whole
session (37,180 ticks, shots every 300 steps): both builds identical to the recording for all 37,180 ticks; frames of
100 ms or more 98 -> 20, time in frames of 50 ms or more 24.3 -> 4.6 s; 120 of 123 shots pixel-identical to main's, the
other three the ghost effect above.

Not fixed (measured, causes known):

- **Level loads and the boot** (flips 309, 1733-1735: 117-600 ms): the game thread is busy in game code and file opens/reads;
  in those frames 35-45% of its samples are `_tlv_get_addr`. The guest registers are separate `__thread` variables and on
  macOS each one is reached through a call, about 8 per lifted function on entry (8% of the game thread in play). One
  thread-local register block would make it one call; that is a lifter and runtime change for all ports, not done here.
  (Done in 3t.)
- **The kick thread** (`nv2a_kick_thread`) yields in a loop while the pushbuffer is busy: 80-97% of a core, no latency cost.
- **8x Resolution Scale:** the GPU takes 10-12 ms a frame in play and 123-168 ms in the heaviest room (renderer frames
  ~16000-16500 of the replay, 13-15 fps for about 30 s) against 3-4 ms at 1x: render targets are loaded and stored whole at
  every pass. GPU-bound, not a stutter; not changed.

## 3t. Guest registers in one thread-local block (2026-12-21)

The last cause of 3s's "Not fixed" list. Cause: the lifted code's registers (g_eax .. g_edi, ebp, the x87 stack and
status, DF, the flags handed across a call, xmm0-7, mm0-7, the fs base) were some 40 separate `__thread` variables. On
macOS every thread-local variable is reached through its own `_tlv_get_addr` call (Mach-O has only that model;
`-ftls-model=initial-exec` or `local-exec` change nothing, checked in the assembly), and clang keeps each address for the
whole function but cannot share one between variables: a lifted function that loads its registers into locals
(translator `_localize_registers`) made about eight calls on entry. 47% of the game thread's busy samples in the load and
boot frames of 100 ms or more were `_tlv_get_addr` (hitch profile, 1x, first 13,000 ticks), three quarters of them from
lifted code.

Fix (engine, shared with every Xbox port of this lifter): one `RecompCpu` struct per thread, `g_recomp_cpu`
(`engine/xboxrecomp/templates/runtime/recomp_cpu.h`, included by the generated code's `recomp_types.h` and by the
runtime's `xbox_memory_layout.h`, so the two cannot disagree on its layout). The old names are macros for its fields, so
the runtime, the kernel bridge, the hooks and the watchdog (`&g_esp`: this thread's field) are unchanged. The block's
initial values are the old ones (fs base = the main TIB, x87 control word 0x037F, status 0x4000, the rest 0), for the
first thread and every spawned one. A lifted function that keeps registers in C locals shadowed the globals by name; a
macro cannot be shadowed, so the lifter (`_unmacro_localized`) puts `#undef g_eax` .. after `RECOMP_PREEMPT();` and the
header's `#define` back before the function's closing brace. The lifter copies `recomp_cpu.h` into the lift folder with
`recomp_types.h`; `tools/build_release.sh` lifts again when the lift's copies differ from the engine's (an old lift does
not link against the new runtime).

Evidence:

- The fresh lift is byte-identical to main's (3442544, lifted the same day) once the 29,883 `#undef`/`#define` lines are
  taken out. `blr` instructions in the binary 43,226 -> 8,051, binary 12.8 -> 10.3 MB; `sub_00058490` takes the block's
  address once and loads and stores pairs of registers.
- Tests: lifter 670 -> 674 (`test_cpu_block.py`: every name is a field and the restore is the header's text; a lifted
  caller and callee with registers in locals give the x86 results and C after them reaches the block; two threads keep
  their own registers and start with the initial values; on macOS one TLV access per lifted function), ctest 28 of 28,
  repo Python 149.
- Whole owner session (37,180 ticks, shots every 300 steps; at the recording's 8x setting): main and the branch both
  "IDENTICAL: 37180 ticks over 3 level start(s)"; 121 of 123 shots pixel-identical, s1 9600 and 9900 differ in 1 and 6
  pixels (the ghost effect of 3s, run-to-run variance), FPS counter left out. At 8x the GPU sets the pace (3s), but the
  frames of 100 ms or more went 18 -> 14, the worst 600 -> 252 ms, the game thread 12.4 -> 10.5% of a core.
- 1x, first 13,000 ticks, main and the branch alternated, two runs each, game lock held, every replay identical:

| | main 3442544 (2 runs) | registers block (2 runs) |
|---|---|---|
| frames of 100 ms or more | 9, 10 | 7, 7 |
| frames of 50 ms or more | 16, 17 | 15, 16 |
| time in frames of 50 ms or more | 2.0, 2.1 s | 1.3, 1.4 s |
| worst frame (the boot, flip 308) | 600, 600 ms | 134, 133 ms (flip 308: 66 ms) |
| frame p95 / p99 / p99.9 | 16.9 / 33.4 / 33.7-33.8 ms | 16.9 / 33.4 / 33.7 ms |
| seconds with fewer than 24 world steps | 0.8, 0.6% | 0.6, 0.6% |
| game thread, % of a core | 10.0, 9.8 | 8.4, 8.4 |
| level start (flips 1732-1750) | 133+133, 134+117+133 ms | 134+133, 133+117 ms |

  One more run each with `RECOMP_HITCH_PROF`: `_tlv_get_addr` 354 of 751 busy game-thread samples in the frames of
  100 ms or more on main (47%; 261 from lifted code), 173 of 928 on the branch (19%; 53 from lifted code, the rest the
  runtime's own thread-locals on the kernel-call path: `kernel_thunk_dispatch`, `GetCurrentThreadId`,
  `recomp_lookup_kernel`, the IRQL and dispatch depth). Game thread 9.9 -> 8.6% of a core.

What changed for the player: the boot's 600 ms frame is gone in plain runs (66 ms). The value is exactly 600 ms in every
run that has it, so it looks like a timed wait in the title's boot that the faster code now finishes before; with the
profiler on (which slows the game thread) the branch hit it once too, and a 500 ms frame of the same kind (the game
thread polling `KeQuerySystemTime`) appeared at that run's level start. The level-start loads are not shorter: two or
three frames of 117-134 ms on both builds. Their busy time is now file opens and reads, kernel calls and the runtime's own
thread-locals, not the register access.

Not done: the runtime's thread-locals on the kernel-call path (one TLV call each, 19% of the load frames' busy samples),
and `-O` levels of the lifted code (`RECOMP_GEN_OPT`, -O2) were not measured. The Windows-only kernel tests
(`engine/xboxrecomp/tests/kernel_*`) and the conformance harness (MSVC) were updated but not built here.

## 3u. A recording split after a loading screen inside a level (proof runs only, 2026-12-21)

- Symptom: the owner's session owner6 (12,157 ticks, from Save 3, level 8 twice; build a801108) replayed identical up to
  tick 9776 of the second level start; at tick 9777 only the engine generator's hash (`eng`) differed. Four replays with
  the same build (4x as recorded twice, 1x once, plus the first one) split at the same line with the same value.
- Cause: at tick 9771 a level script, right after a letterboxed scene, loads a room: 0x147890 (script command at
  0x4CCC0) calls 0x147660, which sets mode [0x3566E0] 0 and starts the thread 0x1474C0 (0x162820), loads on the game
  thread, sets [0x356A74], waits for the thread and sets mode 2. The thread blinks a sign by the main stopwatch
  [0x356C7C] (0.5 s on, 0.5 s off), presents and reads the pad once a pass, as fast as the host loads. Under the lock
  every present was a vblank, and the stopwatch read 0x162BE0 adds now - last to the watch on every read, so the game's
  next frame read saw the whole load as time passed and ran 0-10 catch-up ticks in one pass. The recording had 13
  loading presents (14 passes between the step lines of ticks 9771 and 9772, one of them the game's), the replays 15-24
  (the host loads at its own speed): 5 catch-up ticks against 10. The generator is drawn per frame (3t's research), so it
  split at the first frame after the shorter catch-up. A second effect showed once the vblanks were given back: the
  thread's pad reads were counted by the pad tools (pad.rec's frame and read numbers move together through the load), so
  every pad change after the load came that many reads late (Harry's state split at tick 9794).
- Fix (proof runs only: `HP1_SYNC_LOADS`, on with `HP1_SEED`, so every `tools/record_play.sh` run): in a level of the run
  (after its first tick, not the title's intro cut) and in mode 0, a present or a pad-1 read from another thread than the
  one that runs the world ticks is the loading screen's. Its present moves no vblank (it still feeds the 2 s rule, so a
  long load does not follow real time) and its pad read gets the pad as the last counted read left it, neither counted
  nor recorded (`sl_lock_swap_untimed`, `sl_pad_state_held`, `clock.c` `hp1_present_is_frame` / `hp1_pad_read_held`,
  unit test `hp1_present_timed`). The load takes no game time: after it the world goes on where it was. Each such load is
  logged: `[lock] loading screen 1 in play (tick T): N presents, 0 vblanks (proof runs: ...)`. Normal play is unchanged
  (the sign blinks and the world catches up the load, as before); in proof runs the sign does not blink. Level loads
  (before a level's first tick, the watch reset at 0x140956 after them) are unchanged.
- **This changes the world steps of proof runs at such loads:** a recording made before it with a loading screen inside a
  level (owner6; owner5 has none) replays only with `HP1_LOAD_VBLANKS=<n1,n2,...>` (a proof tool): at the end of the k-th
  loading screen the counter moves n_k vblanks and the pad tools count n_k reads, as in the recording. n_k is the
  recording's vblanks between the two step lines around the load minus the game's own present (owner6: 23445 - 23431 -
  1 = 13).
- Evidence (`tools/record_play.sh --replay`, the owner6 menu script for Save 3):
  - owner6 with the fix and `HP1_LOAD_VBLANKS=13`: "IDENTICAL: 12157 ticks over 2 level start(s)" (log: `loading screen 1
    in play (tick 9796): 15 presents, 13 vblanks`); again at 1x: identical (15 presents). Without the fix every replay
    split at tick 9777.
  - With the vblanks given back but the pad reads still counted (an intermediate build): split at tick 9794 (Harry).
  - A new recording made by the fixed build (owner6's pad replayed and recorded again, so its load took no game time),
    replayed at 4x and at 1x: both "IDENTICAL: 12149 ticks over 2 level start(s)", with 13 loading presents in the
    recording and 14 and 15 in the replays (`0 vblanks`).
  - owner5 (37,180 ticks, no loading screen inside a level, `NOSHOTS=1`): "IDENTICAL: 37180 ticks over 3 level start(s)",
    no `loading screen` line.
  - ctest 28 of 28, lifter 674, repo Python 149, `test_hp1_logic` with the new cases.

## 3v. Overlay for 0.2.0: the pointer, the first-run scale, tier names (2026-12-21)

HP1 is the reference for the overlay every Xbox port shares; three gaps against the owner's rules were closed.

**The mouse pointer stayed visible over the game.** The owner's 0.2.0 recording (full screen) shows the pointer in the
middle of the screen during the logo movies, the menu closed and the mouse still; it went away only after the menu was
used or the mouse moved. Cause: the SDL adapter called `SDL_ShowCursor(SDL_DISABLE)` once, and SDL2 on macOS hides the
pointer with cursor rects (an invisible cursor over the content view), which AppKit applies only on a mouse event. Fix:
a host hook `overlay_host_cursor(int shown)` (overlay.h, weak no-op in the core); the SDL adapter calls it when the
pointer's state changes and again, while hidden, after `SDL_WINDOWEVENT_FOCUS_GAINED`, `SIZE_CHANGED` or `SHOWN`
(Cmd+Tab back, full screen, a window size change). The Mac host answers with `[NSCursor setHiddenUntilMouseMoves:]`
(`apple_cursor_show`, `apple_window.m`): hidden at once, and once the mouse moves SDL's rects keep it hidden over the game
(the captures after a move). Proof: the same full-screen start with a still mouse showed the pointer over the WB logo
before the fix and not after; a full-screen run with pointer-including captures (`screencapture -C`) over the menu
opened and closed several times, a scale change and a switch to Finder and back (settings-audit, "Mouse pointer");
`sdl2_key_test` (now in ctest) checks the calls in order. Not captured: a window with a still mouse (other games' windows
lay over it on the shared test Mac).

**Resolution Scale started at 2x on every Mac.** The owner wants the step that suits the display. Now
`overlay_game_rows()` sets the row's default to `default_scale_choice()` (`resolution_scale.cpp`: the recommended step
for the display's native pixels and the default Picture shape; 2x when the display is unknown), and the host reads the
display before `overlay_settings_load()`. The core uses the default only when `settings.ini` has no value, so a saved
choice wins; 0.1.x values still at their 0.1 default are not migrated (5a), so they get the best step too; Reset all
goes back to it. Without the cap the 16" MacBook Pro (3456×2234) first run opened at 5x (shot). The first-run step uses the default
Picture (Screen): the settings are not read yet. **Capped for smooth 60 fps:** the default is never above the game's
measured cap, `GAME_SCALE_SMOOTH_MAX` in `games/hp1/game.cmake` (default 0 = no cap in `engine/CMakeLists.txt`; passed to
`options.cpp` and the table test as a compile definition; `default_scale_choice` and `scale_help` take it as a parameter).
HP1's cap is 3x: in the heaviest room of the owner5 replay (flips 15,500-17,500) 1x-3x held 60 fps at normal load, 4x
dipped to 55 fps (p99 25 ms), 5x to 19, 6x to 13 (settings-audit section 4, every replay identical). On the 16" MacBook Pro
the first run is now 3x (it was 5x); when the display's step is above the cap, the help says "This is the best step for
smooth 60 fps: this display … would need 5x …" and, above the cap, "Steps above 3x can drop frames there". Until the player picks a step, settings.ini holds no Resolution Scale line and the step follows the display on each start (section 3x; before 0.2.0's 3x the first save froze it).

**Tier names.** Each choice now names its tier ("3x  3840×1440  2K", `scale_choice_label`), and 1440p is
"2K QHD 1440p" in the help (players call it 2K; QHD is the exact name), next to "HD 720p", "Full HD 1080p",
"4K UHD 2160p"; the short names are SD, HD, Full HD, 2K, 4K, 8K ("~2K" for "about"). When the chosen step is the best
one the help says "This is the best step for this display". Tests: `resolution_scale_test` (the cap: binding, not binding, unknown display),
`game_table` (HP1's cap is 3; 3x on 3456×2234, 3x on 2560×1440, 2x unknown, a saved `HP1_SCALE=200` kept).

## 3w. Open engine review findings (2026-12-21)

Nine findings from several Codex reviews of the shared Xbox engine, each checked in the code first (branch
`fix/engine-review-open`). HP1 is the reference; the other Xbox ports take these with the next engine backport. A
Codex review of the result found six more problems in the fixes; they are fixed too (marked "after review").

**1. A shift or rotate by CL whose count masks to 0: real.** x86 leaves every flag as the instruction before left
it, but the lifter's readers after a shift read the shift's form (`_fa`, `_fas`, `_cf`), so a `jz` after
`add; shl eax, cl` with CL = 0 or 32 read the shift's stale snapshot. Fix: the translator finds each CL shift whose
flags something reads (`_shift_zero_sites`: a `jcc`/`setcc`/`cmovcc`, `adc`/`sbb`/`rcl`/`rcr`, `pushf`, `lahf`, a
rep compare, a `ret` of a function that exports flags, a jump or call to an entry that takes them; after an `inc`/`dec`
only CF readers count, they set ZF/SF again), and the lifter emits before it
`if ((CL & 31) == 0) { _fa/_fas/_cf = the previous setter's ZF/SF/CF }` (rotates: CF only). A flag the setter's
snapshot cannot answer is a `WARNING shift zero` line and a count on the lifter's summary line. After review: a kept
flag is rebuilt only from snapshots and flag variables, never from a register that may have changed (`bt edx, 0;
mov edx, 0; rol eax, cl` lost bt's CF), each flag on its own (a `repe scasb` keeps ZF but not SF), and the walk is a
work list (1,100 chained jumps hit Python's recursion limit). Tests: `test_shift_zero_flags.py` (5 setters × 4 shifts
× setcc/jcc, counts 0/32/64/1/5/31/33, compiled and run; failed before the fix), the lifter suite (679 passed).
Sites in real lifts: **0 in HP1, CoS, NFSU, NFSU2, FlatOut, FlatOut 2.** The review's "one site in HP1" is a listing
scan decoding data (0x61DF5 is inside `mov dl, [esp+8]; cmp dl, 0; jl` at 0x61DF0); the four in NFSU2, FlatOut and
FlatOut 2 are all followed by an `inc` that sets ZF/SF again before a ZF reader. HP1's fresh relift is byte-identical
to main's. Known limits (no site in any lift): `lahf` is not lifted at all (a comment, before this branch too); a
rotate's CF read only through a zero-count `repe` compare; call hand-offs of flags out of a function with a CL shift.

**2. KeTickCount could go back: real.** The first fix compared each sample with the slot modulo 2^32 and refused one
up to a minute behind, with 0 meaning "unset": a sample held up for over a minute (or 2^31 ms) went back, and a stale
sample after the slot published 0 at the wrap went in. Fix (`ke_tick.h`): a `KeTick` beside the slot with a
`written` flag and the last 64-bit count; the writers pass `GetTickCount64()`; a sample moves it only forward, and
the slot takes the low 32 bits (the guest's 49.7-day wrap goes through 0 as on the console). The check and store are
under a lock that yields (after review: a writer no longer spins while the holder is preempted). Tests
(`test_kernel_parts`): the wrap through 0, a sample from 90 s before it, a 2^31 ms gap, a first sample of 0, two
writers × 200,000 samples across the wrap with a reader that never sees it go back. The old code gave 101 →
4294847397 for a 2-minute-old sample.

**3. The GPU semaphore span check used the calling thread's TIB as RAM's lower bound: real, latent.**
`xbox_GuestSpanMapped` and `fence_readable` used `XBOX_FS_BASE`, which is per thread; a guest thread's TIB is not the
bottom of RAM. Today they run only on host threads (the executor, the ack pass), whose fs base is the main TIB 0x4000,
so nothing changed in play. Fix: a constant `GUEST_RAM_FIRST` (0x4000, `guest_span.h`, a static assert ties it to
`XBOX_TIB_MAIN`) and a pure `guest_layout_windows`. Test: `test_guest_layout_windows`.

**4. The NtSetEvent hand-off could end on an unrelated wait: real.** The setter waits (up to 2 ms) for the count of
woken waiters to rise; a zero-time poll or a wait that started after the set also counted. Fix (`win32_compat.c`): each
event has a set sequence; a wait remembers it when it blocks and counts as a wake only when it was woken by a later set
(not a poll, not a pulse, not a wait that found the event already set). Test (`test_win32_compat`, `test_wakes`): a poll
or a late wait adds 0; 200 rounds in which a poll races the blocked waiter right after the set: before the fix the poll
ended the hand-off in 200 of 200 rounds. Left: a waiter that blocked after one set and was woken by the next can still
end the first set's hand-off (an aggregate count, not per set); the cost is the hand-off ending early, the same as
before the hand-off existed, never a lost wake.

**5. Bump-environment and its formats.** *Ordering: not real.* D3D8 and the NV2A (xemu `psh.c`, facts only): the bump
stage samples its map, applies the 2×2 matrix to (du, dv) = (blue, green) (x' = m00·du + m10·dv, y' = m01·du +
m11·dv), adds the result to the next stage's coordinates and samples there; the luminance form scales by red. Our
`mtl_translate.c` does the same. An unsigned source is filtered first and then mapped to signed (x·255 ≥ 128 →
(x−256)/127), as xemu does; signed formats are uploaded signed (3q). *The ripple map's format: real.* HP1's lake
ripple map is a 256×256 texture of format 0x3A, SZ_A8B8G8R8 (the swizzled channel-swapped 32-bit format; Xbox D3D
puts Q8W8V8U8 on it: U byte 0 = red, V byte 1 = green, W byte 2 = blue, Q byte 3 = alpha). It had no decoder and
uploaded magenta, so every ripple offset was one constant. Fix: `nv2a_texel.h` (the texel switch moved out of
`nv2a_pb_exec.c`): the swizzled 0x3A/0x3B/0x3C take their linear twins 0x3F/0x40/0x41, and G8B8 (0x28/0x17, Xbox
D3D's V8U8: byte 0 to blue and red, byte 1 to green and alpha) and R6G5B5 (0x27/0x37, L6V5U5; after review the
5/6-bit fields repeat their top bits, as the Xbox's capture in nxdk_pgraph_tests shows: 5-bit 0x10 is 0x84) are
decoded. X8L8V8U8 is 0x07 (X8R8G8B8), decoded already. The repo's `d3d8_xbox.h` comments with 0x08/0x09/0x0A/0x0D for
the bump formats are PC D3D values, not the Xbox's. Test (`test_kernel_parts`): a 4×4 swizzled Q8W8V8U8 pattern
placed by a Morton index written out in the test (x0 | y0<<1 | x1<<2 | y1<<3) and read back through `swizzle_offset`,
byte orders of 0x40/0x41, G8B8 and R6G5B5 words. The lake: see "The lake with the ripple map" below.

**6. Signed channels on textures over 2048×1024, DXT and render targets: real, unused by HP1.** The renderer applies
the sign bits of SET_TEXTURE_FILTER only to textures it decodes itself. Now each other case prints a line (the first
eight, `[MTL] signed channels ... read unsigned`): none in the owner5 and owner6 replays. Handling them (a signed copy
of a render target) waits for a title that prints the line.

**7. Hitch profiler: real (both).** It joined the intervals of two flips when both came between its reads, and
sampled every frame at 30 fps (a fixed 25 ms start). Fix (`host_calc.c`): `hc_hitch_limits` (start at 1.5×, report
at 3× the flip period: 25/50 ms at 60 fps, 50/100 ms at 30) and `hc_hitch_next` (one flip at a time, its own
interval). After review: the period is the slower of the step lock and `RECOMP_FPS_LIMIT`, and the flip count is read
after the 1 ms sleep. Test: `test_host_calc` (`hitch`).

**8. A guest #DE is logged, not delivered: real, kept so.** On the console a divide error goes to the kernel's
dispatcher and the title's SEH handlers. Our runtime has no guest exception dispatch (RtlRaiseException logs and goes
on), and `recomp_div_fault` logs `[DIV]` and goes on with quotient 0 (or the low bits). HP1 does not expect it: its lift
holds no 0xC0000094/0xC0000095 (the divide status codes) and no `[DIV]` line is in any HP1 log (owner5, owner6, the A/B
replays, this branch's runs). Delivering it would need guest SEH dispatch for a case no title hits; the log stays the
tripwire (`RECOMP_UNIMPL_TRAP=1` stops there).

**9. A pad replay row with junk after a CR: real.** `sl_pad_row` (`steplock_logic.h`) took `12 3 4\rjunk` as a row.
Ported FlatOut's fix (ddb1dc1): every row is checked for trailing text; a CRLF row still reads. Tests in
`test_steplock_logic` (junk after a CR, after race_no's CR, a CRLF row).

**The lake with the ripple map.** With `RECOMP_TEX_STATS=1` the branch now decodes the 0x3A 256×256 map once
(`[TEX] decode fmt 0x3A 256x256`); the bump log shows the ripple pass as in 3q (matrix 0.02, 0, 0.02, 0, so an offset
of at most ±0.02 of the 256×256 reflection target, about 5 texels). Shot replay of owner5 at 1x, main (39ef497) and
the branch: 123 shots each; 119 equal (outside the FPS counter), and the lake shots of segments 2 and 3 equal to the
last pixel or within 5/255 on the water (s2 flip 12,900: 11,606 pixels, at most 5 levels). The other four are not water: one
pixel each in s2 9300 and 12000, a menu arrow's blink (s2 900) and one frame of a broom flight captured a frame apart (s2 6000: the whole picture,
sky and rings included). Side by side with the Xbox longplay at the same place the water is the same smooth dark
blue-teal on both builds: the decoder is right by the format table and its test, and changes the lake only by a few
levels at this scale, so it stays on.

**Proof, whole branch.** ctest 29/29, Python tests 149 (6 skipped), lifter suite 679, fresh relift byte-identical to
main's (0 shift-zero sites), stubcheck clean. owner5 replayed in full: IDENTICAL, 37,180 ticks over 3 level starts
(NOSHOTS and with shots); owner6: IDENTICAL, 12,157 ticks over 2 level starts. No `[DIV]` and no signed-channel line in
any of these logs. Codex review (gpt-6.2-sol, high) of the first version: nine points; the six fixes marked "after
review" above, a flaky assertion in the wake test removed, the rest recorded as limits.

## 3x. Shared overlay and installer fixes (2026-12-21)

Found by the FlatOut sync and its Codex review; checked here first, fixed in the shared code so every port takes the same
files. Branch `fix/ux-shared`.

| # | Problem | Real in HP1? | Fix |
|---|---|---|---|
| 1 | The first-run Resolution Scale step was frozen: `game_settings_flush` wrote every row on quit, so the display's step was saved as a choice | yes | `settings.ini` stores only what the player chose and what differs from the row's default at save time (key lists: only when they differ from the defaults). A row set back to its default is removed. A variable set by hand is never stored. After loading, the rows are asked again, so a default that follows another row (Resolution Scale on Picture) uses the loaded Picture; Reset all does the same. The save compares with the defaults the next start will see (a scale chosen right after a Picture change is kept). |
| 2 | Stop during Finish could report a rollback after the new app was in place | yes | Stop is refused from the moment the last step starts (`canStop`; the button is greyed with a help text; the session refuses too, and cancels a SIGKILL already armed). The script ignores SIGTERM/SIGINT from the first line of `step_finish` to the end. A run that ends with every step done counts as done even after a Stop. A record (`install.json`) that cannot be written after a rebuild rolls nothing back and says so (`filesKept`); a first install still rolls back. A Stop asked for before the run has its process is kept. |
| 3 | The settings migration did not check for a running game | yes | `install_steps.sh` `game_running` (a process whose path is inside the app being replaced): the Disc step refuses with "Quit … first (it is running), then press Try again", the App step waits up to `PORT_GAME_WAIT` (600 s), and Finish refuses before the swap. |
| 4 | A failed migration was not retried | no (HP1's marker is the 0.2 keys in the new file, written with one atomic `os.replace` after the backup) | test only: a write that fails after the backup is retried on the next run, then runs once only. FlatOut's version-number marker does need this. |
| 5 | 16:9 with Square Pixels showed the 4:3 width in the scale labels | yes in the shared code (HP1 forces Square Pixels off, so its labels were right) | `render_width(base, pct, shape, square)` follows `nv2a_post_surface_dims`; the labels, help and step text take the shape and the square flag; `options.cpp` passes them. `scaled_px` rounds as the renderer does. |
| 6 | The pointer was hidden over the menu bar in a window | yes | `apple_cursor_over_game()`: hidden only when the game window is key or main, is the window under the pointer and the pointer is inside its content rect. |
| 7 | FlatOut's `smooth_fps` / step-list helpers | missing | taken (`scale_name`, `scale_choice_label_pct`, `scale_step_text_pct`, `default_scale_step`, `scale_help_steps(..., smooth_fps)`), with FlatOut's Reset-all and long-choice drawing fixes. HP1's labels and default are unchanged. |

**Evidence.** Unit tests: `overlay_core_test` (only changed rows saved, back to default removes the line, Reset all,
dependent defaults after load and reset, save order), `resolution_scale_test` (now built by `compile_check.sh`; it was
never compiled before), `table_test` (an untouched scale is not stored and follows a 720p display; 16:9 labels with and
without square pixels), installer `ModelTests`/`RunnerTests` (a Stop during Finish is refused, the upgrade is recorded,
a run that outlived a Stop is done, a record failure keeps the files, an early Stop is kept), `test_install_steps.py`
(running-game refusals, SIGTERM ignored through Finish), `test_migrate_settings.py` (retry). Each new test failed first.
App runs in a throwaway HOME from a fresh install of the 0.2.0 DMG: two starts with nothing changed leave settings.ini
with only its title line (rendered at 3x); a scale chosen in the menu (4x) is stored as `HP1_SCALE=400` (set back to 3x it was removed, in a run before the
review fixes; the unit test covers it now). Rebuild while the game runs: refused with the message, files untouched; after quitting, Rebuild keeps saves and
settings. Upgrade from the released 0.1.5 (its own installer, saves in `game/UDATA`, a 0.1 settings file with
`scale=400`): refused while the old game runs, then Rebuild moves the saves (all files identical) and carries the
settings over. Owner5 replay identical at 1x. Not verified: the pointer over the menu bar by a capture (the shared Mac
was in use by other game sessions); it rests on the code and `sdl2_key_test`.

**Left (Codex, not fixed):** the game can be started in the second between the Finish check and the swap; a failing
`ps` counts as "not running"; a game started by a relative path is not seen.

## 3y. Catch-up with CoS and FlatOut; shared scripts name no game (2026-12-22)

From the shared-tree census: what the other Xbox ports had and HP1 lacked, and HP1 facts in shared files.

| # | What | Fix | HP1 behaviour |
|---|---|---|---|
| 1 | A smooth-60 cap below every Resolution Scale step named no step (CoS 63eaaf1) | `scale_help_steps` names the first step then | none (HP1's cap, 3x, is above its first step) |
| 2 | The installer kept a half-finished or other kit's lift (`.done` was only a file); `build_release.sh` lifted again only for a new register model, so a seed edit needed `relift.sh` by hand (FlatOut 5b4007a, NFSU 9a59fff) | `.done` holds the digest of the kit's lifter, the game's lift files and the XBE, then the lift's C files; a new lift clears `obj/`. `regen.sh` writes `.lift_stamp` (`engine/tools/lift_stamp.py`: seeds, `lift.env`, the hook declarations as `manual_scan.py` reads them, every toolkit file but tests/docs/output, from `XBOXRECOMP_DIR`'s toolkit, and the XBE) from the inputs read before the lift, only if they are the same after it; `build_release.sh` lifts again when it differs, `make_dmg.sh` refuses a stale lift. One lift or build of a gen folder at a time (`lift_lock.sh`, mkdir lock with the pid; a dead holder's lock is taken over). A hook body edit needs no lift | none (the relift made byte-identical C) |
| 3 | Step lock: menu rows of a pad record keyed by pad reads or ms (FlatOut c794d77) | `StepLockAddrs.menu_by_read` / `menu_by_ms`, pure keys in `steplock_logic.h` (`sl_pad_race_at`, `sl_pad_menu_key`, `sl_pad_row_due`): keyed by reads or ms a race row waits for the race and a menu row for the race's end, by ms one menu row per read; held reads are not counted; the host clock is read only for `menu_by_ms` | none (HP1 sets neither; it keys by poll, and its pad paths read no host clock) |
| 4 | HP1's 0.1.x migration sat in the shared `install_steps.sh`; a migration that failed after the swap had no retry rule (FlatOut 368cd7f, 89652e1, 0055731) | the game's own `games/<id>/installer/migrate.sh` (HP1: saves, settings via `migrate_settings.py`, old build folder), run after the swap with the replaced app's version; `<player folder>/migrate.pending` is written before the swap and removed only when the script exits 0. Finish stops before the swap when the old version or the mark cannot be read or written. `migrate_settings.py` exits 1 on an I/O error, `migrate.sh` counts an unreadable save folder or a build folder it cannot remove as a failure. Remove with saves deleted deletes the mark. `copy_disc.py` undoes a merge into an existing data folder that fails or is stopped (SIGTERM) | same moves; a failure now leaves the mark and the next install retries |
| 5 | `publish_check.sh`, `dmg_scan.py` held HP1's disc folders and `*.hog`; `record_play.sh` named `HP1_` variables | both read `games/<id>/game.json` `copy` and the new `data_files` through `tools/game_patterns.py`, which fails closed (no `games/`, a game target without `game.json`, a file that does not parse, a missing key); `dmg_scan` refuses a file under a disc folder and needs each ready game's `installer/` files in the kit; `record_play.sh` says `<P>_`; `make_dmg.sh` takes the source URL from `installer.json`. `shared_neutral.sh` scans every tracked shared code and script file for title ids, `HP1_`/`hp1_` prefixes, titles in either quotes and bare game ids (credits as `<id>-xbox-port` allowed) and fails on a missing target | none |

Not taken: the NFSU freeze tool and NFSU's `mcpx_apu_set_lfe_gain` (not trivial, no HP1 use). NFSU2's bench (`tools/bench.sh`, `tools/bench_parse.py`), not neutral, was removed here later; the NFSU2 port holds it.

**Evidence.** Tests that failed first: `resolution_scale_test` (cap below every step), `test_build_game.py LiftStamp`,
`test_build_release.py`, `test_steplock_logic` (menu keys), `test_install_steps.py Migration` and the HP1 save-retry
test, `test_publish_check.py`, `test_dmg_scan.py` (game names). All 31 ctest, 178 Python and 143 installer tests pass;
`shared_neutral.sh` passes and fails on planted HP3/HP4 ids, titles and an `HP1_` name in a shared script. A full
relift through `build_release.sh` gave C identical to the previous lift. Smoke boot 75 s reached the Diagon Alley wall
cut. A DMG built from this tree passed the no-game-code scan; a headless install from it in a throwaway HOME, then a
headless Rebuild over a planted 0.1.x layout, moved the saves and settings, removed the old build folder and left no
mark. After the Codex review (same day) all of it again: 31 ctest, 202 Python, 144 installer tests; relift identical, a
second build lifts nothing; smoke boot; DMG, headless install and Rebuild over a planted 0.1.x layout as above. Not
verified: a real upgrade from a 0.1.5 install, a migration or merge cut short by a real Stop or kill (unit tests only).
Rebased on S2/S2b (2026-12-22): `icall_caller_pop.json` is a stamp input and goes into the kit, and the installer's
lift passes it and `SSE_FZ` as `regen.sh` does. The lift equals main's byte for byte, and a second `build_release`
builds nothing: the overlay font include is now rewritten only when its text changes.

Final review round (2026-12-22): `publish_check` reads the staged blob of each tracked file (an untracked file's working
copy) and fails on a read error; `game_patterns` fails on a `games/<id>` it cannot list or enter; `dmg_scan` fails on
a folder of the DMG or the disc it cannot read. `copy_disc` logs each merge step in `<dest>.merge-log` before it runs:
a merge killed outright is undone by the next run, unless it was committed (`<dest>.merge-done`, written once every
new file is in place; the replaced files are then deleted with SIGTERM held, so a Stop no longer undoes a finished
merge). Finish stops before the swap when an earlier `migrate.pending` is not a readable file or a new one does not
read back as written. A game's optional `installer/before_swap.sh` runs after the mark: HP1's copies `settings.ini` to
`settings.ini.v01`, which a retried settings move reads (the new app may have written `settings.ini` on quit) and
deletes after success. `regen.sh` reads `lift.env` under the lock and after the stamp. The stamp also holds the
lifter's `RECOMP_LEAF_LOCALS`/`RECOMP_X87_LOCALS`/`RECOMP_REG_LOCALS` switches and its default feedback file
`tools/recomp/output/icall_sites.json`. `make_dmg.sh` refuses `XBOXRECOMP_DIR`. `shared_neutral` also scans
`overlay/overlay.cmake` and `installer/build_installer.sh`.

Known limits (not changed):
- The lock is per gen folder; the toolkit's disasm/ABI intermediates (`tools/*/output/`) are shared, so two games
  must not be lifted with one toolkit at the same time (AGENTS.md).
- The installer's `.done` lists the lift's C files only (headers and other generated files are not listed); its stamp
  does not hold the lifter switches (players do not set them).
- `menu_by_read`/`menu_by_ms` key a race by its number, not by which race it is (FlatOut's feature; HP1, HP3 and HP4
  do not use it).
- `shared_neutral` scans a fixed list of folders: a new top-level folder must be added to it.

## 3z. Pixel shaders chosen per draw (2026-12-22)

**Problem.** Scenes that lay many screen-sized blended layers over each other cost the GPU far more than their simple
shading should. The renderer had one pixel text per combiner state, which tested at run time what the draw's registers
already say: border addressing, clip range, alpha test, and a division of the texture coordinates by q. We compile with
Metal's safe math (needed for exact results), where a division is dear and no such test folds away; a run-time `if` around it
does not help. A shader that holds a `discard` also keeps the GPU from skipping covered opaque pixels.

**Fix** (`mtl_translate.c`, `draw_one` in `mtl_render.m`). The CPU picks the text from the registers:

- **No discard** when neither the alpha test nor the clip-range cull can drop a pixel (`xl_discard_var`).
- **Full clip range** (exactly 0 to the depth buffer's largest value): z is compared with w instead of divided by it, and the
  alpha test is there only if the draw has one. A wider range is *not* the full one: a 16-bit depth buffer with 0 to 2^24 - 1
  lets a depth past the far end pass (it is clamped), so such a draw keeps the division.
- **No border test** when no stage that samples a 2D texture has border addressing (`xl_border_var`).
- **No division by q** when the vertex program never writes the w of that texture coordinate: it keeps its start value 1
  (`xl_prog_q_one`). Fixed-function draws keep the division.
- **The last combiner stage does not clamp**: only the final combiner reads its results, and that saturates all it reads.

The choice is part of the program key and of the record file, so the shaders of earlier sessions still start at launch. A
combiner state drawn with different choices needs one shader for each; Goblet of Fire's menu and campsite needed one more in all,
this game is not counted yet.

**The picture is the same bit for bit.** `test_mtl_translate` compares every choice with the one text for all draws: quads in
perspective, q of 0 and below, every border mode, depths at and past both ends, and the clip compare over millions of z / w
pairs, including quotients too small for the GPU. That w = 1 at each vertex arrives as exactly 1 at each pixel was measured on the
M1 Pro only; other GPUs are not checked. A recorded walk played with both texts agreed in every tick and in the pictures taken
at fixed steps, apart from the FPS counter's digits.

**Developer switches.** `RECOMP_MTL_PLAIN_PIXEL=1`: one text for every draw, as before. `RECOMP_MTL_NO_DISCARD=0`: only the
discard choice off. `RECOMP_DRAW_STATS=1` prints how many draws may drop a pixel, and how many have another clip range.

## 4. Port features

- **Settings menu** (the NFS ports' overlay): HP1's rows in `engine/src/overlay/hp1_options.c`. Bloom needed a lower "this is a 3D
  scene" threshold (HP1's rooms have 80-170 draws, the NFS games' 150+): `NFSU2_POST_MIN_DRAWS=40`.
- **Skip Logo Movies** (the idea and addresses are HP-PS-Xbox-Recomp's; the 0.2.0 code is `games/hp1/tweaks.c`): the movie player returns at once for the logos; the boot reads only a flag,
  which stays as if the movie ran to its end.
- **Skip Cutscenes:** the game's own cuts (`cut/*.hog`) have a skip check that the override answers "pressed" once per cut (the
  arrival cut asks twice per update). Scenes inside a level (letterboxed level scripts) have no skip: they run 8 game ticks per
  frame, muted, with lines of speech stopped. The wand shuffle in Ollivanders steps per drawn frame and gets an 8x step too. A
  try at an 8x step for everything per frame sent the game back to the title at the end of Diagon Alley and was reverted. Each
  fast-forward logs its length; over 4 s it names the script command that held it.
- **Skip Save Messages:** the storage checks hold each step at least 500 or 750 ms in busy loops on a stopwatch (as on the
  console); the stopwatch answers "long enough" to exactly those loops (matched by their bytes).
- **Stick dead zone:** pads rest off centre (a tester's at -1800 / +800 of 32767); a radial dead zone of ~11% with the rest
  rescaled to full range (`engine/xboxrecomp/src/input/stick_deadzone.h`, unit test in `engine/xboxrecomp/tests/stick_deadzone`).

## 5. A self-contained repository and the installer

As in the NFS Underground ports: `engine/` holds everything, `tools/kit.py` collects the lifter and the compiled runtime (no game
code) into the installer, `mac/build_game.sh` lifts, compiles and links on the player's Mac, `tests/dmg_no_game_code.sh` checks the
DMG. HP1 changes: the target `hp1_recomp`, the `HP1_` installer variables, the disc check, and the test's game file patterns
(`*.hog`, `*.xmv`). The test's 64-byte code windows now skip padding: HP1's executable sections hold zero runs that match any
binary (SDL, Capstone) and gave false failures; a DMG with a 400 KB slice of the game's code still fails it.

### 5a. The kit's installer (0.2.0, 2026-12-19)

The bash installer gave way to the porting kit's SwiftUI installer (schema 2, one game `hp1`). What HP1 needed:
- **0.1.x kept the game's saves in the data folder:** `game/UDATA/45410037` and `game/TDATA/45410037` (seen in a real 0.1.5
  install), while the 0.2 runtime maps `\Device\Harddisk0\Partition1\UDATA` to `<saves>/xboxrecomp/UDATA`. So
  `installer.json` names the 0.1.x marker `game/default.xbe` with `keep: ["UDATA", "TDATA"]` (a legacy Remove or a failed
  Rebuild never deletes them), and HP1's `games/hp1/installer/migrate.sh` (run by the shared `install_steps.sh`; it
  was inside that file until 2026-12-22) moves them to `saves/xboxrecomp/` after the app swap (merge, never
  overwrite; Stop ignored while it runs). The runtime's own `saves/xboxrecomp/` (UserData, partitions) is the saves
  target and stays as it was.
- **Settings:** `games/hp1/installer/migrate_settings.py` (was `mac/`) maps 0.1.x's `player/settings.ini` keys (as the 0.1.5 game logged them:
  fullscreen, scale, picture, fxaa, aniso, effects, gamma, volume, vibration, keyboard, skip_logos, skip_cutscenes,
  fast_saves, fps_counter) once to the 0.2 rows' keys; Picture Fit is 4:3 and Fill is Screen; Resolution Scale goes to
  the nearest step (the 0.2 base 1280x480 has the same 480 lines; 1.5x goes to 2x); Vibration 1-100 % is On; Bloom + AO
  (`ssao`) is Bloom. A value still at its 0.1 default is not carried over, so the player gets the 0.2 default (Screen,
  Effects Off, the display's best scale step since 3v): 0.1 wrote every key once any one changed, and the owner chose (2026-12-19) to move only real
  choices. Unknown keys and values are left out; the old file stays as `player/settings-0.1.ini`.
- The 0.1.x `build/` folder in the player folder is deleted after the swap.
- Proof (headless, from the mounted DMG, throwaway HOME, M1 Pro): clean install 108 s, Rebuild 106 s, the game reaches
  the menu's movie; Stop after compile leaves only the install log and the empty player folder; Remove leaves only the
  saves and `player/` (on purpose); a copy of a real 0.1.5 install is "already installed", Rebuild (105 s) moves the
  saves and the settings and the game boots with them (2x, logos skipped). DMG 5.7 MB.

## Verification

- Play tests by the owner on an M1 Pro with a gamepad: New Game through Diagon Alley, the Hogwarts arrival and the first missions,
  saves and loading; on 2026-12-21 (0.2.0 tree, full screen, 4x) the castle, its grounds, the lake and the flying lesson:
  smooth, the lake as on the Xbox; each bug above came from a play test or its recording and was reproduced before the fix.
- Scripted runs (`RECOMP_PAD_SCRIPT` with buttons and sticks, `HP1_START_LEVEL`, loading saves from the title menu) for every fix:
  the arrival skipped in about a second, Ollivanders' scene in 1.7 s, the camera turned by the right stick at both frame rates.
- `tools/smoke.sh`: 75 s, the menu opened and closed, the last frame not black: OK.
- `tools/make_dmg.sh`: DMG 5.2 MB, `tests/dmg_no_game_code.sh` PASS (94 disc files, 44 content windows of 3.1 MB of code).
- A headless install from the DMG into a clean HOME (`HP1_NO_UI=1 HP1_IMPORT_ISO=… HP1_INSTALL_DIR=…`): copy 1.8 GB + check +
  lift + compile 27 files + link + icon = **1 min 44 s** on the M1 Pro; the installed app started from its player folder
  (`game/`, `player/`, `saves/`, `cache/`, `logs/hp1.log`), bridged 110 of 110 kernel imports, played the opening cutscenes and
  exited cleanly on the smoke timer.
- `tools/publish_check.sh`: PASS.

## Pitfalls (each cost a run)

- **A seed inside an instruction** cuts a function in two; its switch cases become fake functions without their tables.
- **A seed inside a function's body** (not inside an instruction) truncates its jump tables just the same: the lifter ends a
  table at the first arm outside the piece (the Ollivanders crash, 3h).
- **Widening a time hack** ("everything per frame 8x") broke a level transition that no test reached. Keep such changes to code
  a test reaches.
- **Sampling a video at 1 fps** hid which part of a scene was slow; 3 fps around the moment showed it.
- **zsh** reads `$t:shot` as a variable modifier: write `${t}` in generated scripts.
- **An apostrophe in the game's name** ("Sorcerer's") breaks single-quoted shell and AppleScript strings: the installer builds
  those with double quotes, and `osacompile` checks them.
- **Frame dumps at 4x are 11-20 MB each:** a long run of them filled the disk and later dumps came out black. Dump sparsely and
  delete them.
- **Pointer captures on a shared Mac:** `screencapture -C -R` of the game window's rectangle took other agents' game
  windows lying over it. Capture full screen, or check whose window is in front, before reading a pointer shot.
- **SDL from two threads.** sdl2-compat's pad list (`SDL_NumJoysticks`) has no lock. Only the thread that pumps SDL's events
  may open, close or enumerate pads; other threads read open ones.

## 3aa. The shared code from the porting kit (2026-12-23)

- The engine, the settings menu, the installer, the tools and their tests are now the porting kit's `shared/` tree,
  byte for byte (`kit.lock`, `tools/kit_sync.py` in the kit). `publish_check.sh` and `make_dmg.sh` run `tools/kit_check.py`,
  which fails when a shared file differs: change it in the kit, not here.
- **Enter was A and Start at once** (`games/hp1/options.cpp`): Start is P alone now; `game_table_checks.inc` refuses a key on
  two buttons. A settings file stores only keys that differ from the default, so 0.2.0 players get the new default.
- **Sound after a fast-forward** (a fault found in another port: the queue stays late): Skip Cutscenes
  here repeats game ticks and mutes; unlike that port's skip it does not move the audio chip to the game's clock, so it
  has no 8-times backlog of sound.
- **Replays on this tree** (2026-12-24): the proof recording (12,149 ticks) is identical on the code of 3aa and again with 3ab
  in; pictures at 19 fixed steps differ from the build before the pull only in the frame-rate digits. A 37,180-tick owner
  session is identical on the released 0.2.0 and on this tree.

## 3ab. A movie after a slowdown (2026-12-24)

- Symptom: after some seconds below full speed, a playing movie's sound broke into growing gaps, its picture nearly
  stopped, and it did not recover (found first in the Futurama port, then measured here).
- Cause: the XMV movie library keeps two clocks. Sound packets are timed by the real-time clock, pictures by D3D's vblank
  count (`D3DDevice_GetDisplayFieldStatus` 0x1934E0, one caller, XMV 0x1C44B9). The console's vblank never stops; ours
  drops the ticks it is late for.
- Fix (`hp1_field_status`, `games/common/movie_clock.h`): the count the movie reads is D3D's own at the first call and real time at
  59.94 Hz from there; the field turns with it. Proof runs (`HP1_SEED`) keep D3D's count.
- Evidence (`frontend.xmv`, the own game stopped 12 ms of every 32 ms for 15 s in the movie, sound captured 80 s):
  before, 2 runs, the picture stayed at 2 to 7 fps after the slowdown; captured in one: 39 gaps over 50 ms, 55.7 s
  together. After: 30 fps, the movie ends after its usual 59.9 s, 3 gaps (2.9 s) as in a run with no slowdown (2.8 s).

## 3ac. The final kit and 0.2.1 (2026-12-24)

- Shared code: the porting kit's commit 6abe594 (`kit.lock`). The guest heap now allocates in an order that does not
  depend on host scheduling, and the movie clock of 3ab is the shared `games/common/movie_clock.h`.
- Replays on this build: `o6-syn` identical over 12,149 ticks, the owner's recording over 37,180 ticks (3 level starts).
  The pictures at 19 ticks differ from the earlier build's only in the frame-rate counter. No new recording is needed.
- `tools/switchaudit.py hp1` (with `GAME_XBE`): 431 switches, 2 short, both in alias copies.
- The forced slowdown of 3ab, once more with the shared clock (a loaded Mac, so yes/no only): the picture was back at about
  30 fps within a second of the last stop and the movie came round after 65 s. No slow motion.
