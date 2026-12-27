# How the port was made: Harry Potter and the Sorcerer's Stone

**Status:** version 0.2.2. Playable; Quidditch and the later chapters are not tested.

Each problem of this port: what was seen, the cause, the fix as it is in the code, how it was proven, and the lesson. Facts about
the game's program come first. Section numbers are stable names (code comments and the game notes use them), so there are gaps.

## 1. The disc and the program

- Xbox, USA: title id `0x45410037`, XDK 5659, `default.xbe` of 3,264,512 bytes, entry `0x153DD1`, `.text` 1,570,612 bytes.
- The image is an XISO: `default.xbe`, 75 `.hog` archives, 18 `.xmv` movies, `disk.txt`; 1.8 GB.
- Tools that make disc images change a few bytes of `.text`, so its own stored digest does not match. `mac/xbe_check.py` compares
  the title, each section's size and stored digest, and the data of every other section (the list is in `games/hp1/game.json`).
- **Clock.** The world runs fixed 25 Hz steps (0.04 s, word `0x21B7DC`, never written by the game). A frame draws, presents, reads
  the 250 Hz stopwatch `[0x356C7C]` once and runs the steps that are due. The game asks for a flip on every vblank, so it already
  shows 59.94 pictures a second: there is nothing for a frame rate setting to do.
- **Picture.** 4:3 only. The colour surface is 1280×480 (twice the columns of 640×480), the 3D clipped to 452 lines.
- **Graphics chip use.** The game needs fixed-function lighting, texture coordinate generation with a texture matrix, the clip-range
  cull and depth clamp (`ZMIN_MAX_CONTROL` = 1), bump environment mapping and projective 3D texture modes (the lake).
- **Scenes** come in two kinds: separate cuts (`cut/hpmNN.hog`) with a skip of their own, and letterboxed scenes inside a level,
  which are level scripts with no skip.
