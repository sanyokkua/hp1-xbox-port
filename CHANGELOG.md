# Changelog

## 0.2.1 (2026-12-24)

### Fixes

- Movies no longer slow down and lose their sound after the Mac was busy.
- Enter is only the A button now; it also pressed Start and could open the pause menu. Start is P. Keys you changed stay.
- Changing Picture no longer shows a stretched frame.
- The delay between a press and the picture no longer grows during long play.
- The game keeps its speed when its window is covered.
- A sound can no longer be left out because another one is waiting.
- A settings change that could not be saved is tried again when you quit.
- Exit Game waits for a save that a slow disk holds up.

### Improvements

- Less work for the graphics chip where smoke, fire or menus cover the screen, most of all at a high Resolution Scale.
- Installer: Remove does nothing while the game runs.
- Installer: Rebuild and Remove in a copied install no longer touch the files of the original.
- macOS lists the game under adventure games.

### Technical changes

- The engine, settings menu, installer and tools now come from one shared code base (porting-kit), the same in all Xbox ports.
- The game's code is translated by the newer translator, which follows the Xbox processor more exactly.
- The game's memory is laid out the same way at every start.

Already installed? Open the new installer and choose **Rebuild**: it does not ask for the disc again. Your saves and settings stay.

## 0.2.0 (2026-12-21)

- A new installer (the porting kit's own Mac app): it shows each step with its time, can be stopped (it then removes
  what it wrote), and later offers Rebuild, Remove (saves and settings stay unless you tick the box) and Show info.
- Installed 0.1.x? Open the new installer and choose **Rebuild**: it does not ask for the disc again. Your saves move from
  `game/UDATA` to `saves/xboxrecomp/UDATA`, and the settings you changed are carried over to the new settings menu once; the others take
  the new defaults (the old file stays as `player/settings-0.1.ini`; settings that no longer exist are left out).
