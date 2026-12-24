#!/bin/bash
# SPDX-License-Identifier: MIT
# Record a play session with a gamepad, for a bit-identical replay (from tools/record_race.sh).
#   tools/record_play.sh <game id> <folder> [binary] [VAR=value ...]
#       VAR=value pairs (e.g. <P>_SCALE=400, <P> the prefix in games/<id>/game.json) are kept in the folder (env.txt)
#       and applied to every replay of it.
#       Every run keeps the saves it ended with (saves-end/ after a recording, replay-saves-end/ after a replay).
#       SAVES_FROM=<folder of an earlier recording> starts the game with that recording's saves (saves-end/, else
#       replay-saves-end/): load them in the game's menu. They are kept as saves-start/ and every replay starts with them.
#       The game starts in a fresh profile (a new HOME in the folder) on an APFS clone of the game files (GAME_DIR,
#       default game/<id>), with the step lock's proof tools: seed 1234 (which also turns on the load sync), a step log
#       and pad 1 recorded from New Game's first level on (the title's intro cut does not count). Settings and Tweaks
#       stay at their defaults. Press through the title menu to New Game and play: watch the cuts or skip them with the
#       game's own button, cross levels as you like. Change settings (Tweaks) only before New Game, if at all: a
#       replay starts with the settings of the first level start (settings-start.ini in the folder; settings.ini
#       holds those at the end), and a change made in play is not repeated. Quit with Exit Game in the settings
#       menu (or Cmd+Q). The folder then holds pad.rec, steps.log (one line per world tick, from
#       the first level start), log.txt and record.txt (the build used).
#       A game whose menus need more than that sets "record_whole_session": true in games/<id>/game.json: pad 1 is
#       then recorded and replayed from the first read on, menus included (no Start presses, no replay_menu.txt).
#       The step log still begins at the first level start.
#   tools/record_play.sh --replay <game id> <folder> [binary] [VAR=value ...]
#       Replays it with the same build (or another binary): the front end is driven by Start presses until the first
#       level starts (the recording's menu path does not matter: New Game leads to the same first level), then pad 1
#       plays back read by read. A game whose menus need more than Start keeps its own presses in
#       games/<id>/replay_menu.txt (one RECOMP_PAD_SCRIPT line). VAR=value pairs run the replay at other settings (<P>_SCALE=400: Resolution Scale 4x;
#       RECOMP_SCREEN=4:3: Picture 4:3). The game is stopped once it played as many ticks as the recording, or after
#       REPLAY_IDLE seconds (default 60) without a new tick. Writes replay.steps.log and replay.log.txt, and prints
#       IDENTICAL or the first tick that differs (the state fields before '|' of each step line).
# Each run's HOME and game clone are deleted afterwards. RECOMP_NO_DIALOG=1 keeps a fatal message in the log;
# RECOMP_PB_UNHANDLED_ALL=1 puts every NV2A method the executor does not handle in the log (when the list grew).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MODE=record
[ "${1:-}" = --replay ] && { MODE=replay; shift; }
[ $# -ge 2 ] || { sed -n '3,31p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
ID="$1"; OUT="$2"; shift 2
BIN="$ROOT/build/release/$ID/${ID}_recomp"
if [ $# -gt 0 ] && [[ "$1" != *=* ]]; then [ -n "$1" ] && BIN="$1"; shift; fi   # "" keeps the default build
EXTRA=("$@")
for kv in ${EXTRA[@]+"${EXTRA[@]}"}; do case "$kv" in *=*) ;; *) echo "not VAR=value: $kv"; exit 2;; esac; done
CFG="$(/usr/bin/python3 -IB -c 'import json,sys; g=json.load(open(sys.argv[1])); print(g["prefix"], int(g.get("record_whole_session") is True))' "$ROOT/games/$ID/game.json")"
read -r PREFIX WHOLE <<< "$CFG"
FROM=("${PREFIX}_PAD_FROM=1"); [ "$WHOLE" = 0 ] || FROM=()
GAME="${GAME_DIR:-$ROOT/game/$ID}"
[ -f "$GAME/default.xbe" ] || { echo "no game files in $GAME (set GAME_DIR)"; exit 2; }
GAME="$(cd "$GAME" && pwd -P)"
[ -x "$BIN" ] || { echo "no build at $BIN"; exit 2; }
BIN="$(cd "$(dirname "$BIN")" && pwd)/$(basename "$BIN")"
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"
if [ $MODE = record ]; then
    [ -e "$OUT/pad.rec" ] && { echo "$OUT/pad.rec exists: use a new folder"; exit 2; }
    PAD=("${PREFIX}_PAD_RECORD=$OUT/pad.rec"); STEPS="$OUT/steps.log"; LOG="$OUT/log.txt"
    printf '%s\n' ${EXTRA[@]+"${EXTRA[@]}"} > "$OUT/env.txt"
    if [ -n "${SAVES_FROM:-}" ]; then
        SRC="$SAVES_FROM/saves-end"; [ -d "$SRC" ] || SRC="$SAVES_FROM/replay-saves-end"
        [ -d "$SRC" ] || { echo "no saves in $SAVES_FROM"; exit 2; }
        cp -c -R "$SRC" "$OUT/saves-start"
    fi
    echo "$(date '+%F %T') $BIN ($(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo '?'))" > "$OUT/record.txt"
