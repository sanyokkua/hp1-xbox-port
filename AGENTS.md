# AGENTS.md: Harry Potter and the Sorcerer's Stone (Xbox) for Mac

*Harry Potter and the Sorcerer's Stone* (Xbox, USA, 2003, Warthog / Electronic Arts, XDK 5659, title id `0x45410037`)
as a native Apple Silicon macOS app by static recompilation: xboxrecomp's lifter turns the game's `default.xbe` into C,
a runtime stands in for the Xbox (kernel, NV2A, APU, USB pad), a Metal renderer and a Mac host run it. The player
supplies their own disc image; the DMG holds no game code. Read [README.md](README.md), then
[docs/PORTING.md](docs/PORTING.md) (cause, fix, evidence for every step), [docs/settings-audit.md](docs/settings-audit.md)
(every settings row and its proof) and the porting kit (https://github.com/sanyokkua/porting-kit): `docs/platforms/xbox.md`,
`docs/migration.md`.

This is **not** Chamber of Secrets' engine (CoS Xbox is Eurocom, XDK 5028). Only the platform stack is shared with
[hpcos-xbox-port](https://github.com/sanyokkua/hpcos-xbox-port): a fix in `engine/`, `overlay/`, `installer/`, `mac/`
goes to both repos and is proven in each.

## Status (2026-12-21: 0.2.0 not released; 0.1.6 is the last release)

| Area | State |
|---|---|
| Engine, lifter, renderer | the kit's 0.2.0 tree, plus the shared fixes from the CoS migration (fog unit, W-buffer, clear-value latch, switch-arm extents, flag reads with no source: dead blocks, adc/sbb OF, certified flag hand-over across calls), the lake (PROJECT3D divide by q, PORTING 3q), the code audit (3r), the stutter fixes (3s) and guest registers in one thread-local block (3t); HP1 replays identical with them |
| Boot, movies, menus, saves | work; owner play tests: New Game through Diagon Alley, the Hogwarts arrival, the first missions, the lake and the flying lesson (2026-12-21: smooth, lake as on the Xbox), saving and loading |
| Game speed | step lock at 59.94 Hz on by default (`games/hp1/clock.c`); seeded recordings replay identically (a 40,434-tick owner session, `docs/PORTING.md` 3j-3l) |
| Settings rows, Picture 4:3 / 16:9 / Screen | replay-proven (`docs/settings-audit.md`, PORTING 3i); Resolution Scale starts at the display's best step, capped at the measured smooth-60 step (3x, `game.cmake`), and names each step's tier; the mouse pointer only over the open menu (PORTING 3v) |
| Tweaks | Skip Logo Movies, Skip Cutscenes, Skip Save Messages |
| Installer, DMG | kit SwiftUI installer; upgrade from 0.1.x (Rebuild) moves saves and changed settings |
| Not tested | Quidditch and the later chapters; the European disc (another program) is refused |

## Layout

- `engine/`: shared code. `xboxrecomp/` runtime and lifter; `src/apple/` Mac host; `src/common/` boot, pad, step lock;
  `src/xdk/` XDK library hooks. It names no game (`tests/shared_neutral.sh`).
- `games/hp1/`: `game.cmake`, `game.json`, `lift.env`, `seed_functions.json`, `stubcheck.json`, `hooks.c` (hand-written
  replacements the lifter reads), `clock.c` (step lock), `view.c` (Picture), `tweaks.c`, `pause.c`, `options.cpp`,
  `devtools.c` (proof tools), `hp1_logic.h` and its tests.
- `overlay/`, `installer/`, `mac/`, `tools/`, `tests/`, `docs/`.

## Build and test

- Python: `.venv` with `capstone<6`. Lift and build: `GAME_XBE=<xbe> tools/build_release.sh hp1` (lifts into
  `build/gen/hp1` once); after a seed or lifter change `tools/relift.sh hp1`. Deps: `tools/build_deps.sh`.
- Tests: `ctest --test-dir build/release/hp1`; `installer/test.sh`; Python tests from the repo root:
  `python3 -IB -m unittest discover -s tests -p 'test_*.py'`; lifter tests: `engine/xboxrecomp/tools/{disasm,recomp}/test_*.py`.
- Smoke: `RECOMP_NO_DIALOG=1 GAME_DIR=<extracted game> tools/smoke.sh hp1 75`. Look at the frame dumps: a run can pass
  and still draw the wrong picture.
- Lift audits after every lift: `tools/stubcheck.py hp1` (0 real code), `tools/switchaudit.py hp1`, `tools/ptrscan.py hp1`
  (review aid), no `if (_flags` outside D3DX data decoded as code (`sub_001F20D0`) and warned alias entries (PORTING 3o).
- Proof runs: `HP1_SEED`, `HP1_STEP_LOG`, `HP1_PAD_RECORD/REPLAY`, `HP1_STALL`, `HP1_SHOT_STEPS` + `HP1_SHOT_DIR`
  (`RECOMP_SHOT_PRESENTED=1`), `HP1_FF_OLD_UNTIL` (old fast-forward for pre-3l recordings), `HP1_LOAD_VBLANKS` (loading screens inside a level as
  in pre-3u recordings); `tools/record_play.sh hp1 <dir>`
  records a session, `--replay` compares it live and prints the first differing tick. A replay is progress only while
  identical to its recording.

## Working rules

- Throwaway `HOME` for every run of a built game or the installer; `RECOMP_NO_DIALOG=1` for scripted runs. No game code
  or data in any commit (`tools/publish_check.sh`). Never run Windows executables.
- Determinism check before merging changes that can touch the game's logic, clock, input or graphics commands: the
  seeded replay must stay identical (step logs) and frames at the same steps must match or every difference be explained.
- No physics or gameplay changes in the default. A setting may only make the game better; what cannot be proven is off
  by default and marked experimental.
- Credits: what came from other projects is listed in README (Thanks) and NOTICE; keep every licence and credit.
- Git: small commits on a feature branch; push, tag, release or a repo change only with the owner's OK, each time.

## Licence

GPL-3.0-or-later as a whole while it holds inherited GPL parts; files written for this project are MIT (SPDX line). See
NOTICE and THIRD_PARTY_NOTICES.md.
