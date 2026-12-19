#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# Benchmark harness: a scripted Quick Race (Circuit, Resort Loop, Peugeot 206: the step-lock proof route of
# docs/research/step-lock-30.md) in a throwaway HOME on a fresh APFS clone of the disc. The race is the proof setup:
# NFSU2_SEED and the throttle by race step (NFSU2_PAD_STEPS), so every run drives the same race. 1 discarded warm-up + 3
# timed runs by default, one TSV row per run plus a median row, appended to $BENCH_OUT.
#   tools/bench.sh <binary> <stage> <label>
# Stages: see the table in stage_def below (the only place that lists them). The frame rate is the step lock's: 30 fps by
# default, 60 with the tweak (NFSU2_FPS60=1): stage raw60, or BENCH_LOCK=60 for any other stage.
# Quiet check: refuses to start unless the CPU is at least 75 % idle over 3 s (top) and no other *_recomp process runs.
# (Not the load average: on macOS it counts idle background threads and stays near 3-4 on an idle Mac.)
# (BENCH_FORCE=1 skips it, for dry runs only; the rows are marked "forced" and are NOT valid measurements).
# Env: BENCH_GAME   extracted disc folder (default: game/extracted of this repo)
#      BENCH_ROUTE  the menu route (RECOMP_PAD_SCRIPT; default below)    BENCH_OUT  results TSV
#      BENCH_RUNS (3)  BENCH_WARMUP (1)  BENCH_SECS (110)  BENCH_LOCK (30 or 60)  BENCH_KEEP_LOG (prefix: keep the logs)
# Columns: date, git sha (of this repo), binary sha1, stage, label, run, load avg (1 min, just before the run; the
# median row has the largest), CPU idle % before the run, power, thermal, fps mean, frame ms p50 / p95 / p99 / max,
# stutters, hitch count, worst hitch ms, GPU ms p50 / p99, GPU MB in use, late flips, dropped vblanks, peak RSS MB, note.
# Frame figures: the host's RECOMP_FRAME_CSV (every flip, exact percentiles) mapped to the race part by the time stamps
# of the log (the game's output goes through "bench_parse.py stamp"), with the host's 10 s "[perf] frames:" lines as the
# fallback; GPU and flip figures from the renderer's 10 s lines and the step log; all through tools/bench_parse.py, race
# part only; what none gives is NA (see bench_parse.py).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# The workspace folder (holds the port repo, scratch/): two levels above this repo's .git, also from a worktree.
REPO="$(cd "$(git -C "$ROOT" rev-parse --git-common-dir)/.." && pwd)"; W="$(dirname "$REPO")"
[ $# -eq 3 ] || { echo "usage: tools/bench.sh <binary> <stage> <label>" >&2; exit 2; }
BIN="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"; STAGE="$2"; LABEL="$3"
[ -x "$BIN" ] || { echo "bench: $BIN is not an executable" >&2; exit 2; }
GAME="${BENCH_GAME:-$ROOT/game/extracted}"
[ -d "$GAME" ] || { echo "bench: no game folder $GAME (set BENCH_GAME)" >&2; exit 2; }
# The menu route by wall clock from the first pad read: START 8 times (movies, title, the profile question), then A every
# 2.5 s (Quick Race, Circuit, Resort Loop, the race options, Peugeot 206, Automatic). The race loads at about 36 s.
DEF_ROUTE="$(for i in 1 2 3 4 5 6 7 8; do printf '%d:start:200,' $((i * 2500)); done; \
  for k in $(seq 0 13); do printf '%d:a:200,' $((21000 + k * 2500)); done)"
ROUTE="${BENCH_ROUTE:-${DEF_ROUTE%,}}"
OUT="${BENCH_OUT:-$W/scratch/nfsu2-bench/results.tsv}"
RUNS="${BENCH_RUNS:-3}"; WARMUP="${BENCH_WARMUP:-1}"; SECS="${BENCH_SECS:-110}"
BSHA="$(shasum -a 1 "$BIN" | cut -c1-10)"
GSHA="$(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet HEAD -- 2>/dev/null || echo -dirty)"
# The race: the throttle held from race step 200 (the intro is 0-179) for 6000 steps, by race step, with the proof seed.
PAD_STEPS="200:rt:6000"

# ---- the stage table (the only place) ---------------------------------------------------------------------------
# Sets WIN (window WxH points), OPTS (nfsu2x_options.txt lines: the game-owned rows) and SENV (the settings menu's
# own keys, later wins over RAW_ENV). raw = the Xbox's own picture: 4:3, 1x, no effects, Original gamma and detail, the
# title's own wide view, no anti-aliasing, anisotropic off, square pixels off; Car Reflections and Motion Blur On (the
# Xbox draws them). The settings' defaults are 16:9, 4x, AA, 16x, square pixels and Detail 4x: stage "defaults".
RAW_ENV="NFSU2_SCREEN=4:3 NFSU2_WIDE_VIEW=0 NFSU2_DETAIL_DISTANCE=1 NFSU2_EFFECTS=off NFSU2_GAMMA=original NFSU2_MOTION_BLUR=1"
RAW_OPTS="reflections=1 scale=100 fxaa=0 aniso=1 square=0"
stage_def() {
  WIN=1280x960; OPTS="$RAW_OPTS"; SENV=""
  case "$1" in
    raw30)      ;;                                                                      # 4:3, the default step lock (30)
    raw60)      SENV="NFSU2_FPS60=1" ;;                                                 # 4:3, the 60 fps tweak
    aspect43)   ;;                                                                      # the base, named for the ladder
    aspect169)  WIN=1280x720;  SENV="NFSU2_SCREEN=fit" ;;                               # 16:9, the title's own
    aspectscr)  WIN=1280x800;  SENV="NFSU2_SCREEN=screen" ;;                            # the display's shape
    scale1)     ;;                                                                      # the base, named for the ladder
    scale2|scale3|scale4|scale6|scale8) OPTS="reflections=1 scale=${1#scale}00 fxaa=0 aniso=1 square=0" ;;
    fx_off|fx_bloom|fx_ao|detail1|detail4|detail8)                                      # at the defaults' 4x and 16:9
                WIN=1280x720; OPTS="reflections=1 scale=400 fxaa=1 aniso=16 square=1"
                SENV="NFSU2_SCREEN=fit NFSU2_WIDE_VIEW=1 NFSU2_DETAIL_DISTANCE=4"
                case "$1" in fx_bloom) SENV="$SENV NFSU2_EFFECTS=bloom" ;; fx_ao) SENV="$SENV NFSU2_EFFECTS=ssao" ;;
                  detail1) SENV="$SENV NFSU2_DETAIL_DISTANCE=1" ;; detail8) SENV="$SENV NFSU2_DETAIL_DISTANCE=8" ;; esac ;;
    defaults)   WIN=1280x720; OPTS="reflections=1 scale=400 fxaa=1 aniso=16 square=1"
                SENV="NFSU2_SCREEN=fit NFSU2_WIDE_VIEW=1 NFSU2_DETAIL_DISTANCE=4" ;;
    *) echo "bench: unknown stage '$1' (raw30 raw60 aspect43 aspect169 aspectscr scale1 scale2 scale3 scale4 scale6" \
            "scale8 fx_off fx_bloom fx_ao detail1 detail4 detail8 defaults)" >&2; exit 2 ;;
  esac
}
COMMON_ENV="RECOMP_FPS_LOG=1 NFSU2_FULLSCREEN=0 NFSU2_FPS_COUNTER=0 NFSU2_SEED=1234ABCD"
stage_def "$STAGE"
case "${BENCH_LOCK:-30}" in 30) ;; 60) [ "$STAGE" = raw30 ] || SENV="NFSU2_FPS60=1 $SENV" ;;
  *) echo "bench: BENCH_LOCK must be 30 or 60" >&2; exit 2 ;; esac
