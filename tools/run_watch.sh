#!/bin/bash
# Play-test with a log watch: runs the game like tools/play_dev.sh (own HOME and game clone in build/play, never your
# real player folder), keeps the full log in build/play/last.log, and shows in this terminal only what matters:
# crashes, unresolved indirect calls, KeBugCheck, missing guest functions, level and cutscene loads. On exit it prints
# the crash block (guest registers, guest stack, host backtrace) and the last loads before it.
#   tools/run_watch.sh                 build (incremental) and play the dev build
#   tools/run_watch.sh --app           play the installed app's binary instead (no build)
#   HP1_NO_BUILD=1 tools/run_watch.sh  skip the build
#   HP1_WATCH_ALL=1 tools/run_watch.sh show every log line
# The saves come from build/play/game/UDATA (a clone of game/extracted at first run). Extra env passes through.
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/build/release/hp1_recomp"
if [[ "${1:-}" == --app ]]; then
  BIN="$(ls /Applications/Harry\ Potter\ Sorcerer\'s\ Stone.app/Contents/MacOS/hp1 \
              /Applications/Games/Harry\ Potter\ Sorcerer\'s\ Stone.app/Contents/MacOS/hp1 2>/dev/null | head -1)"
  [[ -x "$BIN" ]] || { echo "run_watch: no installed app found"; exit 1; }
  HP1_NO_BUILD=1
fi
P="$ROOT/build/play"
LOG="$P/last.log"
if [[ "${HP1_NO_BUILD:-0}" != 1 ]]; then
  cmake --build "$ROOT/build/release" | grep -E "error|FAILED" && exit 1
fi
mkdir -p "$P/home"
[[ -f "$P/game/default.xbe" ]] || cp -c -R "$ROOT/game/extracted" "$P/game"

PATTERN='\[CRASH\]|ICALL\] Failed|KeBugCheck|unresolved|not lifted|\[apple\] window closed|smoke time limit|\.hog$|\.xmv$|\[script\]|ABORT|assert'
echo "run_watch: $BIN"
echo "run_watch: full log -> $LOG"
cd "$P/home"
START=$(date +%s)
HOME="$P/home" NFSU2_GAME_DIR="$P/game" RECOMP_QUIET="${RECOMP_QUIET:-1}" HP1_PAD_LOG="${HP1_PAD_LOG:-0}" \
  "$BIN" > "$LOG" 2>&1 &
PID=$!
trap 'kill $PID 2>/dev/null' INT TERM
# Live view: important lines only (a [PATH] line is shown for level/cutscene archives and movies).
[[ "${HP1_WATCH_ALL:-0}" == 1 ]] && PATTERN='.'
SECONDS=0
tail -n +1 -F "$LOG" 2>/dev/null > >(grep --line-buffered -E "$PATTERN" | while IFS= read -r l; do printf '[%4ds] %s\n' "$SECONDS" "$l"; done) &
VIEW=$!
wait $PID; RC=$?
sleep 1; kill $VIEW 2>/dev/null
echo
echo "run_watch: exit code $RC after $(( $(date +%s) - START )) s"
if grep -q '\[CRASH\]' "$LOG"; then
  echo "=== CRASH ==="
  grep -n -m1 -B2 -A45 '\[CRASH\]' "$LOG" | grep -v '^\S*-\s*\[NV2A\]'
  echo "=== last archive loads before it ==="
  grep -E '\[PATH\].*\.(hog|xmv)' "$LOG" | uniq | tail -5
  exit 1
fi
grep -q 'ICALL\] Failed' "$LOG" && { echo "=== unresolved indirect calls ==="; grep 'ICALL\] Failed' "$LOG" | sort | uniq -c; }
exit $RC