- [HP-PS-Xbox-Recomp](https://github.com/MiddleDucky/HP-PS-Xbox-Recomp) by MiddleDucky, a port of the European version, helped
  to find some facts about the program; its addresses do not fit this one.

## 2. Lift and the XDK library

- The lifter turns the program into C. A first translation is about 6,000 functions.
- The XDK functions the runtime replaces (memmove, the D3D fence, vblank, PGRAPH and DAC palette handlers, the DirectSound DSP
  post, the AC'97 reset) are XDK 5659 builds of code written for 5849. `tools/sigmatch.py` found each by masked byte signature,
  one match each; `games/hp1/hooks.c` (`k_xdk`) binds them to the shared bodies in `engine/src/xdk`.
- Functions that only a pointer reaches, or that start right after a jump table, are not found by the static pass. They are
  listed in `games/hp1/seed_functions.json`, each with a note.
- **Stub check.** `tools/stubcheck.py` classes every stub of an unresolved target. `tools/relift.sh` stops when a stub is real
  code. `games/hp1/stubcheck.json` lists the two targets that are D3DX data decoded as code. `tools/switchaudit.py` checks that
  every jump table keeps all its arms.

## 3. Bring-up

Each was a black screen, a hang or a crash.

1. **A cutscene stayed on its loading screen.** Paths came out as `\Device\CdRom0\(null)a001_0001.banr`: XAPI keeps a table keyed
   by thread id, and every guest thread shared one thread object. Fix: each thread has its own TIB and KTHREAD
   (`bridge_thread_main`, `kthread_id.h`). Lesson: give guest threads real identities from the start.
2. **Black cutscene after loading.** `fucompi; lahf; test ah, 0x44; jp` picks "draw the scene or black", and `lahf` was built only
   after SSE compares. Fix: x87 compares set the flags `lahf` reads (`_lahf_value`, `lifter.py`).
3. **The main menu was invisible.** Its per-frame callback `0x23BD0` begins right after a jump table, which the disassembler read
   as code. Fix: a seed. Lesson: check that every seed is an instruction start and a real function start; one bad seed blacked out
   a whole scene.
4. **White walls, then black rooms.** The renderer had no fixed-function lighting. Fix: the chip's lighting per vertex, with the
   emission taken from the vertex colour in this game's pre-lit rooms (`mtl_translate.c`).
5. **Black hint boxes and save screens.** The game drew them, but the renderer rebuilt and cleared the screen surface in the middle
   of a frame (the 3D and the UI have different clip widths). Fix: a surface is reused, or grown with its pixels kept (`target_grow`).
6. **Tiled, then mirrored shadows.** Character shadows are projected with texture coordinate generation and a texture matrix,
   which passed through as plain coordinates. Fix: both are in the vertex shader; behind the projector (q <= 0) the lookup falls
   outside the texture.
7. **The kernel import scan overwrote code.** Words with the top bit set below the import table were taken for imports. Fix:
   only ordinals below 512 count (`thunk_marker.h`).
8. **x87 80-bit operands.** `fld`/`fstp` of an `m80` were lifted as a 4-byte load and as nothing. The C runtime loads π/2 that
   way in asin and acos. Fix: `recomp_ld_f80` / `recomp_st_f80`, with a lifter test.
9. **Texture borders.** Border addressing gave white or black instead of the stage's border colour. Fix: the pixel shader returns
   `SET_TEXTURE_BORDER_COLOR` outside [0, 1] (`xl_sample2`, `mtl_translate.c`).
10. **Movie frames were missed.** XMV movies are 640×480 linear textures in rotating buffers; a sampled hash missed some changes
    and showed an older frame. Fix: linear and palette textures are hashed in full (`texcache_digest`, `mtl_render.m`).
11. **LB and RB were swapped, and short presses got lost.** Fix: LB is White, RB is Black; presses are latched between two reads
    (`xinput_device.c`, `RECOMP_PAD_LATCH=0` turns it off). A scripted controller does not go through the latch.
12. **Abort when a controller disconnected.** The game thread rescanned the pads while the main thread changed SDL's unlocked pad
    list. Fix: the main thread opens and closes pads (`xbox_input_rescan`), readers take `g_pad_lock`. Proof: a stress run with a
    virtual pad that comes and goes (`RECOMP_PAD_HOTPLUG_TEST=<ms>`), about 1,600 cycles. Lesson: only the thread that pumps
    SDL's events may open, close or count pads.
13. **The stack drifted after a skipped wild call.** When the caller pops the arguments itself (`add esp, N`), the skip left the
    stack pointer N bytes high. Fix: `recomp_icall_skip_esp`.

## 3h. Crash after the Ollivanders cutscene

- **Seen:** `[ICALL] Failed to resolve VA 0x00042082`, `KeBugCheck`, then a crash in the script interpreter.
- **Cause:** `0x42082` is one arm of a 27-arm switch in `sub_00041D10`. Three seeds inside the function cut it in pieces, and the
  lifter ended the table at the first arm outside the piece.
- **Fix:** the seeds are gone; the switch has all 27 arms.
- **Proof:** stub check, smoke run, and the failing save played through the cuts into Hogwarts with no failed call.
- **Lesson:** a seed inside a function's body truncates its jump tables, not only a seed inside an instruction. Run
  `tools/switchaudit.py` after new seeds.

## 3i. Picture 4:3, 16:9 and Screen

- **TV shape.** The title reads the video setting once (`XGetVideoFlags` `0x18DD0B`). The hook clears the widescreen bit, so the
  title stays 4:3 while the host widens the picture (`games/hp1/view.c`).
- **3D, render only.** The camera's horizontal scale (`+0xE4`) is divided by aspect / (4/3) only during the passes that are seen:
  the world, the cutscene frame and the menus' 3D. The frustum is built from the same value, so culling matches. The spell
  lock-on (`0x153080`) and the boss slot pick (`0xBDF70`) read the scale outside the pass and keep the 4:3 value. Mirrors and
  render-to-texture views (the Mirror of Erised, the Fat Lady) keep 4:3.
- **2D.** All 2D is one stream in 640×480 (`0x1654E0`, flush `0x1655F0`). The HUD functions' elements go to the picture's edges,
  everything else stays in the 4:3 middle, full-width bars and fades stay full width, the movie frame and the loading picture get
  bars at the sides.
- **Proof:** a seeded walk replayed at 4:3, 16:9 and 16:10: step logs identical over 1,957 ticks; pictures of logos, cuts, menus,
  loading, play, hint box, pause and save screens with nothing cut or stretched. Not seen: the Mirror of Erised, the lock-on reticle.
- **No Square Pixels setting:** the game draws 1280 columns already, and square pixels would draw fewer.
- **No Detail Distance setting:** no character was ever hidden for distance in levels 6 to 10. `HP1_DETAIL=<percent>` is a
  research switch.
- **Lesson:** widen only the passes that are drawn; a camera value the game's logic reads must stay stock.

## 3j. Replays froze at a door (proof runs only)

- **Seen:** replays froze at the door after the save point behind Ollivanders.
- **Cause:** the load sync made every resource poll (`0x1686B0`) block. At one point the game polls while it holds the engine lock
  `0x35A93C`, which the loader thread needs to finish the load: a deadlock. Normal play only polls there.
- **Fix:** the kernel counts the guest critical sections a thread holds (`xbox_cs_held`). With a lock held, the poll answers "not
  loaded" and the sync waits at the next lock-free point (`hp1_poll_plan`, `hp1_load_settle`; unit test).
- **Lesson:** a tool that turns a poll into a wait must know which locks the caller holds.

## 3k. Wild calls and stack damage after many rumbles

- **Seen:** long runs of the game logged calls through pointers that are not code, then a hang. The targets differed from run to run.
- **Cause:** the rumble function `0x167A00` keeps its `XINPUT_FEEDBACK` on the stack, creates an event and never closes it. XInput
  references the event through a guest-object table that had 256 slots. From the 257th rumble the reference failed, the wait
  returned at once and the transfer completed into a dead stack frame.
- **Fix:** one object slot per handle (65,536, `ob_handle_obj.h`); the kernel's shadow-event table is hashed and twice that size
  (`ke_shadow_map.h`). Unit tests in `engine/tests/test_kernel_parts.c`.
- **Proof:** a recording of 40,434 ticks replays identical to the end with no failed indirect call (22 before).
- **Lesson:** the console never fails a kernel reference. Size runtime tables for games that leak handles.

## 3l. Black world after the Dark Arts class with Skip Cutscenes

- **Seen:** after the class the screen stayed black except the house points; the game went on.
- **Cause:** Skip Cutscenes runs the game tick `0x140CE0` several times a call. The game calls it only in play. One burst started
  a cut and then ran the script on inside it, to a help message whose end returns straight to play, past the cut's fade-in.
- **Fix:** a repeat runs only while the game mode is still 2, play (`hp1_ff_repeat`, `hooks.c` `sub_00140CE0`; unit test).
- **Proof:** the recording, replayed with the fix, plays the cut and then the message; the world is drawn to the end.
- **Lesson:** when you repeat a game function, check after each call that the game is still in the state that calls it.

## 3o. Flag reads with no source (lifter)

- **Cause:** blocks no path enters (bytes past a function's last `ret`) were lifted, and flags were not handed across calls or
  computed at 8 and 16 bits for `adc`/`sbb`.
- **Fix:** such blocks are not lifted; flags cross a call only where every path sets them exactly; an alias decoded inside an
  instruction is dropped. A stub that no lifted body calls is classed `unref` and does not stop the build. The reads left in this
  game are in D3DX data decoded as code and in alias entries; each gives a lift-time warning.
- **Proof:** lifter tests and identical replays of recordings.

## 3q. The lake: PROJECT3D without the divide by q

- **Seen:** the lake was grey noise from the broom and streaks on foot. The console draws it smooth and dark, with reflections.
- **Draw state:** a ripple pass (bump environment map into a 256×256 target), then the lake with three PROJECT3D stages, eye-linear
  texture coordinates and a texture matrix.
- **Cause:** the pixel shader sampled PROJECT3D at (s, t) without the divide by q.
- **Fix** (`mtl_translate.c`): mode 2 samples (s/q, t/q), as mode 1 does. The ripple pass needs, too: bump environment mapping,
  textures with signed channels, and the swizzled format `0x3A` (Q8W8V8U8), which had no decoder (`nv2a_texel.h`).
- **Proof:** replay shots: only the water changed; it looks like a recording of the console at the same places. Render tests in
  `engine/tests/test_mtl_translate.m`, decoder test in `test_kernel_parts.c`.
- **Not done:** 3D (volume) textures in mode 2 are sampled as 2D; the dot-product and BRDF modes are sampled as plain 2D. Signed
  channels on DXT textures, render targets and textures over 2048×1024 are not applied; the renderer logs
  `[MTL] signed channels ... read unsigned`. This game did not trigger it in the recordings.
- **Lesson:** a picture that is only noisy can be a coordinate fault, not a texture fault. Log the draw state first.

## 3r. Faults found by a code audit

Found by compiler warnings, clang-tidy, sanitizers and reviews, each checked in the code.

- Lifter: `movsx r32, bp/sp` zero-extended; narrow `mul`/`imul` wrote 32-bit results; shift counts were not masked to 5 bits;
  `div`/`idiv` read the divisor after writing EAX and divided narrow forms as 32-bit; `mul`/`imul`/`rol`/`ror` did not give
  the carry that later code reads. Tests `test_lifter_narrow_semantics.py`, `test_lifter_divshift_semantics.py`.
- Runtime: a DPC could read as idle while it was about to run (`dpc_busy.h`); the vertex shader could read past its constant
  file; a Mach port leak; unsafe cross-thread words (GPU semaphore, APU); the pad replay loader took bad rows.
- **Lesson:** run the unit tests and a replay under ASan, UBSan and TSan; compare lifted instructions against x86 results.

## 3s. Stutters: rumble waits, the event hand-off, lock overhead

Measured with `RECOMP_HITCH_PROF=<file>` and `tools/hitch_report.py` on replays of one recording.

1. **Rumble waits.** While the pad rumbles, the title waits for each report to complete, several times a frame. Each wait took an
   OHCI thread tick and then the next vblank. Fix: a DPC queued by the OHCI interrupt runs at once (`xbox_DpcQueueKick`), and
   the controller thread takes a pass as soon as the driver hands it work (`ohci.c`).
2. **`NtSetEvent` hand-off.** It waited the full 2 ms when the woken thread waited again at once. Fix: it watches the event's count
   of satisfied waits (`w32_event_wakes`); only a wait woken by that set counts. Test `test_win32_compat`.
3. **Guest lock overhead.** `pthread_setcancelstate` is a system call on macOS and ran at every kernel call. Fix: only around the
   condition wait (`guest_sched.c`).

- **Proof:** alternated timed replays: frames of 100 ms or more fell from 54 to 10 in the first 13,000 ticks, every replay identical.
- **Still there:** the boot and level loads stop the picture for a moment; the kick thread spins while the pushbuffer is busy; at
  high Resolution Scale the GPU is the limit, because render targets are loaded and stored whole at every pass.
- **Lesson:** take stacks of every thread in the slow frames before guessing.

## 3t. Guest registers in one thread-local block

- **Cause:** the guest registers were some 40 separate `__thread` variables. On macOS each one is reached through a call
  (`_tlv_get_addr`), about eight per lifted function; it was about half of the game thread's busy time in load frames.
- **Fix:** one `RecompCpu` struct per thread (`recomp_cpu.h`); the old names are macros for its fields. A function that keeps
  registers in C locals gets `#undef` and `#define` around them (`_unmacro_localized`, `translator.py`).
- **Proof:** the translated code is byte-identical apart from those lines; a recording replays identical; a pause of 600 ms
  at the boot went away. Level loads did not get shorter. Test `test_cpu_block.py`.
- **Lesson:** on macOS keep hot thread-local state in one block.

## 3u. A replay split after a loading screen inside a level (proof runs only)

- **Seen:** a replay differed from its recording right after a level script loaded a room.
- **Cause:** the loading screen has its own thread, which presents as fast as the host loads. Each present moved the lock's
  counter a vblank, so the world then caught up host time.
- **Fix:** in proof runs a present or pad read of another thread than the game's, after the level's first step, moves no vblank and
  is not counted (`hp1_present_is_frame`, `hp1_pad_read_held`, `clock.c`; unit test). Normal play is unchanged: the sign blinks
  and the world catches up.
- **Proof:** two replays of a new recording, identical over 12,149 ticks.
- **Lesson:** anything that counts host frames during a load breaks a replay.

## 3v. The mouse pointer and the first Resolution Scale step

- **Pointer visible over the game.** SDL2 hides it with macOS cursor rects, which apply only when the mouse moves. Fix: the SDL
  adapter tells the host (`overlay_host_cursor`), which calls `[NSCursor setHiddenUntilMouseMoves:]`, only while the pointer is
  over the game window (`apple_cursor_over_game`). Proof: full-screen captures with the pointer, before and after;
  `overlay/tests/sdl2_key_test.cpp`. A window with a still mouse was not captured.
- **The first step did not suit the display.** Fix: the default is the best step for the display (`default_scale_choice`), never
  above 3x (`GAME_SCALE_SMOOTH_MAX` in `games/hp1/game.cmake`), the highest step that held 60 fps in the heaviest room on an M1 Pro
  ([settings audit](settings-audit-hp1.md), section 4). `settings.ini` stores only what the player chose, so the default follows the
  display until then.
- **Lesson:** never write defaults into the settings file.

## 3w. Engine review findings

Shared engine faults, each with a test where one is possible:

- A shift or rotate by CL whose count is 0 must keep the old flags (`_shift_zero_sites`, `test_shift_zero_flags.py`). No such
  site is in this game.
- `KeTickCount` could go back (`ke_tick.h`: samples move it only forward).
- The guest memory check used the calling thread's TIB as the bottom of RAM (`GUEST_RAM_FIRST`, `guest_span.h`).
- The bump-environment formats of the ripple map and others had no decoder (section 3q).
- Signed channels are not applied to every texture kind; the renderer logs each case (section 3q).
- The hitch profiler joined two frames and sampled every frame at 30 fps (`hc_hitch_limits`, `hc_hitch_next`).
- A pad replay row with junk after a carriage return was accepted (`sl_pad_row`).
- A guest divide error is logged (`[DIV]`, `recomp_div_fault`) and execution goes on; the console would stop the title. No such
  line was seen in this game.

## 3x. Installer and settings safety

- A rebuild or a settings move refuses or waits while the game runs (`game_running`, `install_steps.sh`).
- Stop is refused once the last step starts, so a finished install is never reported as rolled back.
- **Left:** the game can be started in the second between the last check and the app swap; a failing `ps` counts as "not running";
  a game started by a relative path is not seen.

## 3y. Lifts, updates and checks

- **A stale or half lift was reused.** `.done` and `.lift_stamp` hold digests of the lifter, seeds, hooks and the XBE; a
  different stamp lifts again (`engine/tools/lift_stamp.py`), and `make_dmg.sh` refuses a stale lift. One lift or build of a game
  at a time (`lift_lock.sh`). The lifter's own intermediate folders are shared: do not lift two games at once.
- **Update from 0.1.x.** Its saves were in the data folder (`UDATA`, `TDATA`) and its settings had other keys.
  `games/hp1/installer/before_swap.sh` and `migrate.sh` move them after the app swap (merge, never overwrite);
  `migrate.pending` makes a failed move retry at the next install. Unit tests; a move cut short by a real Stop or kill was not tried.
- **Release checks** read each game's `games/<id>/game.json`, so the shared scripts name no game (`tools/game_patterns.py`,
  `tests/shared_neutral.sh`).

## 3z. Pixel shaders chosen per draw

- **Cause:** one pixel shader per combiner state tested at run time what the draw's registers already say (borders, clip range,
  alpha test, division by q). Layered scenes paid for it, and a shader with `discard` cannot skip covered pixels.
- **Fix:** the CPU picks the text from the registers (`xl_discard_var`, `xl_border_var`, `xl_prog_q_one`); the choice is part of
  the program key and of the record file.
- **Proof:** `test_mtl_translate` compares every choice with the plain shader, bit for bit; a recorded walk matched in every tick
  and picture. That w = 1 arrives as exactly 1 at each pixel was measured on the M1 Pro only.
- **Switches:** `RECOMP_MTL_PLAIN_PIXEL=1` (one shader for all), `RECOMP_MTL_NO_DISCARD=0`, `RECOMP_DRAW_STATS=1`.

## 3ab. A movie after a slowdown

- **Seen:** after some seconds below full speed a movie's sound broke into gaps, its picture nearly stopped and did not recover.
- **Cause:** the XMV library keeps two clocks: sound packets by real time, pictures by D3D's vblank count. The console's vblank
  never stops; ours drops the ticks it is late for.
- **Fix:** `GetDisplayFieldStatus` (`0x1934E0`) is wrapped: the count is D3D's own at the first call and real time at 59.94 Hz from
  there (`hp1_field_status`, `games/common/movie_clock.h`). Proof runs (`HP1_SEED`) keep D3D's count.
- **Proof:** with the game stopped 12 ms of every 32 ms for 15 s during `frontend.xmv`, the picture used to stay at 2 to 7 fps; now
  it is back at 30 fps and the movie ends after its usual time. Test `engine/tests/test_movie_clock.c`.
- **Lesson:** a movie timed by a vblank count needs a count that follows real time.

## 3ad. A movie could stop on a black screen

- **Cause** (shared sound chip code, `apu_vp.c`): DirectSound feeds a stream voice with two packet lists by turns. A voice that
  waited on an empty list reported it as done again and again. When the game filled that list at the same moment, a packet was
  taken as played that never was, and the sound, and the movie timed by it, stood still.
- **Fix:** a waiting voice reports no DONE; a list that the game empties while it plays still gets one
  (`engine/tests/test_apu_stream_wait.c`). A related fix: a voice that is on is never reported to the title as finished
  (`engine/tests/test_apu_idle_report.c`).
- **Proof:** not reproduced on demand. This game uses the stream code, and its movie voices wait on an empty list several times in
  a start, so the fault could happen here. 13 starts with the fix had no stop, and a recording kept the same game state.
- **Not certain:** one start before the fix showed no picture for 5 minutes; its log was not kept, so its cause is unknown.

## 4. Port features

- **Settings menu:** this game's rows are in `games/hp1/options.cpp`; each is in the [settings audit](settings-audit-hp1.md). The
  renderer's effects need a lower "this is a 3D scene" threshold here, because the rooms have 80 to 170 draws
  (`nv2a_mtl_set_scene_votes`, `view.c`).
- **Pause:** opening the menu in play presses the game's Start until its pause menu is up (`games/hp1/pause.c`).
- **Sticks** pass as they are: the port adds no dead zone and no range stretch (`game_stick_range`).
- **Skip Logo Movies** (`tweaks.c`): the movie player returns at once for the logo movies. A flag the boot reads stays as if the
  movie had played.
- **Skip Cutscenes:** a cut's own skip query (`0xD1550`) answers "pressed" once per cut, the arrival included. Scenes inside a
  level run the game tick 8 times a call, muted, with lines of speech stopped. The wand shuffle in Ollivanders steps once per
  drawn frame and gets an 8 times longer step. **Lesson:** an 8 times step for everything done per frame sent the game back to
  the title; change only the code a test reaches.
- **Skip Save Messages:** the storage messages wait in busy loops of 500 or 750 stopwatch units. The stopwatch answers "long
  enough" to exactly those loops, matched by their bytes.

## 5. Repository and installer

The repository is self-contained. `tools/kit.py` puts the lifter and the compiled runtime (no game code) into the installer,
`mac/build_game.sh` translates, compiles and links on the player's Mac, and `tests/dmg_no_game_code.sh` checks the DMG against the
disc. The code-window check skips padding: the game's sections hold zero runs that match any binary. The files listed in
`kit.lock` are the porting kit's; `tools/kit_check.py` fails when one differs.

## 6. How proofs are made

`HP1_SEED` fixes the random state and makes loading synchronous; the step lock moves the game's time by one vblank per frame.
`tools/record_play.sh` records a run and `--replay` compares the world state step by step. A replay proves the state, not the
picture: pictures are compared at fixed steps (`HP1_SHOT_STEPS`). Sound ends are taken from virtual time in proof runs
(`clock.c`). A replay paused by memory tools no longer follows its recording.

## 7. Traps that cost a run

- **Seeds** inside an instruction or a function's body cut functions and jump tables (3h).
- **An apostrophe in the game's name** breaks single-quoted shell and AppleScript strings: quote with double quotes.
- **zsh** reads `$t:shot` as a modifier: write `${t}` in generated scripts.
- **Frame dumps at 4x** are 11 to 20 MB each and fill a disk: dump sparsely.
- **Screen captures** can take another window lying over the game: capture the full screen or check the front window.

## 8. Limits and open points

- Not tested: Quidditch, the later chapters and the end; the Mirror of Erised with a wide picture; other Macs than an M1 Pro.
- The headlight of Hagrid's motorbike in the opening scene is a solid white beam at times. Whether the console shows the same is
  not known.
- Shadow strips by the barrels in Diagon Alley were seen once; the cause is unknown and they were not looked for again.
- Room echo of the sound chip is not computed.
