# Harry Potter Sorcerer's Stone for Mac

*Harry Potter and the Sorcerer's Stone* (Warthog / Electronic Arts, 2003), the original Xbox version, running natively on Apple
Silicon Macs.

**Version 0.2.1.** Experimental, worked on when time allows; **not actively supported**. You need
your own disc image; this repository holds no game code or data.

## What it is

The game's own program, translated from the Xbox's x86 code into C and compiled for your Mac. It is not an emulator: there is no
virtual Xbox, the game runs as a normal Mac app, with the disc's own levels, voices, music, cutscenes and movies. On top of that it
has the things that make it play well on a Mac:

- **Resolution** up to 8x the Xbox's. The menu shows each step's size and what it is (HD, Full HD, 2K, 4K). Until you
  choose one, the game starts at the step that suits your display, but no higher than 3x: the highest step that kept a
  steady 60 fps in the busiest room on an M1 Pro.
- **Picture:** 4:3, 16:9 or Screen (the default: your display's shape, up to 16:9). The wide views show more of the world at the
  sides (Hor+) with the HUD at the screen's edges; the game's logic is unchanged (the same recorded play gave the same game
  at 4:3, 16:9 and 16:10).
- Anti-aliasing, sharper textures at an angle (anisotropic filtering), gamma, an optional bloom.
- **A settings menu over the game** (Back + Start or F1).
- **Controller and keyboard**, with rumble; the keyboard can act as a controller.
- **Tweaks:** skip the logo movies, skip cutscenes, no wait on the "do not switch off" storage messages.
- **An installer app** that checks your disc, builds the game, and can stop, rebuild or remove it. It upgrades a 0.1.x install
  and moves its saves and changed settings.

**Status (2026-12-24):** played from New Game through Diagon Alley, the arrival at
Hogwarts, the first missions, the castle and its grounds, the lake and the flying lesson on it, with saving and loading, on an M1
Pro with a gamepad: smooth, and the lake looks as on the Xbox. The game has **not been played from start to finish**: Quidditch
and the later chapters are untested.

- Apple Silicon and **macOS 15 or newer** only, and only the **Xbox USA disc** (the European edition has another program and
  would need its own build; the installer refuses it).

How it was made, step by step: [docs/PORTING.md](docs/PORTING.md). Changes per version: [CHANGELOG.md](CHANGELOG.md).

## Requirements

- An Apple Silicon Mac with macOS 15 or newer.
- Apple's Command Line Tools (the installer checks and tells you how to get them). Xcode is not needed.
- Your own disc image (ISO) of the **USA Xbox release** of *Harry Potter and the Sorcerer's Stone*.

Measured requirements: to be measured before release. What has been measured: a clean install from the DMG took 1 min 48 s on an
M1 Pro (copy of the disc's 1.8 GB, check, translation, compile, link).

## Install and play

Nothing of the game is included: the installer builds it on your Mac from your disc.

1. Download `Harry-Potter-Sorcerers-Stone-<version>.dmg` from [Releases](https://github.com/sanyokkua/hp1-xbox-port/releases)
   (or build it with `tools/make_dmg.sh`, see below), open it. **Harry Potter Sorcerer's Stone Installer** runs right from the
   disk image: copying it to Applications is not needed. It is not a launcher: once the game is installed you can delete it;
   open it from the DMG again to rebuild or remove the game.
2. **Open it.** The installer isn't notarized by Apple, so the first time macOS refuses. Close that message (don't move it to the
   Trash), go to **System Settings > Privacy & Security**, scroll to the message about it, click **Open Anyway** and confirm.
3. **Drop your disc image** on the window, or click Choose. The installer checks that it is the USA disc before anything is
   written. If Apple's Command Line Tools are missing, macOS offers to install them: click Install, and the installer goes on
   when they are there.
4. **Check where it goes** and press **Install**. It copies the game's files, translates the game's program to C, compiles it and
   builds the app. A window shows how far it is. You can press **Stop** at any time: it removes what it wrote.
5. **Harry Potter Sorcerer's Stone** is put in Applications (in `~/Applications` when Applications isn't writable). Play it
   from there. You can delete the disc image afterwards. Opening the installer again offers **Rebuild** (keeps your saves and
   settings), **Remove** (keeps your saves and settings unless you tick the box) and **Show info**.
6. **Installed 0.1.x?** Open the new installer: over a 0.1.x install it shows **Rebuild**, which does not ask for the disc again.
   Your saves move from `game/UDATA` to `saves/xboxrecomp/UDATA`, and only the settings you had changed go to the new settings
   menu; the others take the new defaults (the old file stays as `player/settings-0.1.ini`).

### Controls

**A controller** works as on the Xbox: anything macOS knows (Xbox, PlayStation, MFi), with rumble. Connect it before or while
the game runs. The sticks have a small dead zone, so a pad that rests a little off centre doesn't move Harry or the camera. The
buttons are the game's own Xbox layout (spells on X, Y and B; jump and act on A). A modern pad's bumpers stand in for the original
controller's White and Black buttons: **LB is White, RB is Black** (as in xemu).

**The keyboard** drives the game when no controller is connected (Controls > Keyboard as Controller can make it always or
never). The keys can be changed in the settings menu (Controls):

| Key | Xbox controller | In the game |
|---|---|---|
| W A S D, arrows | left stick, D-pad | walking; menus |
| Space, Enter | A | select, the action shown beside it |
| Esc, Backspace | B | back, the spell shown beside it |
| Left Shift / F | X / Y | the spells shown beside them |
| Q / E | White / Black | no use seen in play |
| Z / X | left / right trigger | no use seen in play |
| Tab | Back | the Remembrall (your tasks) |
| P | Start | the pause menu |
| I J K L | right stick | the camera |

### The settings menu

Open it with **Back + Start** together on a controller, or **F1** (on a MacBook **fn+F1**, unless the F-keys are set as standard
keys) or **Cmd+,**. While the menu is open the game gets no input. The menu has the pages Graphics, Sound, Controls, Tweaks and
Other. Up and Down choose, Left and Right change, **B** (Esc) goes back. The mouse reaches everything; its pointer shows only
while the menu is open. Under the list, the chosen
setting says what it does, what you will see and what to watch out for. Every setting changes at once, except where marked.

| Page | Setting | Choices (default in bold) |
|---|---|---|
| Graphics | Display mode | Window, **Full Screen** (F11 also switches it) |
| | Resolution Scale | 1x (1280×480) to 8x (10240×3840), each with its size and tier (2x HD, 3x 2K, 5x 4K); **the best step for your display, at most 3x** (the highest step that held 60 fps in the busiest room on an M1 Pro; 2x when the display is unknown); higher steps can be chosen. The help names the chosen step's picture, e.g. "3x = 3840×1440 (2K QHD 1440p)", and the best step for the display and for smooth 60 fps |
| | Picture | 4:3 (the Xbox's), 16:9, **Screen** (your display's shape, up to 16:9): wider views show more at the sides; menus, movies and hint boxes stay 4:3 in the middle, the in-game icons go to the edges |
| | Show FPS, FPS Corner, FPS Size | **Off**; Top left; Medium |
| | Anti-Aliasing | Off, **On** |
| | Anisotropic Filtering | Off, 2x, 4x, 8x, **16x**: little change at 2x scale and above |
| | Gamma | **Original**, Modern (brighter), Warm |
| | Effects | **Off**, Bloom |
| Sound | Master Volume | 0% to 100%, **100%** |
| Controls | Vibration | Off, **On** |
| | Keyboard as Controller | Off, **Without a controller**, Always |
| | Pad diagram, key list, Test controller and keys, Reset keys | |
| Tweaks | Skip Logo Movies | **Off**, On: no Warner Bros. and EA logos at the start (read at start: restart the game) |
| | Skip Cutscenes | **Off**, On: cutscenes end at once; scenes inside a level run fast-forward and muted for a second or two |
| | Skip Save Messages | **Off**, On: no extra wait on the "do not switch off" storage messages when saving, loading or starting a new game |
| Other | Game files, Saves, Logs; About; Reset all settings; Exit Game | |

The base of Resolution Scale is what the game itself draws at 1x: 1280x480 (it draws twice the columns of a 640x480 picture and
narrows them to 4:3). No Ambient Occlusion row (it can band and was not proven here), no Square Pixels and no Detail Distance row
(the title already draws 1280 columns; no run showed a character hidden for distance) and no Frame Rate row (the game already
runs at 60 fps). The game's own sliders for music, speech and effects are in its **Options**. Proof for each row:
[docs/settings-audit.md](docs/settings-audit.md).

### Saving and quitting

The game saves the way it always did: from its pause menu (Save Game) and at its save points. To quit, use **Exit Game** in the
settings menu (it asks first), **Cmd+Q**, or close the window. Progress since your last save in the game is lost, as when an Xbox
is switched off.

### Your files

Everything is in `~/Library/Application Support/Harry Potter Sorcerer's Stone/` (`game/`, `saves/` and `logs/` can be
elsewhere if you changed them at install; `paths.ini` says where):

| File or folder | What |
|---|---|
| `install.json`, `paths.ini` | the installer's record; where the game's files, saves and logs are |
| `game/` | the disc's files |
| `saves/` | the game's saves (`xboxrecomp/UDATA/`) and the Xbox hard disk the runtime models |
| `player/` | `settings.ini` (the settings menu) |
| `cache/` | the shader cache |
| `logs/` | `hp1.log` (the last five runs) and the installer's logs (Other > Logs opens the folder) |

To remove the game, open the installer and choose **Remove**.

## Known issues and limits

- **The later chapters are untested** (Quidditch, the end); the game has not been played from start to finish.
- **Skip Cutscenes** fast-forwards scenes inside a level instead of skipping them, so a line of speech in such a scene is cut
  short; a cutscene the game has never played before is skipped too.
- **The movie fix of 0.2.1** is measured only with a slowdown forced by a test
  ([docs/PORTING.md](docs/PORTING.md) 3ab).
- **One open difference in a proof run:** a shot inside Ollivanders' cutscene of one intermediate build differed slightly from the
  old build's (no visible change, same game state); the final build matched. Timing variance inside cutscenes, not tracked down
  ([docs/PORTING.md](docs/PORTING.md) 3m).
- **Short pauses remain when a level loads** (the game's own loading work: two or three frames of about 0.13 s at a level
  start). The long stutters while the controller rumbles and the half-second pause at the boot are fixed
  ([docs/PORTING.md](docs/PORTING.md) 3s, 3t).
- **At Resolution Scale 8x the heaviest room of the test drops to 13-15 fps** for about 30 s (measured on an M1 Pro): the
  graphics card is the limit there (123-168 ms a frame; 3-4 ms at 1x). A lower scale is faster; which scale stays smooth
  there: 1x to 3x keep 60 fps, 4x dips to 55 fps, 5x to 19 (owner's session replayed, 2026-12-21). The game therefore starts
  at 3x at most; on a faster Mac you can choose more.
- **Only the USA Xbox disc.** The European edition has another program and is refused.

If something breaks, the log (Other > Logs) says where; please attach it to an issue.

## Screenshots

| | |
|---|---|
| ![The lake from the castle walls](docs/screenshots/lake-from-the-walls.webp) | ![The flying lesson over the lake](docs/screenshots/flying-over-the-lake.webp) |
| The lake from the castle walls | The flying lesson, over the lake |
| ![Flying through the rings over the castle roofs](docs/screenshots/flying-lesson-rings.webp) | ![A hall in Hogwarts](docs/screenshots/hogwarts-hall.webp) |
| Through the rings over the castle roofs | A hall in Hogwarts |
| ![A dark attic: the game asks for the Lumos spell](docs/screenshots/dark-attic-lumos.webp) | ![A cutscene with Hagrid](docs/screenshots/cutscene-hagrid.webp) |
| A dark attic: time for Lumos | A cutscene with Hagrid |
| ![A garden with a fountain](docs/screenshots/garden-fountain.webp) | ![The settings menu, Resolution Scale](docs/screenshots/settings-resolution-scale.webp) |
| A garden with a fountain | The settings menu: Resolution Scale at the first-run step |

Frames from the owner's play test of 0.2.0 (2026-12-21) on a 16" MacBook Pro (M1 Pro), full screen, Picture Screen,
Resolution Scale 4x, Gamma Modern, Bloom; the settings menu from a test run at its first-run step, 3x. Cropped to 16:10 (the frame-rate counter
left out).

## How it works

The Xbox runs the game's program, an x86 file called `default.xbe`, on an Intel CPU with Microsoft's kernel and an NVIDIA
graphics chip. A Mac has none of these, so:

- **The program is translated once, on your Mac.** xboxrecomp's translator (Python) reads `default.xbe`, finds its functions
  (about 6,000) and writes each as a C function. Apple's compiler turns that C into ARM code. The download holds none of the game.
- **A runtime stands in for the Xbox.** What the game asked of the Xbox's kernel (threads, files, saves, timers) is done with
  macOS. The memory layout is the Xbox's own, so the game's pointers work unchanged.
- **Graphics:** the game still writes the Xbox graphics chip's command lists. The runtime reads them and this project's Metal
  renderer draws them on your Mac's GPU at a higher resolution, with the picture effects on top. For this game the renderer
  learned the chip's fixed-function lighting and its projected shadows.
- **The game clock (step lock):** the game's frames are paced at 59.94 Hz, so the game runs the same at every setting.
- **Sound:** the Xbox's audio chip is emulated (xemu's code) and played through SDL. The game decodes its own movies.
- **Hand-written parts:** a few dozen functions are replaced or wrapped by hand in `games/hp1/` (`hooks.c`, `clock.c`,
  `view.c`, `pause.c`, `tweaks.c`): the wide view, the pause, the step lock, the logo and cutscene skips. They are written from
  facts about this game, not from other ports' code.

## Architecture

### From your disc to the app (once, when you install)

```mermaid
flowchart LR
    ISO["your disc image<br/>(Xbox, USA)"] -->|"read-only check"| GAME["the disc's files<br/>Application Support"]
    GAME -->|"default.xbe"| LIFT["xboxrecomp's translator<br/>(Python + Capstone)"]
    LIFT --> C["the game's code as C<br/>27 files"]
    C --> CLANG["clang<br/>(Command Line Tools)"]
    KIT["installer kit: the runtime, the Mac host,<br/>the game's hooks and the settings menu, compiled; SDL"] --> CLANG
    CLANG --> APP["Harry Potter Sorcerer's Stone.app"]
```

### While you play

```mermaid
flowchart TB
    subgraph mac["Mac host (engine/src/apple, overlay/)"]
        EV["main thread: window, keyboard,<br/>controllers (SDL)"]
        MENU["settings menu (overlay/)"]
        PLAYER["player folder, settings.ini"]
    end
    subgraph game["the game (translated to C)"]
        CODE["the game's functions<br/>+ hand-written hooks (games/hp1)"]
    end
    subgraph runtime["Xbox runtime (engine/xboxrecomp)"]
        KRN["kernel: threads, files, saves, timers"]
        LOCK["step lock (engine/src/common)"]
        PAD["controller (USB pad)"]
        APU["audio chip (from xemu)"]
        PB["graphics command lists"]
    end
    EV --> PAD --> CODE
    EV -->|"Back+Start, F1"| MENU
    CODE --> KRN
    LOCK --> CODE
    CODE --> APU --> OUT["SDL sound"]
    CODE --> PB --> MTL["Metal renderer<br/>+ picture effects"]
    MENU -->|"drawn over the frame"| MTL
    MTL --> SCREEN["your screen"]
```

### The repository

| Folder | What |
|---|---|
| `engine/` | shared code: the runtime and translator (`xboxrecomp/`), the Mac host (`src/apple/`), boot, pad and step lock (`src/common/`), the XDK library hooks (`src/xdk/`). It names no game |
| `games/hp1/` | this game: hooks, step lock, Picture, pause, tweaks, dev tools, settings table (`options.cpp`), seeds, game facts (`game.json`) |
| `overlay/` | the porting kit's settings menu (Dear ImGui and the Roboto font) |
| `installer/`, `mac/` | the installer app and the scripts it runs on your Mac (disc copy and check, build, icon, app, settings upgrade) |
| `tools/` | for developers: dependencies, release build, boot check, play, recording and replay, the DMG, the publish check |
| `tests/` | the DMG holds no game code or data; the shared engine names no game; tests of the scripts |
| `docs/` | how the port was made, the settings proofs, screenshots |

Everything the port is built from is in this repository; nothing is downloaded at build time but SDL's pinned source and
Capstone (pip). The repository and the DMG hold no game files and no translated code.

### Build from source (macOS, Apple Silicon)

```sh
brew install cmake ninja
python3 -m venv .venv && .venv/bin/pip install 'capstone<6'
python3 mac/copy_disc.py --game hp1 <your .iso> game/hp1   # the disc's files, checked
tools/build_deps.sh                   # SDL3 + sdl2-compat -> build/deps
GAME_XBE=game/hp1/default.xbe tools/build_release.sh hp1   # translate and build -> build/release/hp1
RECOMP_NO_DIALOG=1 tools/smoke.sh hp1 75   # boot check with frame dumps
tools/play.sh hp1                     # play this build (its own player folder)
tools/make_dmg.sh <your .iso>         # the installer DMG, checked by tests/dmg_no_game_code.sh
ctest --test-dir build/release/hp1    # the game's unit tests
installer/test.sh                     # the installer's tests (temp folders only)
```

Check the exact options of each script at its top. Lift audits after every lift: `tools/stubcheck.py hp1`,
`tools/switchaudit.py hp1`. Proof runs (`HP1_SEED`, `HP1_STEP_LOG`, `HP1_PAD_RECORD` / `HP1_PAD_REPLAY`,
`tools/record_play.sh hp1 <dir>`) and the other switches are in [AGENTS.md](AGENTS.md) and [docs/PORTING.md](docs/PORTING.md).
The installer without a window: `HP1_NO_UI=1` with `HP1_IMPORT_ISO=<image>` and `HP1_INSTALL_DIR=<folder>`. Disc check:
`python3 mac/xbe_check.py <default.xbe>`.

## Documentation

| Document | What |
|---|---|
| [CHANGELOG.md](CHANGELOG.md) | changes per version |
| [docs/PORTING.md](docs/PORTING.md) | how the port was made: each problem, its cause, the fix and the evidence |
| [docs/settings-audit.md](docs/settings-audit.md) | how each setting was proven in the running game, and the replay matrix |
| [AGENTS.md](AGENTS.md) | for developers and coding agents working on this repository |
| [porting kit](https://github.com/sanyokkua/porting-kit) | the method, the installer and settings-menu templates, and the lessons from this and the other ports |

## Thanks

This port is built on other people's work. Its shared engine is the one of the
[FlatOut port](https://github.com/sanyokkua/flatout-xbox-port) (0.2.0), which took it from the
[NFS Underground port](https://github.com/sanyokkua/nfsu-xbox-port). The engine is shared with the
[Chamber of Secrets port](https://github.com/sanyokkua/hpcos-xbox-port), which took it from this one; the two Harry Potter games
are by different studios and have different engines, only the Xbox platform stack is shared.

| Project | Author | What it gives this port | License |
|---|---|---|---|
| [xboxrecomp](https://github.com/sp00nznet/xboxrecomp) | sp00nz | the Xbox translator and runtime | MIT |
| [nfsu1-sw](https://github.com/antoxa2584x/nfsu1-sw) | antoxa2584x (Anton Artemov) | how an Xbox game is translated, and the lifter and runtime fixes that remain in the shared engine (the kernel and timing code are rewritten and ours) | no license file; used with credit under this project's GPL-3.0-or-later |
| [nfsu2-ios](https://github.com/myUdav4iik/nfsu2-ios) | myUdav4iik | generic engine changes in `engine/xboxrecomp`, as far as they remain (the renderer and Mac host here are written from scratch). Up to 0.1.6 this port ran on its Apple host and Metal renderer | no license file; as above |
| [nfsu1-android](https://github.com/cherepavel/nfsu1-android) | cherepavel | ideas behind runtime fixes in the shared engine (our code is written from descriptions) | GPL-3.0-or-later |
| [HP-PS-Xbox-Recomp](https://github.com/MiddleDucky/HP-PS-Xbox-Recomp) | MiddleDucky | facts about this game (hidden functions, the controller, the save signing, the logo movies). Versions up to 0.1.6 carried code that followed theirs; since 0.2.0 none of their code is here | MIT (nothing copied) |
| [xemu](https://github.com/xemu-project/xemu) | xemu team | the audio chip in xboxrecomp | LGPL-2.1-or-later |
| [reUndr-ps5](https://github.com/bystritskiy/reUndr-ps5) | bystritskiy | the idea of the disc check by the executable's section digests | MIT |
| [Dear ImGui](https://github.com/ocornut/imgui) | Omar Cornut | draws the settings menu | MIT |
| [Roboto](https://fonts.google.com/specimen/Roboto) | Google | the settings menu's font | Apache-2.0 |
| [Capstone](https://github.com/capstone-engine/capstone) | Capstone team | reads the x86 code for the translator | BSD-3-Clause |
| [SDL](https://github.com/libsdl-org/SDL), [sdl2-compat](https://github.com/libsdl-org/sdl2-compat) | SDL team | window, input, controllers, sound | Zlib |

Earlier versions (up to 0.1.6) also drew on [nfsu2-sw](https://github.com/antoxa2584x/nfsu2-sw) by antoxa2584x,
[NFSU2Deadware](https://github.com/LeoDeadware/NFSU2Deadware) by LeoDeadware and the settings menu design of
[SpeedBreaker](https://github.com/SpeedBreakerProject) by project(u); that code was replaced by the kit tree in 0.2.0; they are
named here for those versions.

Other ports in this series: [Chamber of Secrets](https://github.com/sanyokkua/hpcos-xbox-port),
[FlatOut](https://github.com/sanyokkua/flatout-xbox-port), [NFS Underground](https://github.com/sanyokkua/nfsu-xbox-port),
[NFS Underground 2](https://github.com/sanyokkua/nfsu2-xbox-port), [NFS Hot Pursuit 2](https://github.com/sanyokkua/nfs-hp2-ps2-port).

The license texts are in [LICENSES/](LICENSES/) and in the installer; details in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## License

GPL-3.0-or-later as a whole ([LICENSE](LICENSE), [NOTICE](NOTICE)). The installer, the settings menu, `games/hp1/` and the
parts of `engine/` written for this project (named in [NOTICE](NOTICE)) are MIT. The files of nfsu1-sw and nfsu2-ios that remain
keep their authorship and have no license file upstream. **If you reuse this code, keep the credit to those projects and their
links.** xboxrecomp's xemu parts stay under the LGPL-2.1: the installer links them on your Mac, so they can be relinked with
your own versions.

## Legal notice

Unofficial fan project, not affiliated with or endorsed by Warner Bros., Warthog, Electronic Arts or Microsoft. Harry Potter characters,
names and related indicia are trademarks of and © Warner Bros. Entertainment Inc.; the game was developed by Warthog and published by Electronic Arts Inc.;
Xbox is a trademark of Microsoft. This repository and its releases contain no game code and no game data: you need your own
legally obtained copy of the game, and the game is built from it on your own Mac.