- New **Picture** setting: 4:3, 16:9 or Screen (default, your display's shape up to 16:9). The wider views show more of the
  world at the sides in play, cutscenes and the menus' 3D; the lightning bolt, button icons and Remembrall move to the
  screen's edges; menus, the pause and save screens, hint boxes, movies and the loading picture keep their 4:3 shape in
  the middle. The game plays exactly as at 4:3 (proven by replaying the same walk at every shape).
- The Picture row from before (Fit/Fill, after a restart) is gone; Picture now applies at once.
- Developer recordings (`tools/record_play.sh`) no longer freeze when Harry walks through the door after the save point
  in Ollivanders. Normal play was not affected.
- Developer recordings no longer split after a loading screen inside a level (the room load after a scene): in those
  runs the load takes no game time and the loading screen's pad reads are not counted. Recordings made before with such
  a load replay with `HP1_LOAD_VBLANKS`. Normal play was not affected.
- Fixed random hangs and memory damage in long sessions: after a few minutes of controller rumble the game's
  rumble requests finished into freed memory (and after about an hour its rumble wait would never end).
- Fixed a black screen (only the house-points shield visible) after the Defence Against the Dark Arts class with Skip
  Cutscenes on: the fast-forward no longer runs the game on inside a cut it started.
- Fixed a small leak: textures read as render targets without alpha were kept alive after use.
- The lake now looks as on the Xbox: a smooth, dark blue-teal surface with the hills and sky softly reflected, instead of
  grey noise from the broom and grey streaks on foot. The renderer now divides the lake's projected texture coordinates
  as the Xbox's GPU does; it also draws bump-mapped (rippled) texture stages and signed textures now.
- Code audit fixes (no change to how the game plays; docs/PORTING.md 3r): the recompiler now treats a few rare
  instruction forms exactly as the console does (sign extension from bp/sp, byte and word multiply, shift counts of 32
  and more); the game's millisecond clock can no longer step back; a Mach port reference is no longer leaked on every
  memory query; the GPU-busy check, the GPU semaphore and the audio start no longer race between threads; smaller
  fixes in the controller handling, logs and developer tools. After a review of those fixes: divides read their
  divisor before changing EAX and report a divide by zero instead of undefined C, multiplies set the overflow flags
  where the game reads them, shifts by a count that masks to zero change nothing, and the GPU-busy check takes no lock.
- Engine review fixes (no change to how the game plays; docs/PORTING.md 3w): a shift by a register count of 0 keeps
  the flags of the instruction before it (no site in this game); the game's millisecond clock is kept strictly
  forward from the Mac's 64-bit count, through its 49.7-day wrap; the GPU semaphore's memory check no longer depends on
  the calling thread; the event hand-off ends only on the waiter it was for; the hitch profiler's limits follow the
  frame rate and it reports each frame on its own; a developer replay refuses a pad row with junk after a CR.
- The lake's ripple map (and other textures in the swizzled A8B8G8R8, B8G8R8A8, R8G8B8A8, G8B8 and R6G5B5 formats)
  is now read instead of drawn as one flat colour; the lake looks the same as before (its ripples are
  a few colour levels at most).
- Fixed long stutters (frames of 130-200 ms, every two or three frames) while the controller rumbles: the game waits for each
  rumble report, and the answer now comes within a millisecond or two instead of a frame. Loading is quicker too (a
  wake-up spin of 2-3 ms per signal is gone), and the game thread does less work per frame. The game plays exactly as
  before (proven by replaying the recorded session).
- The recompiled code reaches the game's processor registers with one lookup per function instead of about eight: the
  game thread does about 15% less work, and the half-second pause during the boot is gone. Level loads still take two or
  three frames of about 0.13 s. The game plays and looks exactly as before (proven by replaying the recorded session).
- The game window is titled "Harry Potter Sorcerer's Stone" (was "NV2A (Metal)").
- A clock fix from the review of those changes: when the Mac had been up for close to 49.7 days (the last minute before its
  millisecond clock wraps), the game's tick count could stay at 0 until the wrap.
- Resolution Scale starts at the best step for your display (the smallest that fills its height: 3x on a 1440p monitor,
  2x when the display is unknown), but no higher than 3x, the highest step that kept 60 fps in the busiest room of a long
  session on an M1 Pro (a 16" MacBook Pro's display would want 5x), until you choose one; a step you chose, also one carried over from
  0.1.x, is kept. Each choice shows its size and tier ("3x  3840×1440  2K"), and the help names the chosen picture
  ("5x = 6400×2400 (4K UHD 2160p)") and says when it is the best step. 1440p is called "2K QHD 1440p".
- Resolution Scale keeps following your display until you choose a step: settings.ini now holds only the settings you
  changed (a setting put back to its default is removed), so a new display or a new default reaches untouched settings.
- With 16:9 and Square Pixels the scale labels show the real picture width (shared code; this game keeps square pixels off).
- The installer: Stop is greyed out once the last step (Finish) begins, so a Stop can no longer report a rollback after
  the new version is in place; it refuses (or waits for) a running game before it changes the app or moves the settings;
  if only the record of a rebuild cannot be written, the game stays in place and the installer says so.
- In a window, the pointer is hidden only over the game, not over the menu bar or other windows.
- The mouse pointer is hidden over the game at once, also when the mouse does not move: before, it stayed in the middle
  of the screen after the start and after switching to full screen until the mouse moved or the menu was used. It shows
  only while the settings menu is open, and is hidden again after Cmd+Tab back and window size changes.
- README: new screenshots from the 0.2.0 play test (the lake, the flying lesson, the castle, the settings menu).
- Engine fixes shared with the Chamber of Secrets port (the shared engine is equal in both again). The game plays and looks
  exactly as before (proven by replaying recorded sessions, byte-identical lifted code). What HP1 uses of them: the XDK
  clear-value latch, and a render target read through a format without alpha now reads alpha 1. The rest does not reach HP1 yet:
  - lifter: every arm of a jump table keeps its extent, and entries that opened on a flag nothing set are dropped (five unused
    alias entries; no lifted function body changed);
  - renderer: the NV2A fog unit (linear, exp, exp2), W-buffer depth (and ambient occlusion on it), frame dumps that compose the
    video overlay (HP1's movies are drawn as textures, so none);
  - kernel and host: the live bridge handle count is logged at each new peak, the clear-value pair is latched for the next
    clear, the game's region and the main-thread and vblank counters are known to the game layer, the window is titled with the
    game's name, the pad's stick range can be learned per game (HP1: as before), the installer's `copy_rest` copies loose files at
    a disc's root (HP1: not used);
  - audio and executor: the fast-forward clock for the audio chip and a switch to drop an executor draw (HP1 uses neither);
  - `AGENTS.md` for the repository (status, layout, build, proof runs, rules).
- Lifter: branches on CPU flags that nothing in the lifted code set now get them (code past a function's end is no longer
  lifted, `adc`/`sbb` give the overflow flag and the 8/16-bit carry, flags handed back from a call where that is exact);
  shared with the Chamber of Secrets port. The game plays exactly as before (recorded sessions replay identically).
- Credits (NOTICE, THIRD_PARTY_NOTICES.md, LICENSES/) follow the 0.2.0 tree: the engine is the FlatOut port's, so nfsu2-sw's and
  NFSU2Deadware's code and the SpeedBreaker menu design are gone. HP-PS-Xbox-Recomp is credited for facts only (its controller
  and logo-skip code was replaced by code written from facts in 0.2.0), its and NFSU2Deadware's licence texts are dropped, and
  our own MIT text is added.

## 0.1.6 (2026-11-29)

- Fixed a crash right after the cutscene in Ollivanders (wand shop) in Diagon Alley.
- Installed an earlier version? Open the new installer and choose **Rebuild**: it does not ask for the disc again, and your
  saves and settings stay.

## 0.1.5 (2026-11-28)

- Fixed the picture being stretched wider than the game draws it: with Picture set to Fit you now see the game's 4:3
  picture with bars at the sides.
- Removed the Frame Rate setting from the settings menu: the game already runs at 60 fps, so it changed nothing.
- Installed an earlier version? Open the new installer and choose **Rebuild**: it does not ask for the disc again, and your
  saves and settings stay.

## 0.1.4 (2026-11-26)

Two renderer fixes found in the Goblet of Fire port. Nothing in the game's own code or data changed.

- Movies: every new movie frame is now shown. Before, about one frame change in 700 went unnoticed and the picture showed a
  frame from four frames earlier for a moment (a tiny jump back, a few times a minute).
- Full screen: the first frames after going full screen fill the whole screen instead of only its top-left part.
- Installed an earlier version? Open the new installer and choose **Rebuild**: it does not ask for the disc again, and your
  saves and settings stay.

## 0.1.3 (2026-11-25)

Graphics, speed and install fixes found in the Prisoner of Azkaban port. Nothing in the game's own code or data changed.

- Faster: shaders compile with a newer Metal language, so a new effect seen for the first time in play stalls the frame for
  42-184 ms instead of 126-747 ms (less stutter).
- Graphics: decals and wall-paint layers sit at the right depth (the polygon offset now follows the 2x render scale); depth
  is clamped per pixel, so a surface crossing the near plane no longer tilts or flickers, and pixels outside the depth range
  are dropped as on the Xbox; the alpha test rounds as the Xbox does (fewer shimmering cut-out edges); reflection, normal and
  sphere-map textures are generated; palette textures that change are noticed (the cache compared a sample, now every byte);
  surfaces facing away from the eye are no longer lit from the wrong side.
- Drawing: small batches of one or two vertices and inline-vertex batches are drawn instead of dropped (no effect seen in the
  routes played so far). Stencil operation 0 now means "set to zero" (this game never uses the stencil test).
- System: the Xbox region query answers NTSC-M, as on a US console.
- Build tools: the translator keeps more real code when it meets data that looks like a call; the stand-in check covers the
  XDK code sections; `tools/immscan.py` finds code reached only by an immediate value (none in this game).
- Every change has an off switch for testing (`RECOMP_MTL_ZSLOPE=0`, `RECOMP_MTL_TEXGEN_MAPS=0`, `RECOMP_INLINE_FF=0`,
  `RECOMP_MTL_LANG=0`, `RECOMP_MTL_ZCLAMP_PIXEL=0`, `RECOMP_MTL_ZCULL=0`, `RECOMP_MTL_STENCIL_ZERO=0`, `RECOMP_ATEST_ROUND=0`,
  `RECOMP_FF_FLIP_NORMALS=1`).
- Installed an earlier version? Open the new installer and choose **Rebuild**: it does not ask for the disc again, and your
  saves and settings stay.

## 0.1.2 (2026-11-24)

Engine fixes from the Harry Potter Chamber of Secrets port:

- Renderer: textures with border addressing get the stage's own border colour (the fragment shader returns
  `SET_TEXTURE_BORDER_COLOR` outside [0, 1]); Metal samplers only have black or white borders.
- Controller: **LB is White, RB is Black** (they were swapped; as on the original controller and in xemu). The keyboard keeps
  Q = White, E = Black. A press shorter than one of the game's frames is still seen, and held for at least two reads.
- Runtime: the file handle table is locked (two threads opening files at once could share a slot); a read on a handle that
  was just closed ends the file instead of failing as a disc error; an event set hands the CPU to the thread it wakes, as
  on the Xbox (a lost wake-up hung CoS at a loading screen).
- Renderer: no copy of a render target that stays bound on a stage no shader reads (CoS: 24 -> 60 fps).
- Log: one `[metal]` line each for border addressing, W-buffer depth and fog-unit use.
  HP1 uses neither W-buffer depth nor the fog unit (both not ported).
- Runtime: a skipped wild indirect call at a site whose caller pops its own arguments (`add esp, N`) pops only the
  return address (esp was left N bytes high). Timers signal before their DPC and inside the timer lock, and a set resets
  inside it (a lost wake-up); 256 timer slots, a log when none is free. Reads, writes and waits hold their object, so a
  close on another thread no longer frees it in use; a handle closes once; handle slots are handed out next-fit (65536);
  a read or write at an offset is one `pread`/`pwrite` (two threads on one handle got each other's bytes). A Ke object
  shadow whose memory now holds the guest's own event is dropped. The heap refuses a size larger than itself (it rounded
  to 0).
- Lifter: 38 functions the disassembler missed are seeded. The lifter had given them empty bodies, so callers that
  jumped to a shared exit (`pop edi; pop esi; ret`) got their stack and registers back wrong. `tools/stubcheck.py`
  (run by the new `tools/relift.sh`) fails when a stub is real code.
- Controller: the app no longer aborts when a controller disconnects. sdl2-compat keeps its pad list without a lock, and
  the game's thread looked for pads again while the main thread did the same. Pads are now opened and closed on the main
  thread only; the game's thread just reads them.

## 0.1.1 (2026-11-23)

- Lifter: x87 80-bit operands (`fld`/`fstp` of a 10-byte value) were read as 4-byte floats and not stored at all. The C
  runtime's asin/acos load π/2 that way, which in the Chamber of Secrets port turned the player 90° when the stick pointed
  straight along an axis. Now converted exactly (`recomp_ld_f80` / `recomp_st_f80`); 21 loads and 4 stores in this game.

## 0.1.0 (2026-11-22)

First release: the Xbox USA disc of *Harry Potter and the Sorcerer's Stone*, built on the player's Mac.

- Base: the engine of the NFS Underground 2 port (nfsu2-sw with nfsu2-ios's Apple host and Metal renderer, NFSU2Deadware's Mac
  patches), with its NFSU2-only parts removed; this game's facts from HP-PS-Xbox-Recomp.
- The game: the logos, the intro, the menus, New Game through Diagon Alley, the Hogwarts arrival and the first missions at
  Hogwarts; saves and loading; controller (with rumble) and keyboard.
- Engine fixes for this game: one thread object and id per game thread (the loader's paths), x87 compare flags for `lahf` (black
  cutscenes), functions hidden behind jump tables seeded, fixed-function lighting and pre-lit rooms on Metal, a surface no longer
  rebuilt mid-frame (black menus and message boxes), projected shadows (texture generation, the texture matrix, no copies behind
  the light), the kernel import scan.
- In-game settings menu (Back + Start, F1 or Cmd+,): Display, Graphics (anti-aliasing, anisotropic filtering, bloom and ambient
  occlusion, gamma), Audio, Input (vibration, keyboard), Tweaks and Advanced. Tweaks: Skip Logo Movies, Skip Cutscenes (story
  cuts skipped, scenes inside a level fast-forwarded and silent), Skip Save Messages (no pause on the storage messages).
- A radial dead zone on the sticks (pads that rest off centre no longer push the camera or Harry).
- Everything the port is built from is in the repository (`engine/`): no download at build time.
- The app keeps everything in `~/Library/Application Support/Harry Potter Sorcerer's Stone`; logs in `logs/`.
- Installer DMG (no game code): imports the disc image, checks `default.xbe` by its section digests (images differ in a few
  media-patched bytes), lifts and compiles the game with Apple's Command Line Tools, puts the app in Applications. macOS 15+.