# -----------------------------------------------------------------------------------------------------------------

load1() { sysctl -n vm.loadavg | awk '{print $2}'; }
idle3() { top -l 2 -n 0 -s 3 | awk '/CPU usage/ {v=$7} END {sub("%","",v); print v+0}'; }
others() { ps -axo comm= | awk -F/ '$NF ~ /_recomp$/ {print $NF}' | sort -u | tr '\n' ' '; }
power() { pmset -g batt | head -1 | sed -n "s/.*'\(.*\)'.*/\1/p"; }
thermal() {
  local t; t="$(pmset -g therm | grep -E 'CPU_Speed_Limit|Scheduler_Limit' | tr -s ' \t' ' ' | tr '\n' ';')"
  echo "${t:-nominal}"
}
NOTE=""
LOAD0="$(load1)"; OTHERS="$(others)"
if [ "${BENCH_FORCE:-0}" = 1 ]; then
  NOTE="forced"
  echo "bench: BENCH_FORCE=1, quiet check skipped (load $LOAD0, other: ${OTHERS:-none}); rows are marked 'forced', not a valid measurement" >&2
else
  IDLE0="$(idle3)"
  if ! awk -v i="$IDLE0" 'BEGIN{exit !(i >= 75)}'; then
    echo "bench: refusing to start: the CPU is $IDLE0 % idle (must be at least 75). Wait for the machine to go quiet." >&2; exit 3
  fi
  if [ -n "$OTHERS" ]; then
    echo "bench: refusing to start: another *_recomp process is running: $OTHERS" >&2; exit 3
  fi
