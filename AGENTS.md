# AGENTS.md: Harry Potter and the Sorcerer's Stone (Xbox) for Mac

## What it is

*Harry Potter and the Sorcerer's Stone* (Xbox, USA, 2003) as a native Apple Silicon macOS app by static recompilation.
The player supplies their own disc image. xboxrecomp's lifter turns `default.xbe` into C; our runtime, Metal renderer
and Mac host run it.

- Id `hp1`, title id `0x45410037`, XDK 5659, Warthog's engine, variables `HP1_*`.
- Version: 0.2.1 (`VERSION`), released.
- Status: playable; Quidditch and the later chapters are not tested; the European disc (another program) is refused.

## Read first

- [README.md](README.md): "Known issues and limits".
- [docs/PORTING.md](docs/PORTING.md): cause, fix and evidence for every step.
- [docs/settings-audit.md](docs/settings-audit.md): every settings row and its proof.
- The porting kit (https://github.com/sanyokkua/porting-kit): `docs/shared-code.md`, `docs/platforms/xbox.md`,
  `docs/games/hp1-sorcerers-stone-xbox.md`.

## Shared code

- The files listed in `kit.lock` (under `engine/ overlay/ installer/ mac/ tools/ tests/ games/common/`) are the porting
  kit's and are **never edited here**.
- A shared fix goes into the kit first, with its test, then to all ports in batches (the kit's
  `tools/kit_sync.py pull`). `tools/kit_check.py` stops a push or a DMG while a shared file differs.
- This repo owns: `games/hp1/` (hooks, seeds, settings table, tests, upgrade, step lock), `installer/installer.json`,
  `docs/`, README, CHANGELOG, VERSION, the licences and notices.

## Commands

From the repo root; disc files go to the ignored `game/<id>/`.

```sh
python3 -m venv .venv && .venv/bin/pip install 'capstone<6' pytest
tools/build_deps.sh                                          # SDL3, sdl2-compat -> build/deps
python3 mac/copy_disc.py --game hp1 <disc image> game/hp1
GAME_XBE=game/hp1/default.xbe tools/build_release.sh hp1     # lift (when stale) and build
tools/relift.sh hp1                                          # after a build: full lift again, stub check, rebuild
ctest --test-dir build/release/hp1
installer/test.sh
.venv/bin/python -IB -m unittest discover -s tests -p 'test_*.py'
.venv/bin/python -IB -m unittest discover -s games/hp1/tests -p 'test_*.py'
(cd engine/xboxrecomp && ../../.venv/bin/python -m pytest tools/recomp tools/disasm)
RECOMP_NO_DIALOG=1 tools/smoke.sh hp1 75                     # boot check with frame dumps
HOME=<scratch> tools/play.sh hp1                             # play this build
tools/record_play.sh hp1 <dir>                               # record a session
tools/record_play.sh --replay hp1 <dir>                      # IDENTICAL, or the first tick that differs
tools/make_dmg.sh <disc image>                               # installer DMG, checked for game code
python3 tools/kit_check.py .
tools/publish_check.sh                                       # before every push
```

## Traps

- After a lift: `RECOMP_GEN_DIR="$PWD/build/gen/hp1" tools/stubcheck.py hp1` (no stub may be real code),
  `tools/switchaudit.py hp1`.
- One lift at a time, also across games: the toolkit's intermediate output folders are shared.
- Look at the smoke test's frame dumps: a run can pass and still draw the wrong picture. A replay counts as progress
  only while it is identical to its recording.
- Proof runs: `HP1_SEED`, `HP1_STEP_LOG`, `HP1_PAD_RECORD` / `HP1_PAD_REPLAY`, `HP1_STALL`, `HP1_SHOT_STEPS` +
  `HP1_SHOT_DIR` (with `RECOMP_SHOT_PRESENTED=1`). Switches for replaying old recordings: PORTING.
- Not the engine of the other Harry Potter games: take no addresses or hooks from them.
- Lift audit: no `if (_flags` in lifted code outside data decoded as code (PORTING 3o).

## Hard rules

- No game code or data in any commit or release (discs, executables, game files, lifted C).
- No physics or gameplay change in the default. A setting may only make the game better; what cannot be proven is off by
  default and marked experimental. Choices rise from left to right, the original first.
- A change that can touch logic, clock, input or graphics commands: the seeded replay must stay identical before and
  after (step logs), and pictures at the same steps must match or each difference be explained.
- Throwaway `HOME` for every run of a built game or the installer (`RECOMP_NO_DIALOG=1` when scripted). Never touch real
  saves. Never run Windows executables. Stop only your own processes, by id, never by name pattern.
- Own code only: no code from other ports; ideas and facts may be used. Draw with Metal directly.
- Small commits on a feature branch. No push, tag, release or repository change without the owner's OK, each time. No
  attribution lines in commits.
- After a piece of work, update README (status, known issues), CHANGELOG, the porting log and the kit's game notes.
- Licence: GPL-3.0-or-later as a whole (inherited GPL parts), own files MIT (SPDX line); keep every licence and credit
  (NOTICE, THIRD_PARTY_NOTICES.md).
