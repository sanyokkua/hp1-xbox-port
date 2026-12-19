#!/bin/bash
# SPDX-License-Identifier: MIT
# Boot gate for one game: runs its build for N seconds in a throwaway HOME on an APFS clone of the game files, START
# pressed every 2.5 s, the settings menu opened and closed at 20 s, Metal frame dumps every 600 frames. Passes when
# the game exits by the smoke timer (no crash) and the last dump is not black.
#   tools/smoke.sh <game id> [seconds=75] [binary]
# GAME_DIR: the game files (default game/<id>). RECOMP_GAME_LOCK: a folder taken with mkdir for the run (one game
# running at a time on this Mac), if set.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ $# -ge 1 ] || { sed -n '3,8p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
ID="$1"; SECS="${2:-75}"; BIN="${3:-$ROOT/build/release/$ID/${ID}_recomp}"
GAME="${GAME_DIR:-$ROOT/game/$ID}"
PREFIX="$(/usr/bin/python3 -IB -c 'import json,sys; print(json.load(open(sys.argv[1]))["prefix"])' "$ROOT/games/$ID/game.json")"
[ -f "$GAME/default.xbe" ] || { echo "smoke: no game files in $GAME (set GAME_DIR)"; exit 1; }
if [ -n "${RECOMP_GAME_LOCK:-}" ]; then
  until mkdir "$RECOMP_GAME_LOCK" 2>/dev/null; do sleep 20; done
  trap 'rmdir "$RECOMP_GAME_LOCK"' EXIT
fi
T="$(mktemp -d "${TMPDIR:-/tmp}/$ID-smoke.XXXXXX")"
mkdir -p "$T/home" "$T/dump"; cp -c -R "$GAME" "$T/game"
( cd "$T/home" && env HOME="$T/home" RECOMP_GAME_DIR="$T/game" RECOMP_SMOKE_SECONDS="$SECS" \
  RECOMP_PAD_PRESS=0x10,2500,200 RECOMP_GL_DUMP="$T/dump/m,600" \
  "${PREFIX}_OVERLAY_SCRIPT=20:open,20.5:down,21:down,21.5:close" "$BIN" > "$T/run.log" 2>&1 ) || true
grep -q "smoke time limit reached" "$T/run.log" || { echo "smoke: FAIL (no clean exit) — $T/run.log"; tail -20 "$T/run.log"; exit 1; }
LAST="$(find "$T/dump" -name 'm?????.bmp' | sort | tail -1)"
[[ -n "$LAST" ]] || { echo "smoke: FAIL (no frame dumps)"; exit 1; }
MEAN="$(/usr/bin/python3 -IB -c 'import sys;d=open(sys.argv[1],"rb").read()[54:];print(sum(d[::97])//max(1,len(d[::97])))' "$LAST")"
[[ "$MEAN" -gt 8 ]] || { echo "smoke: FAIL (last frame black, mean $MEAN) — $LAST"; exit 1; }
echo "smoke: OK $ID ${SECS}s, $(find "$T/dump" -name 'm?????.bmp' | wc -l | tr -d ' ') frames, last mean $MEAN ($T)"
