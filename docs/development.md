# Development

Build, run, test and release. How the parts fit together: [Architecture](architecture.md). Rules: [AGENTS.md](../AGENTS.md).

## What you need

- A Mac with Apple Silicon, macOS 15 or newer, Apple's Command Line Tools and [Homebrew](https://brew.sh).
- Your own disc image of a supported version ([game notes](games/hp1.md#supported-discs)).

## Build and run

From the root of the repository. Disc files go to the ignored folder `game/<id>/`.

```sh
brew install cmake ninja
python3 -m venv .venv && .venv/bin/pip install 'capstone<6' pytest
tools/build_deps.sh                                          # SDL into build/deps
/usr/bin/python3 -IB mac/copy_disc.py --game hp1 <disc image> game/hp1
GAME_XBE=game/hp1/default.xbe tools/build_release.sh hp1   # translate and build
HOME=<throwaway folder> tools/play.sh hp1                   # play this build
```

After a change to the seeds or the translator:

```sh
tools/relift.sh hp1                                         # full translation again (after a first build), stub check, rebuild
RECOMP_GEN_DIR="$PWD/build/gen/hp1" .venv/bin/python tools/stubcheck.py hp1
.venv/bin/python tools/switchaudit.py hp1
```

## Tests

```sh
ctest --test-dir build/release/hp1
RECOMP_NO_DIALOG=1 tools/smoke.sh hp1 75                    # start the game; look at the pictures it saves
tools/record_play.sh hp1 <folder>                           # record a run
tools/record_play.sh --replay hp1 <folder>                  # IDENTICAL, or where it differs or stopped
installer/test.sh
.venv/bin/python -IB -m unittest discover -s tests -p 'test_*.py'      # needs capstone
.venv/bin/python -IB -m unittest discover -s games/hp1/tests -p 'test_*.py'
(cd engine/xboxrecomp && ../../.venv/bin/python -m pytest tools/recomp tools/disasm)
```

A replay compares the state of the game, not the pictures. Compare builds or settings one change at a time. How the proof tools work:
the comment at the top of `engine/src/common/steplock.c`, and `games/hp1/clock.c` for this game.

## Diagnostics

| Variable | What it does |
|---|---|
| `HP1_NO_UI=1` | the installer without a window |
| `HP1_IMPORT_ISO`, `HP1_INSTALL_DIR`, `HP1_DATA_DIR` | its disc image, app folder, data folder |
| `HP1_ACTION` | `install`, `rebuild` or `remove` |
| `HP1_DELETE_SAVES=1` | `remove` also deletes saves and settings |
| `HP1_STOP_AFTER=<step>` | stop after an install step (only without a window) |
| `HP1_OVERLAY_SCRIPT="<seconds>:<action>,..."` | drive the settings menu |
| `HP1_OVERLAY_SHOT=<prefix>` | start of the file names for its `shot` actions |
| `RECOMP_NO_DIALOG=1` | a fatal message goes to the error output, not to a window |
| `RECOMP_GAME_DIR` | the folder with the game's files (a test run) |
| `RECOMP_WINDOW=<w>x<h>`, `RECOMP_FULLSCREEN=0` | window size in points; start in a window |
| `RECOMP_SMOKE_SECONDS=<n>` | quit by itself after n seconds (1 to 600) |
| `RECOMP_SHOT_EVERY=<seconds>`, `RECOMP_SHOT_DIR=<folder>` | save the picture again and again; with `RECOMP_SHOT_PRESENTED=1` as the player sees it |
| `RECOMP_GL_DUMP=<prefix>,<every n>` | save every n-th frame; movies are counted on their own |
| `RECOMP_FPS_LOG=1`, `RECOMP_FRAME_CSV=<file>` | frame times |
| `RECOMP_HITCH_PROF=<file>` | samples what each thread did in slow frames; read it with `tools/hitch_report.py` |
| `RECOMP_PAD_SCRIPT`, `RECOMP_PAD_PRESS` | scripted controller input |
| `HP1_SEED=<hex>` | fixed random state and synchronous loading, for proofs only |
| `HP1_STEP_LOG=<file>` | one line per game tick |
| `HP1_PAD_STEPS`, `HP1_PAD_RECORD`, `HP1_PAD_REPLAY`, `HP1_PAD_FROM` | scripted, recorded and replayed controller |
| `HP1_SHOT_STEPS=<ticks>`, `HP1_SHOT_DIR=<folder>` | pictures at these ticks; with `RECOMP_SHOT_PRESENTED=1` as the player sees them |
| `HP1_STALL=<tick>:<ms>` | a forced pause at a tick |
| `HP1_START_LEVEL=<n>` | load level n (6 to 75) once the first level has run for 3 seconds |
| `HP1_SYNC_LOADS=0` or `1` | synchronous loading off or on; on by default only with `HP1_SEED` |
| `HP1_SYNC_LOADS_UNTIL=<tick>` | end synchronous loading at this tick: a replay follows its recording up to there, then runs as normal play |
| `HP1_STEPLOCK=0` | give the game the real clock, for comparisons |
| `HP1_SCRIPT_TRACE`, `HP1_CUT_TRACE`, `HP1_ENG_TRACE`, `HP1_PEEK`, `HP1_MEMSNAP` | research tools, described in `games/hp1/devtools.c` |

With a throwaway `HOME` the installer refuses `/Applications`: set `HP1_INSTALL_DIR` too.

## Make the installer

```sh
tools/make_dmg.sh <disc image>   # into build/dmg/; checks that no game code is inside
```

It needs a finished release build of the current, committed state.

## Release

1. Change the version in `VERSION`, `installer/installer.json` and `README.md`, and write `CHANGELOG.md`.
2. `python3 tools/kit_check.py .` and `tools/publish_check.sh`.
3. In the porting kit: `/usr/bin/python3 -IB tools/docs_check.py --release <this repo>`.
4. Make the installer, install from it with a throwaway `HOME` and `HP1_INSTALL_DIR`, play.
5. Push, tag and release only after explicit approval.

The full list: the porting kit's [release-and-installer.md](https://github.com/sanyokkua/porting-kit/blob/main/docs/release-and-installer.md).