fi


mkdir -p "$(dirname "$OUT")"
[ -s "$OUT" ] || printf 'date\tgit\tbinary\tstage\tlabel\trun\tload\tidle\tpower\tthermal\tfps_mean\tms_p50\tms_p95\tms_p99\tms_max\tstutters\thitches\tworst_hitch_ms\tgpu_p50\tgpu_p99\tgpu_mb\tlate\tdropped\trss_mb\tnote\n' > "$OUT"
TMP="$(mktemp -d "$(dirname "$OUT")/run.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

# run_once <n>: one game run; prints the parsed columns on stdout. The clone is deleted afterwards.
run_once() {
  local n="$1" h="$TMP/home" g="$TMP/game" log="$TMP/run$1.log" csv="$TMP/run$1.csv" st="$TMP/run$1.steps" tl="$TMP/run$1.time" v
  local unset_args=()
  for v in $(env | sed -n 's/^\(\(NFSU2\|RECOMP\)_[A-Za-z0-9_]*\)=.*/\1/p'); do unset_args+=(-u "$v"); done
  rm -rf "$h" "$g" "$TMP/w"; mkdir -p "$h" "$TMP/w"; cp -c -R "$GAME" "$g"
  printf '%s\n' $OPTS > "$TMP/w/nfsu2x_options.txt"         # a fresh player folder: no settings.ini of an earlier run
  # shellcheck disable=SC2086
  ( cd "$TMP/w" && env ${unset_args[@]+"${unset_args[@]}"} HOME="$h" NFSU2_GAME_DIR="$g" NFSU2_SMOKE_SECONDS="$SECS" \
      RECOMP_PAD_SCRIPT="$ROUTE" NFSU2_PAD_STEPS="$PAD_STEPS" NFSU2_STEP_LOG="$st" NFSU2_WINDOW="$WIN" RECOMP_FRAME_CSV="$csv" \
      $COMMON_ENV $RAW_ENV $SENV /usr/bin/time -l -o "$tl" "$BIN" 2>&1 \
      | python3 -IB "$ROOT/tools/bench_parse.py" stamp > "$log" ) || true
  rm -rf "$g" "$h" "$TMP/w"
  grep -aq "smoke time limit reached" "$log" || echo "bench: run $n did not exit by the smoke timer" >&2
  python3 -IB "$ROOT/tools/bench_parse.py" parse "$log" "$csv" "$st" "$tl"
  if [ -n "${BENCH_KEEP_LOG:-}" ]; then
    cp "$log" "$BENCH_KEEP_LOG.$n"; for v in csv:"$csv" steps:"$st" time:"$tl"; do [ ! -f "${v#*:}" ] || cp "${v#*:}" "$BENCH_KEEP_LOG.$n.${v%%:*}"; done
  fi
  rm -f "$log" "$csv" "$st" "$tl"
}

DATE="$(date +%Y-%m-%dT%H:%M:%S)"
POW="$(power)"; THERM="$(thermal)"
for ((i = 1; i <= WARMUP; i++)); do echo "bench: warm-up $i (discarded)" >&2; run_once 0 > /dev/null; done
ROWS=""; MAXLOAD=0
for ((i = 1; i <= RUNS; i++)); do
  L="$(load1)"; I="$( [ "${BENCH_FORCE:-0}" = 1 ] && echo NA || idle3)"; MAXLOAD="$(awk -v a="$MAXLOAD" -v b="$L" 'BEGIN{print (b > a ? b : a)}')"
  echo "bench: run $i/$RUNS $STAGE (load $L)" >&2
  P="$(run_once "$i")"
  ROWS="${ROWS}${P}"$'\n'
  if [ "${BENCH_FORCE:-0}" != 1 ] && ! awk -v i="$I" 'BEGIN{exit !(i >= 75)}'; then
    echo "bench: run $i: the CPU is $I % idle (must be at least 75); waiting" >&2
    until I="$(idle3)"; awk -v i="$I" 'BEGIN{exit !(i >= 75)}'; do sleep 10; done
  fi
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$DATE" "$GSHA" "$BSHA" "$STAGE" "$LABEL" "$i" "$L" "$I" "$POW" "$THERM" "$P" "$NOTE" >> "$OUT"
  tail -1 "$OUT"
done
M="$(printf '%s' "$ROWS" | python3 -IB "$ROOT/tools/bench_parse.py" median)"
printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$DATE" "$GSHA" "$BSHA" "$STAGE" "$LABEL" median "$MAXLOAD" NA "$POW" "$THERM" "$M" "$NOTE" >> "$OUT"
tail -1 "$OUT"
