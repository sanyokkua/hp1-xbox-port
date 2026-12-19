#!/bin/bash
# SPDX-License-Identifier: MIT
# Dev play-test of one game: runs its build with a persistent player folder (own HOME, an APFS clone of the game files
# that also holds the game's saves) in ~/Library/Application Support/<title>/dev. Log: <that>/logs/last.log.
# Extra environment passes through.   tools/play.sh <game id> [binary]     GAME_DIR: the game files (default game/<id>)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ $# -ge 1 ] || { sed -n '3,5p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
ID="$1"; BIN="${2:-$ROOT/build/release/$ID/${ID}_recomp}"
TITLE="$(/usr/bin/python3 -IB -c 'import json,sys; print(json.load(open(sys.argv[1]))["title"])' "$ROOT/games/$ID/game.json")"
P="$HOME/Library/Application Support/$TITLE/dev"
mkdir -p "$P/home" "$P/logs"
[[ -f "$P/game/default.xbe" ]] || cp -c -R "${GAME_DIR:-$ROOT/game/$ID}" "$P/game"
cd "$P/logs"
HOME="$P/home" RECOMP_GAME_DIR="$P/game" exec "$BIN" > "$P/logs/last.log" 2>&1
