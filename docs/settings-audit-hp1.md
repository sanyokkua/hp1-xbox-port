# Settings audit (Harry Potter and the Sorcerer's Stone, Xbox, Mac port)

One line per row of the settings menu (`games/hp1/options.cpp`; the kit's core adds the Controls table and test, the folders,
About and Reset). The rule: a setting may only make the game better, never worse; what cannot be proven is off by default or
not offered; the original stays; choices rise from left to right, the original or off first (checked for every row by
`game_table_test`, which uses the kit's `row_order_problem`). Status words: `proven`, `partly` (what is missing is named).
The runs were on an Apple M1 Pro (16" MacBook Pro, 3456×2234 panel), macOS 27.

## 1. Method

- **Throwaway HOME** and an APFS clone of the game files for every run; `RECOMP_NO_DIALOG=1`; a smoke timer closes
  the window.
- **The seeded walk** (`docs/PORTING-hp1.md`, step lock): logos and cuts skipped, Start presses into New Game,
  `HP1_SEED=1234`, the pad tools from the second level start (level 6, Ollivanders in Diagon Alley). The walk was
  recorded once (`HP1_PAD_STEPS` → `HP1_PAD_RECORD`, 11 pad steps) and replayed (`HP1_PAD_REPLAY`) with one row at a
  non-default value. `HP1_STEP_LOG` writes one line per world tick (tick, game tick, level, mode, LCG, engine RNG
  hash, Harry's position and transform hash); runs are compared with `cut -d'|' -f1` over the lines both have.
- **Pictures at fixed steps:** `HP1_SHOT_STEPS=200,600,1000,1400` with `RECOMP_SHOT_PRESENTED=1` (the window's
  drawable, as the player sees it). Differences: mean |difference| per channel and the share of pixels that change by
  more than 8 levels per channel, against the default run at the same step.
- **Live:** `HP1_OVERLAY_SCRIPT` walks every section, changes the rows and takes `HP1_OVERLAY_SHOT` pictures; each
  change logs `[overlay] <row> = <value>` and the renderer its own line.

## 2. Replay results (logic unchanged)

Default replay against the recording: identical over 1,958 ticks. Each row below against the default replay:

| Row changed (value) | Compared ticks | Result |
|---|---|---|
| Resolution Scale (1x) | 2,085 | identical |
| Resolution Scale (4x) | 2,048 | identical |
| Resolution Scale (8x) with Vibration Off | 1,984 | identical |
| Anti-Aliasing (Off) | 2,085 | identical |
| Anisotropic Filtering (Off) | 2,085 | identical |
| Gamma (Modern) | 2,085 | identical |
| Gamma (Warm) | 2,085 | identical |
| Bloom (On) | 2,085 | identical |
| Master Volume (0 %) | 2,085 | identical |
| Show FPS (On, bottom right, Large) | 2,085 | identical |
| Vibration (Off) | 2,085 | identical |
| Keyboard as Controller (Always) | 2,085 | identical |
| Aspect Ratio (16:9, 16:10, 4:3) | 1,957 | identical (PORTING 3i) |

## 3. The rows

| Row (key) | Choices, default | Code | Proof | Status |
|---|---|---|---|---|
| Display mode (`RECOMP_FULLSCREEN`) | Window, **Full Screen** | host (`mac_main.c`) | the shared host row; the audit runs are in a window | partly: no live switch in this game's runs |
| Resolution Scale (`HP1_SCALE`) | 1x … 8x, **the display's best step, at most 3x** (the smooth-60 cap, section 4; 2x if the display is unknown) | renderer (`nv2a_vk_scale_pct`); labels, help and the first-run step from `overlay/core/resolution_scale.cpp` and the display's native pixels (`overlay_host_display_pixels`, read before the settings load) | base measured (section 4); live 2x → 1x → 2x: `[overlay] Resolution Scale = 1x  1280×480`, `[MTL] rendering at 1x`, back to 2x; the help in the shot names "1x = 1280×480 (SD). Best for this display (3456×2234 pixels): 5x"; replay identical at 1x and 4x; presented frame at step 600 differs from 2x by 5.9 % of pixels at 1x, 3.1 % at 4x; frame times in section 4. First run (no `settings.ini`, 16" MacBook Pro, cap 3x): `[MTL] rendering at 3x`, the row at `3x  3840×1440  2K` with "This is the best step for smooth 60 fps: this display (3456×2234 pixels) would need 5x to fill its 2234 lines, which drops frames in the busiest scenes"; Right gave 4x and "Best for smooth 60 fps: 3x; … Steps above 3x can drop frames there" (shots). `game_table`: 3x for 3456×2234 (capped), 3x for 2560×1440, 2x unknown, a saved `HP1_SCALE=200` kept | proven |
| Aspect Ratio (`RECOMP_SCREEN`) | 4:3, 16:9, **Screen** | Hor+ in `view.c`, 2D by the shared wideview | replay identical at 4:3, 16:9, 16:10; shots of play, cuts, menus, movies (PORTING 3i) | proven (live switch not exercised in a run) |
| Show FPS (`RECOMP_FPS_COUNTER`) | **Off**, On | renderer counter | live On: the counter shows "60" and "19"–"20" (ms, slowest frame of the second); the same 60 fps the step lock measures | proven |
| FPS Corner (`RECOMP_FPS_CORNER`) | **Top left**, Top right, Bottom left, Bottom right | renderer counter | live Top right → Bottom left → Bottom right, shot with the counter at the bottom right corner of the window | proven |
| FPS Size (`RECOMP_FPS_SIZE`) | Small, **Medium**, Large | renderer counter | live Large: shot with the larger numbers | proven |
| Anti-Aliasing (`HP1_FXAA`) | Off, **On** | post pass | live Off/On logged; at 2x Off changes 1.1 % of the pixels at step 600, 0.08 % at step 1000 (edges) | proven (small at 2x) |
| Anisotropic Filtering (`HP1_ANISO`) | Off, 2x, 4x, 8x, **16x** | renderer samplers | live 16x → 8x → 16x logged; Off changes 1.4 % of the pixels at step 600 (the slanted rug and floor), 0.04 % at step 1000 | proven (small; textures without mip levels do not change) |
| Gamma (`RECOMP_GAMMA`) | **Original**, Modern, Warm | post pass, after the title's ramp | the title loads an identity DAC ramp at boot and a near-identity one at each level load (`[xdk] DAC palette: r 0/127/254 …`; `[post] the title's gamma ramp applied at present`): Original keeps it (white tops at 254). Live Modern / Warm / Original: `[post] gamma modern` / `warm` / `original`; luma of the step-600 frame 36.5 (Original), 43.6 (Modern), 29.2 (Warm) | proven |
| Bloom (`RECOMP_EFFECTS`) | **Off**, On | post pass (`nv2a_post.m`), scene votes 40 / 16 (`view.c`) | `[post] scene effects ran in N of 600 frames`: Ollivanders 246, 488, then 600 of 600 in every later window; Hogwarts (level 20) 600 of 600. Presented frames Off against Bloom at the same steps: Ollivanders step 600 0.63 % of the pixels (the light shaft), step 1000 0.00 % (a dark room); Hogwarts steps 100 / 300 / 500 / 700: 4.9 / 0.0 / 2.6 / 2.4 % (glow round the torch and the bright window). The HUD is drawn after the effect. Live Off → Bloom logged | proven: subtle, only where a bright light is in view (the help says so) |
| Sharpening (`RECOMP_SHARPENING`) | **Off**, 25 … 100 % | present, `picture_colour.h` | picture test in the kit (`tests/post/run.sh`): at the default every result has the same checksum as before; other values equal the formula to 1 of 255 | proven: at one moment of play (step 1,200) 100 % changes 0.60 % of the pixels, two runs at the start value are equal; kept after a restart |
| Saturation (`RECOMP_SATURATION`) | 0 … **100** … 200 % | present, `picture_colour.h` | picture test in the kit (`tests/post/run.sh`): at the default every result has the same checksum as before; other values equal the formula to 1 of 255 | proven: at one moment of play (step 1,200) 200 % changes 33.4 % of the pixels, two runs at the start value are equal; kept after a restart |
| Warmth (`RECOMP_WARMTH`) | -100 … **+0** … +100 | present, `picture_colour.h` | picture test in the kit (`tests/post/run.sh`): at the default every result has the same checksum as before; other values equal the formula to 1 of 255 | proven: at one moment of play (step 1,200) +100 changes 17.7 % of the pixels, two runs at the start value are equal; kept after a restart |
| HDR (`RECOMP_HDR`) | **Off**, On | present, HDR drawable only on an HDR screen | formula checked in the same test; not yet judged by eye on an HDR screen | experimental |
| Ambient occlusion | not offered | renderer `RECOMP_AO` (tests only) | not tested in HP1: the same screen-space AO shaded flat floors in hard bands in NFS Underground 2 (kit pitfalls); without a band-free proof here it stays out | not offered |
| Master Volume (`RECOMP_VOLUME`) | 0 … **100 %** | APU output (`apu_output_safety`: volume, then a limiter linear up to 80 % of full scale) | 20 s of the same walk (from 40 s, `RECOMP_AUDIO_DUMP`): 100 % RMS -40.1 dBFS, peak -19.2 dBFS; 50 % RMS -46.2, peak -25.3 (-6.1 dB, as asked); live 100 → 90 → 100 % logged; replay identical at 0 % | proven |
| Mute (`RECOMP_MUTE`) | **Off**, On | APU output, gain 0 | table test: the row calls the mute and keeps the volume | partly: not heard in play |
| Vibration (`RECOMP_VIBRATION`) | Off, **On** | `xbox_pad.cpp`: Off hands the host 0 / 0 and stops a running motor, On plays the game's last speeds again (one lock with the game's reports); the game's rumble reports are taken as before | replay identical with Off; `RECOMP_RUMBLE_TRACE=1`: the game's report `PAD1: rumble 0000 0000` → `[pad] rumble port 0: 0000 0000 -> host 0 (Vibration Off)` / `-> host as asked`; live On → Off logged. No non-zero rumble was reached in the scripted runs | On: felt with a PS4 controller over Bluetooth. Off: proven to SDL, not felt |
| Keyboard as Controller (`RECOMP_KEYBOARD`) | Off, **Without a controller**, Always | kit input | replay identical at Always; the injected pad drives every run | partly: keys typed into the game need a person |
| Skip Logo Movies (`HP1_SKIP_LOGOS`, Tweaks) | **Off**, On | `tweaks.c` | `[logos] movies/ea_english.thp not played (Skip Logo Movies)` in every replay run | proven |
| Skip Cutscenes (`HP1_SKIP_CUTSCENES`, Tweaks) | **Off**, On | `tweaks.c` | `[cutscene] cut N skipped`, `fast-forward`, `back to normal speed after 0.1 s` in every replay run; the fast-forward repeats the game tick only while in play (PORTING 3l) | proven |
| Skip Save Messages (`HP1_SKIP_SAVE_MESSAGES`, Tweaks) | **Off**, On | `tweaks.c` | `[save] storage message wait skipped` (step lock: wait 4.23 s kept, 2.03–2.11 s skipped) | proven |

Built-in rows, seen in the live walk (shots): Controls (the Xbox pad diagram with White (LB) / Black (RB), the key table,
"Test controller and keys", "Keyboard keys: Reset to default"), Other (Game files, Saves, Logs: Open; About: the port's
version, "No game files are part of this port", the credits line, "Not affiliated with Warthog, Electronic Arts, Warner Bros.
or Microsoft", the SDL, Dear ImGui and Roboto licences; All settings: Reset to default), Exit Game and Close Menu. In every
shot the focused row stays above the help strip and the help is whole.

Rows the game does not get: **Square Pixels** (the title already draws 1280 columns; square surfaces would draw fewer,
PORTING 3i), **Detail Distance** (no character hidden for distance in levels 6–10), **Frame rate / 60 fps** (the title already
presents every vblank at 59.94 Hz), **Ambient occlusion** (above), **LFE / centre** (section 5).

**Stored values.** `settings.ini` holds a row only when the player chose it and it differs from the row's default when saved.
Untouched rows (Resolution Scale above all) follow their defaults on each start.

## 4. Resolution Scale: base size and steps

**Measured base (1x):** the title's colour surface is **1280×480** (`[GPU] surface 0x02494000 pitch 5120 clip
1280x452+0+14`: 1280 pixels of 4 bytes, the 3D clipped to 452 lines from line 14); a shot at 1x is 1280×480, at 2x
2560×960. The Xbox draws twice the columns of a 640×480 picture and narrows them to 4:3, so each step really draws
1280·N × 480·N pixels. Tiers go by lines, so the doubled columns change no tier and no best step.

| Scale | Render size | Tier |
|---|---|---|
| 1x | 1280×480 | SD |
| 2x (default when the display is unknown) | 2560×960 | HD 720p |
| 3x | 3840×1440 | 2K QHD 1440p |
| 4x | 5120×1920 | 2K QHD 1440p |
| 5x | 6400×2400 | 4K UHD 2160p |
| 6x | 7680×2880 | 4K UHD 2160p |
| 7x | 8960×3360 | 4K UHD 2160p |
| 8x | 10240×3840 | 4K UHD 2160p |

| Display | Native pixels | Picture lines | Best step |
|---|---|---|---|
| MacBook Pro 16" (the test Mac; the menu's help said so live) | 3456×2234 | 2234 | 5x (2400 lines) |
| MacBook Air 13" | 2560×1664 | 1664 | 4x (1920) |
| Full HD 1080p | 1920×1080 | 1080 | 3x (1440) |
| 2K QHD 1440p | 2560×1440 | 1440 | 3x (1440, exact) |
| 4K UHD | 3840×2160 | 2160 | 5x (2400) |

The picture uses the display's full height at every Aspect Ratio choice on 16:9 and 16:10 displays (Hor+ widens, the height
stays), except 16:9 on a 16:10 display, which uses `width × 9/16` lines; the help follows the Aspect Ratio row.

In a quiet corridor (Hogwarts level 20, a torch, M1 Pro, in a window) 2x, 4x and 8x held 59.9 to 60.1 frames a second in
10-second windows with a p99 of at most 19.8 ms. The frame is paced to the vblank, so this shows no headroom, only that no step
drops frames in that scene.

**The smooth-60 cap.** The first-run step is the display's best step but never above the highest step that
held 60 fps in the heaviest room of a long recording: `GAME_SCALE_SMOOTH_MAX` in `games/hp1/game.cmake` (a per-game
value; shared code only takes it as a parameter). Method: that recording replayed (first 7,000 ticks, other settings
as recorded: FXAA, 16x, Bloom, Aspect Ratio Screen, in a window) one run at a time,
`RECOMP_FRAME_CSV`; the heaviest room is flips 15,500-17,500 (where 8x fell to 13-15 fps). Every replay was
identical to the recording. Threshold: p99 at most 17.5 ms and no second under 57 fps in that room at normal system load
(load average under 7). M1 Pro, 16" MacBook Pro:

| Scale | Run (load avg) | p95 ms | p99 ms | frames > 16.9 ms | slowest second | seconds < 58 fps |
|---|---|---|---|---|---|---|
| 1x | 1 (11.2) | 16.9 | 17.0 | 4.1 % | 59 fps | 0 of 32 |
| 2x | 2 (9.2) | 16.9 | 17.0 | 4.3 % | 58 fps | 0 of 32 |
| 2x | 3 (5.1) | 16.9 | 16.9 | 3.9 % | 59 fps | 0 of 32 |
| 3x | 1 (12.5) | 25.8 | 33.4 | 8.0 % | 44 fps | 11 of 34 |
| 3x | 3 (4.2) | 16.8 | 16.8 | 0.3 % | 59 fps | 0 of 32 |
| 3x | 4 (3.7) | 16.9 | 17.0 | 4.0 % | 57 fps | 1 of 32 |
| 4x | 1 (not logged, ~12) | 58.5 | 75.7 | 27.9 % | 16 fps | 24 of 47 |
| 4x | 3 (4.6) | 16.9 | 25.0 | 7.3 % | 55 fps | 3 of 32 |
| 5x | 2 (6.1) | 33.4 | 33.9 | 27.6 % | 31 fps | 16 of 38 |
| 5x | 4 (3.7) | 50.1 | 58.6 | 28.0 % | 19 fps | 23 of 46 |
| 6x | 1 (not logged, ~12) | 75.0 | 83.4 | 29.8 % | 13 fps | 33 of 56 |

Cap: **3x** (it passes at normal load; its one heavily loaded run failed, as 1x and 2x did not). 4x fails even at normal
load. With the strict "no second under 58 fps", the cap would be 2x (3x run 4 had one second at 57: one 34-ms frame). The cap is for the first run only, every step stays selectable. Not measured: other
Macs (a faster GPU could hold more; the help says "drops frames in the busiest scenes", not "on this Mac"). The table was not measured again after
the pixel shader came to be chosen per draw (PORTING 3z).

## 5. Sound: speaker routing (R6)

`RECOMP_APU_BIN_STATS=1` (each busy mix bin's RMS every 5 s, every voice's eight routes when they change) over: the
boot logos, the menu, the intro cut hpm01 and the New Game cuts hpm02 / hpm03 (150 s, nothing skipped); the level-6
walk with Ollivander's speech; Hogwarts (level 20). In every 5-s window the only busy bins are **b0 and b1** (front
left / right), -27 to -58 dBFS. The title's voices route to b0 / b1 (mono and stereo, -6 dB or less); four voices
(v040–v043) are set up across all 32 bins at -6 dB and never make a bin busy. Nothing goes to LFE (b3) or the centre
(b2), and the 3D bins (6–9) stay silent. **Decision:** the shared stereo mix, which drops LFE, loses nothing
in HP1, so HP1 needs no LFE setting and gets none. Level check of the mix (music and speech, 20 s, section 3, Master
Volume): -40.1 dBFS RMS, peaks -19.2 dBFS, far below the limiter's knee.

## 6. Controls: what each button does

From the game itself: its hint box names **Back** as the Remembrall and **A** as Continue; its menus show
**A** Select and **B** Exit; in play the HUD shows Y, X, B and A with the action or spell of the moment beside them, and
dims the button pressed (all four reach the game); **Start** opens its pause menu (`games/hp1/pause.c`); the left stick
walks Harry (the recorded walk), the right stick turns the camera. In an idle test (Hogwarts level 20 and Ollivanders,
each button held 12 world ticks, `HP1_PAD_STEPS`, step log and presented shots before and after each press) White,
Black, both triggers, the D-pad and both stick clicks changed nothing: Harry's position and transform hash stayed the
same and no picture changed. They are listed as "No use seen in play"; a test in a level with a spell target or a
ledge may still find a use. White and Black are the pad's LB and RB. The D-pad drives the menus; the arrow keys are on
the D-pad and on the left stick, so they walk Harry too.

## 7. Controllers used and what is still open

The game is played with a PS4 controller over Bluetooth, and vibration works. The audit runs used injected input only
(`RECOMP_PAD_SCRIPT`, `HP1_PAD_STEPS`, `HP1_PAD_REPLAY`). **Still open with a real controller:** the live controller test
(diagram lights, stick dots, triggers, the "The game receives" line) and the pad glyphs per family; Vibration Off; LB / RB as
White / Black in play; keys typed into the game (Keyboard as Controller, Without a controller and Always); the use, if any, of
White, Black, the triggers and the stick clicks in later levels.

## 8. Not verified / open

- Display mode was not switched between Window and Full Screen in an audit run of this menu.
- The mouse pointer in a **window** with a still mouse was not captured (PORTING 3v).
- The smooth-60 cap (3x) is measured on one Mac (M1 Pro) in one room of one recording; full screen at 3456×2234 was not
  measured (the replays run in a window, the render scale sets the GPU cost).
- No non-zero rumble was reached by script, so Vibration Off is proven on a zero report and by its code path.
- The About line "Build …" shows the commit CMake saw at configure time.