else
    [ -f "$OUT/pad.rec" ] && [ -s "$OUT/steps.log" ] || { echo "no recording in $OUT (pad.rec, steps.log)"; exit 2; }
    # the recording's own VAR=value first, the replay's after them (later ones win)
    if [ -s "$OUT/env.txt" ]; then REC_ENV=(); while IFS= read -r kv; do [ -n "$kv" ] && REC_ENV+=("$kv"); done < "$OUT/env.txt"
        EXTRA=(${REC_ENV[@]+"${REC_ENV[@]}"} ${EXTRA[@]+"${EXTRA[@]}"}); fi
    # Start pressed for 150 ms every 1.5 s from the first pad read: through the logos and menus into New Game. From
    # the first level start the replayed pad overrides it, so presses after the menus change nothing.
    # A whole session has its own menu presses in pad.rec: none are added.
    SCRIPT=()
    if [ "$WHOLE" = 0 ]; then
        S=""; for i in $(seq 0 399); do S="$S${S:+,}$((2000 + i * 1500)):start:150"; done
        if [ -f "$ROOT/games/$ID/replay_menu.txt" ]; then S="$(cat "$ROOT/games/$ID/replay_menu.txt")"; fi
        SCRIPT=("RECOMP_PAD_SCRIPT=$S")
    fi
    PAD=("${PREFIX}_PAD_REPLAY=$OUT/pad.rec" ${SCRIPT[@]+"${SCRIPT[@]}"} RECOMP_FULLSCREEN=0); STEPS="$OUT/replay.steps.log"; LOG="$OUT/replay.log.txt"
fi
RUN="$(mktemp -d "$OUT/run.XXXXXX")"
cleanup() { [ -n "${PID:-}" ] && kill -TERM "$PID" 2>/dev/null; rm -rf "$RUN"; }
trap cleanup EXIT
trap 'exit 130' INT TERM
mkdir "$RUN/home"
cp -c -R "$GAME" "$RUN/game"        # an APFS clone: the game cannot change the original files
# The settings of the recording's first level start (Tweaks change the game) go back in place for a replay; VAR=value
# overrides them. An empty file: the game had written none by then, so the replay starts without one too.
if [ $MODE = replay ] && [ -f "$OUT/settings.path" ]; then
    INI="$OUT/settings-start.ini"
    [ -f "$INI" ] || { INI="$OUT/settings.ini"; echo "an older recording: the replay starts with the settings it ended with"; }
    if [ -s "$INI" ]; then
        mkdir -p "$RUN/home/$(dirname "$(cat "$OUT/settings.path")")"
        cp "$INI" "$RUN/home/$(cat "$OUT/settings.path")"
    fi
fi
# Saves: the run keeps them in its own folder (XDG_DATA_HOME, as the installed app's player folder does), so they can
# be kept after the run and given to the next one.
SAVES="$RUN/home/saves"
mkdir -p "$SAVES"
[ -d "$OUT/saves-start" ] && cp -c -R "$OUT/saves-start/." "$SAVES/"
keep_saves() {      # $1: folder name in $OUT
    [ -n "$(ls -A "$SAVES" 2>/dev/null)" ] || return 0
    rm -rf "$OUT/$1"; cp -c -R "$SAVES" "$OUT/$1"
}
rm -f "$STEPS"
cd "$RUN/home"
env HOME="$RUN/home" XDG_DATA_HOME="$SAVES" RECOMP_GAME_DIR="$RUN/game" RECOMP_NO_DIALOG=1 RECOMP_PB_UNHANDLED_ALL=1 "${PREFIX}_SEED=1234" ${FROM[@]+"${FROM[@]}"} \
    "${PREFIX}_STEP_LOG=$STEPS" "${PAD[@]}" ${EXTRA[@]+"${EXTRA[@]}"} "$BIN" > "$LOG" 2>&1 &
