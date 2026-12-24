#!/bin/bash
# SPDX-License-Identifier: MIT
# Relift one game (full disasm -> recomp, after a seed or lifter change) into build/gen/<id>, check that no lifter
# stub is real code (tools/stubcheck.py), then rebuild build/release/<id>.
#   tools/relift.sh <game id>        GAME_XBE: the game's default.xbe (default game/<id>/default.xbe)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; cd "$ROOT"
[ $# -eq 1 ] || { sed -n '3,5p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
ID="$1"
export PATH="$ROOT/.venv/bin:/opt/homebrew/bin:$PATH"
export PYTHON="$ROOT/.venv/bin/python3" RECOMP_GEN_DIR="$ROOT/build/gen/$ID"
export GAME_XBE="${GAME_XBE:-$ROOT/game/$ID/default.xbe}"
mkdir -p build
# one lift or build of this gen folder at a time; regen.sh inherits the lock
# shellcheck source=../engine/tools/lift_lock.sh
. engine/tools/lift_lock.sh
lift_lock "$RECOMP_GEN_DIR"
bash engine/tools/regen.sh "$ID" > "build/regen-$ID.log" 2>&1 || { tail -20 "build/regen-$ID.log"; exit 1; }
grep -E "Translating|unresolved|flag consumers at joins" "build/regen-$ID.log" || true
python3 tools/stubcheck.py "$ID" > "build/stubcheck-$ID.log" 2>&1 || { tail -12 "build/stubcheck-$ID.log"; exit 1; }   # a real-code stub is a silent bug
tail -1 "build/stubcheck-$ID.log"
cmake --build "build/release/$ID" > "build/build-$ID.log" 2>&1 || { grep -E "error" "build/build-$ID.log" | head; exit 1; }
echo "build OK"
