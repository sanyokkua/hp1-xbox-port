#!/bin/bash
# SPDX-License-Identifier: MIT
# Record a race you drive, for a bit-identical replay: the game starts with a fresh profile (a new HOME in the record
# folder), the race's random generator seeded, and pad 1 written as the game reads it. Drive to any race and play;
# quit with Exit Game. The folder then holds pad.rec, steps.log (one line per race batch) and log.txt.
#   tools/record_race.sh <game id> <record folder> [binary]    GAME_DIR: the game files (default game/<id>)
# Replay (same build): tools/record_race.sh --replay <game id> <record folder> [binary] writes replay.steps.log; it
# must equal steps.log before the '|' of each line.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MODE=record
[ "${1:-}" = --replay ] && { MODE=replay; shift; }
[ $# -ge 2 ] || { sed -n '3,9p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
ID="$1"; OUT="$2"; BIN="${3:-$ROOT/build/release/$ID/${ID}_recomp}"
PREFIX="$(/usr/bin/python3 -IB -c 'import json,sys; print(json.load(open(sys.argv[1]))["prefix"])' "$ROOT/games/$ID/game.json")"
GAME="${GAME_DIR:-$ROOT/game/$ID}"
[ -f "$GAME/default.xbe" ] || { echo "no game files in $GAME (set GAME_DIR)"; exit 2; }
GAME="$(cd "$GAME" && pwd)"
[ -x "$BIN" ] || { echo "no build at $BIN"; exit 2; }
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"
if [ $MODE = record ]; then
    [ -e "$OUT/pad.rec" ] && { echo "$OUT/pad.rec exists: use a new folder"; exit 2; }
    PAD=("${PREFIX}_PAD_RECORD=$OUT/pad.rec"); STEPS="$OUT/steps.log"; LOG="$OUT/log.txt"
else
    [ -f "$OUT/pad.rec" ] || { echo "no $OUT/pad.rec"; exit 2; }
    PAD=("${PREFIX}_PAD_REPLAY=$OUT/pad.rec"); STEPS="$OUT/replay.steps.log"; LOG="$OUT/replay.log.txt"
fi
H="$(mktemp -d "$OUT/home.XXXXXX")"
cd "$OUT"
env HOME="$H" RECOMP_GAME_DIR="$GAME" "${PREFIX}_SEED=1234" "${PREFIX}_STEP_LOG=$STEPS" "${PAD[@]}" "$BIN" > "$LOG" 2>&1 || true
rm -rf "$H"
if [ -s "$STEPS" ]; then
    echo "done: $OUT ($(wc -l < "$STEPS" | tr -d ' ') race steps)"
else
    echo "no race was recorded; the end of $LOG:"; tail -5 "$LOG"; exit 1
fi