PID=$!

lines() { [ -f "$1" ] && wc -l < "$1" | tr -d ' ' || echo 0; }
settings_file() { (cd "$RUN/home" && find . -path '*/player/settings.ini' -print -quit); }
if [ $MODE = record ]; then
    while kill -0 "$PID" 2>/dev/null && [ ! -s "$STEPS" ]; do sleep 0.5; done      # until the first level starts
    SET="$(settings_file)"
    if [ -n "$SET" ]; then cp "$RUN/home/$SET" "$OUT/settings-start.ini"; else : > "$OUT/settings-start.ini"; fi
    wait "$PID" || true; PID=""
    SET="$(settings_file)"
    if [ -n "$SET" ]; then
        cp "$RUN/home/$SET" "$OUT/settings.ini"; printf '%s' "${SET#./}" > "$OUT/settings.path"
        cmp -s "$OUT/settings-start.ini" "$OUT/settings.ini" || {
            echo "settings changed in play (a replay does not repeat this and may differ from there on):"
            diff "$OUT/settings-start.ini" "$OUT/settings.ini" | grep '^[<>]' || true; }
    fi
    keep_saves saves-end
    [ -s "$STEPS" ] || { echo "no level was played; the end of $LOG:"; tail -5 "$LOG"; exit 1; }
    echo "recorded: $OUT ($(lines "$STEPS") world ticks, $(lines "$OUT/pad.rec") pad changes)"
    exit 0
fi

# Compare the state fields (before '|') line by line over the recording's complete lines. "live" checks only the lines
# written so far and prints nothing while they agree: a replay that has left the recording is stopped at once, not
# run on for minutes (a split replay keeps writing ticks, so a growing step log is no sign that it still follows).
compare() {
/usr/bin/python3 -IB - "$1" "$OUT/steps.log" "$STEPS" <<'EOF'
import sys
def load(p):
    with open(p, errors='replace') as f:
        text = f.read()
    rows = text.split('\n')
    if rows and rows[-1] == '':
        rows.pop()
    elif rows:
        rows.pop()            # a last line without its newline may be cut short
    return [r.split('|')[0].rstrip() for r in rows]
mode = sys.argv[1]
rec, rep = load(sys.argv[2]), load(sys.argv[3])
level = 0
for i, a in enumerate(rec):
    if a.split(' ')[0] == '0':
        level += 1
    if i >= len(rep):
        if mode == 'live':
            sys.exit(0)
        print(f"replay stopped after {len(rep)} of {len(rec)} ticks (no difference before it)")
        sys.exit(1)
    if rep[i] != a:
        print(f"DIFFER at line {i + 1}: level start #{level}, tick {a.split(' ')[0]}")
        print(f"  recorded: {a}\n  replayed: {rep[i]}")
        sys.exit(1)
if mode != 'live':
    print(f"IDENTICAL: {len(rec)} ticks over {level} level start(s)")
EOF
}

WANT=$(lines "$OUT/steps.log"); IDLE=${REPLAY_IDLE:-60}; last=-1; still=0; t=0
while kill -0 "$PID" 2>/dev/null; do
    n=$(lines "$STEPS")
    [ "$n" -ge "$WANT" ] && break
    if [ "$n" -eq "$last" ]; then still=$((still + 1)); else still=0; last=$n; fi
    # before the first level the logos, menus and the first load run: up to 180 s (240 s: a whole session's menus)
    [ "$still" -ge "$([ "$n" -gt 0 ] && echo "$IDLE" || echo $((WHOLE ? 240 : 180)))" ] && { echo "no new tick for $still s: stopping the replay"; break; }
    t=$((t + 1))
    if [ $((t % 5)) -eq 0 ] && [ "$n" -gt 0 ] && ! compare live; then
        echo "the replay has left the recording: stopped at tick line $n"
        kill -TERM "$PID" 2>/dev/null || true; wait "$PID" 2>/dev/null || true; PID=""
        keep_saves replay-saves-end
        exit 1
    fi
    sleep 1
done
kill -TERM "$PID" 2>/dev/null || true; wait "$PID" 2>/dev/null || true; PID=""
keep_saves replay-saves-end
compare final
