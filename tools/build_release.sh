#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# The release build of one game (build/release/<id>): lift its XBE into build/gen/<id> (once), then the Metal build against
# build/deps for macOS 15+. Its objects (minus the lifted chunks) go into the installer's kit (tools/kit.py, tools/make_dmg.sh).
#
#   GAME_XBE=<default.xbe> tools/build_release.sh <game id>
#
# Needs: tools/build_deps.sh, and .venv with capstone<6 (python3 -m venv .venv && .venv/bin/pip install 'capstone<6').
# GAME_XBE is only needed while build/gen/<id> does not exist yet; tools/stubcheck.py reads it too, when set.
set -euo pipefail
[ $# -eq 1 ] || { echo "usage: GAME_XBE=<default.xbe> $0 <game id>" >&2; exit 2; }
ID="$1"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; cd "$ROOT"
[ -f "games/$ID/game.cmake" ] || { echo "build_release: no game $ID (games/$ID/game.cmake)" >&2; exit 1; }
GEN="$ROOT/build/gen/$ID"; BUILD="build/release/$ID"
export PATH="$ROOT/.venv/bin:/opt/homebrew/bin:$PATH" RECOMP_GEN_DIR="$GEN"   # regen.sh and stubcheck.py read it
# regen.sh runs from the toolkit's folder: a relative GAME_XBE is made absolute here, from the repo root.
[[ -n "${GAME_XBE:-}" && "$GAME_XBE" != /* ]] && export GAME_XBE="$ROOT/$GAME_XBE"
# Lift again when there is no complete lift (regen.sh writes recomp_dispatch.c last), or when the lift's register
# model (its copies of recomp_types.h and recomp_cpu.h) is not the engine's: generated code from another register model
# does not link against this runtime.
TPL=engine/xboxrecomp/templates/runtime
if [[ ! -f "$GEN/recomp_dispatch.c" ]] || ! cmp -s "$GEN/recomp_types.h" "$TPL/recomp_types.h" ||
   ! cmp -s "$GEN/recomp_cpu.h" "$TPL/recomp_cpu.h"; then
  [[ -n "${GAME_XBE:-}" && -f "$GAME_XBE" ]] || { echo "build_release: no lift of $ID for this engine: set GAME_XBE to the game's default.xbe" >&2; exit 1; }
  PYTHON="$ROOT/.venv/bin/python3" engine/tools/regen.sh "$ID"
fi
mkdir -p build; "$ROOT/.venv/bin/python3" tools/stubcheck.py "$ID" > build/stubcheck.log ||
  { grep -E " (BOUNDARY|code) " build/stubcheck.log; tail -1 build/stubcheck.log; exit 1; }
cmake -S engine -B "$BUILD" -G Ninja -DGAME="$ID" -DRECOMP_GEN_DIR="$GEN" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 -DCMAKE_PREFIX_PATH="$ROOT/build/deps" "-DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local" >/dev/null
cmake --build "$BUILD"
echo "release: $BUILD/${ID}_recomp"
