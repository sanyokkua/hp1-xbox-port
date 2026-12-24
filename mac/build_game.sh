#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# Makes the game's program on the player's Mac from their own default.xbe, with Apple's Command Line Tools only.
#
#   build_game.sh translate <kit> <game id> <default.xbe> <work>
#   build_game.sh compile   <kit> <game id> <libs dir> <work> <out binary>
#
# <kit> is the folder made by tools/kit.py (lift/, py/, games/<id>/lift, games/<id>/lib). <libs dir> holds the SDL dylibs.
# translate: the lifter turns the program into C files in <work>/gen. A finished run leaves <work>/gen/.done (the digest
#            of the kit's lifter, the game's lift files and the program, lift_stamp; then the lift's C files).
# compile:   clang builds every C file into <work>/obj, then the runtime objects are linked in; the result is <out>.
#            RECOMP_BUILD_JOBS sets the number of parallel compiles (default: the performance cores).
# stdout:    "PROGRESS <0-100> <text>" lines for the current phase (every 2 s while a tool runs), "LOG <text>" lines (the tools'
#            own output, compile counts), "ERROR <plain message>" on failure.
# Exit:      0 done, 1 failed (an ERROR line was printed), 2 wrong usage.
set -uo pipefail

say()  { echo "PROGRESS $1 $2"; }
die()  { echo "ERROR $1"; exit 1; }
absolute() { (cd "$(dirname "$1")" && echo "$(pwd -P)/$(basename "$1")"); }   # the lifter changes directory

find_tools() {
  CC="$(xcrun -f clang 2>/dev/null)" && CXX="$(xcrun -f clang++ 2>/dev/null)" ||
    die "The Command Line Tools have no C compiler. Open Terminal, type: xcode-select --install"
  SDK="$(xcrun --show-sdk-path 2>/dev/null)"
  [ -d "$SDK" ] || die "The Command Line Tools have no macOS SDK. Open Terminal, type: xcode-select --install"
}

# One of the lifter's python tools, as the old driver ran it: clean PATH, the kit's capstone, low priority.
lift_py() {
  nice -n 10 env PATH=/usr/bin:/bin PYTHONPATH="$LIFT_KIT/py" PYTHONDONTWRITEBYTECODE=1 PYTHONUNBUFFERED=1 \
      XBOXRECOMP_DIR="$LIFT_WORK/tk" /usr/bin/python3 "$@"
}

# Runs "$@" in the background with its output appended to $LIFT_LOG, and tells the installer it is alive: every 2 s a
# PROGRESS line with the share of the phase done (from the tool's own output, see lift_share) mapped to <from>..<to>
# percent, and the new lines of the tool's output as LOG lines (at most 3 per tick, long ones cut). Returns the exit code.
phase() {
  local label="$1" mode="$2" from="$3" to="$4" pid rc total share text status t0=$SECONDS
  shift 4
  local shown; shown="$(lift_lines | wc -l | tr -d ' ')"
  "$@" >>"$LIFT_LOG" 2>&1 &
  pid=$!
  say "$from" "$label"
  while kill -0 "$pid" 2>/dev/null; do
    sleep 2
    status="$(lift_status "$mode" "$label" $((SECONDS - t0)))"
    share="${status%% *}"; text="${status#* }"
    say $((from + (to - from) * share / 100)) "$text"
    total="$(lift_lines | wc -l | tr -d ' ')"
    if [ "$total" -gt "$shown" ]; then
      lift_lines | sed -n "$((shown + 1)),${total}p" | grep -v '\.\.\. [0-9]*%$' | tail -n 3 | cut -c1-160 | sed 's/^/LOG /'
      shown=$total
    fi
  done
  wait "$pid"; rc=$?
  [ "$rc" = 0 ] && say "$to" "$label"
  return "$rc"
}

# The tool output as lines (disasm updates a percent with a carriage return), without blank lines.
lift_lines() { tr '\r' '\n' <"$LIFT_LOG" | sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' -e '/^$/d'; }

# "<share 0-100> <text>": how far the running tool is, as far as its own output says (nothing is guessed: a phase that
# reports nothing stays at 0 and shows its name and the seconds it has been running).
#   disasm: "Phase 3: Linear sweep disassembly..." of 7 phases.
#   recomp: "Loaded N functions", then "[i/N] Translating ..." every 500 functions (0-85), then one "Wrote ...recomp_NNNN.c"
#           line per file of 250 functions (85-99); "Split Translation Complete" is 100.
lift_status() {
  local mode="$1" label="$2" secs="$3"
  lift_lines | awk -v mode="$mode" -v label="$label" -v secs="$secs" '
    /^Phase [0-9]+:/ { n = $2 + 0; sub(/^Phase [0-9]+: */, ""); sub(/\.\.\.$/, ""); phase = $0 }
    match($0, /^\[[0-9]+\/[0-9]+\]/) { split(substr($0, RSTART + 1, RLENGTH - 2), a, "/"); i = a[1]; t = a[2] }
    /^Translating [0-9]+ functions/ { total = $2 + 0 }
    /^Loaded [0-9]+ functions/ { loaded = 1 }
    /^Wrote .*recomp_[0-9]+\.c/ { wrote++ }
    /Split Translation Complete/ { done = 1 }
    END {
      if (mode == "disasm" && n > 0) printf "%d %s (step %d of 7)\n", (n - 1) * 100 / 7, phase, n
      else if (mode == "recomp" && done) print "100 Translated"
      else if (mode == "recomp" && wrote > 0) { c = int((total + 249) / 250); w = (c > 0 ? wrote / c : 0); if (w > 1) w = 1
                                                printf "%d Writing the C files: %d of %d\n", 85 + 14 * w, wrote, c }
      else if (mode == "recomp" && t > 0) printf "%d Translating the game'"'"'s functions: %d of %d\n", (i >= t ? 85 : i * 85 / t), i, t
      else if (mode == "recomp" && loaded) printf "0 Preparing the translation (%d functions)\n", total
      else if (mode == "recomp") printf "0 Loading the game'"'"'s data (%d s)\n", secs
      else printf "0 %s (%d s)\n", label, secs
    }'
}

# The game's GAME_NAME, MMIO_SECTIONS, SSE_FZ and TABLE_ENTRY_OWN_BODY: the lift.env engine/tools/regen.sh reads too.
load_lift_env() {
  local env="$1/games/$2/lift/lift.env"
  [ -f "$env" ] || die "The kit has no lift settings for the game $2."
  GAME_NAME="" MMIO_SECTIONS="" SSE_FZ=0 TABLE_ENTRY_OWN_BODY=0
  # shellcheck source=/dev/null
  . "$env"
  [ -n "$GAME_NAME" ] || die "The lift settings of the game $2 name no game."
}

# The digest of every lift input: the kit's lifter (lift/: its tools, data files and the register-model headers), the
# game's seed_functions.json, hooks.c and lift.env, and the program lifted. A lift made from other inputs (an earlier
# kit, another disc) is not this lift.
lift_stamp() {   # <kit> <game> <xbe>
  { (cd "$1" && find lift "games/$2/lift" -type f ! -name '*.pyc' -print0 | LC_ALL=C sort -z | xargs -0 shasum -a 256) &&
    shasum -a 256 < "$3"; } | shasum -a 256 | cut -d' ' -f1
}

# The lift's C files, one name a line (sorted): .done lists them after the stamp, so a lift with a file missing or one
# left over from another lift is not taken for whole.
lift_files() { (cd "$1" && find . -maxdepth 1 -name '*.c' -type f | sed 's|^\./||' | LC_ALL=C sort); }

# True when <gen>/.done is <stamp> followed by the C files the folder holds.
lift_done() {   # <gen> <stamp>
  [ -f "$1/.done" ] && [ "$(cat "$1/.done")" = "$(printf '%s\n' "$2"; lift_files "$1")" ]
}

translate() {
  local kit="$1" game="$2" xbe="$3" work="$4"
  [ -f "$xbe" ] || die "The game's program (default.xbe) is missing."
  mkdir -p "$work"
  work="$(absolute "$work")"; kit="$(absolute "$kit")"; xbe="$(absolute "$xbe")"
  load_lift_env "$kit" "$game"
  # .done holds the lift_stamp of the kit and program that made the lift, then its C files: a lift of an earlier kit
  # (another register model, other seeds or another lifter), of another program, or with files missing or left over is
  # made again, as it may not link against this kit's runtime or may miss functions. Its objects go with it.
  local stamp; stamp="$(lift_stamp "$kit" "$game" "$xbe")" && [ -n "$stamp" ] || die "The kit's lifter could not be read."
  if ! lift_done "$work/gen" "$stamp"; then
    say 1 "Translating the game's program to C"
    rm -rf "$work/gen" "$work/tk" "$work/obj"
    mkdir -p "$work/gen" "$work/tk"
    cp -R "$kit/lift/tools" "$kit/lift/templates" "$work/tk/"
    LIFT_LOG="$work/lift.log"; : >"$LIFT_LOG"
    rm -f "$work/gen/recomp_types.h"
    # The same five tools, in the same order and with the same arguments as the lifter's driver
    # engine/tools/regen.sh in the source tree, run here so that their output can be watched. Only -v is added where it
    # makes the tool report its progress. Keep this in step with regen.sh.
    LIFT_KIT="$kit"; LIFT_WORK="$work"
    local lift="$kit/games/$game/lift" analysis="$work/tk/tools/disasm/output/default_analysis.json"
    # the per-game lift options, as engine/tools/regen.sh passes them
    local opts=() disasm_opts=()
    [ -f "$lift/icall_caller_pop.json" ] && opts=(--icall-caller-pop "$lift/icall_caller_pop.json")
    [ "${SSE_FZ:-0}" = "1" ] && opts+=(--sse-fz)
    [ "$TABLE_ENTRY_OWN_BODY" = "1" ] && disasm_opts=(--table-entry-own-body)
    mkdir -p "$(dirname "$analysis")"
    cd "$work/tk" || die "The work folder could not be entered."
    phase "Reading the game's program" other 1 3 \
        lift_py -m tools.xbe_parser "$xbe" --json "$analysis" --quiet &&
    phase "Disassembling the game's program" disasm 3 25 \
        lift_py -m tools.disasm "$xbe" --seed-functions "$lift/seed_functions.json" --analysis-json "$analysis" \
          ${disasm_opts[@]+"${disasm_opts[@]}"} -v &&
    phase "Identifying the functions" other 25 28 lift_py -m tools.func_id "$xbe" &&
    phase "Analysing the calling conventions" other 28 30 lift_py -m tools.abi_analysis "$xbe" &&
    phase "Translating the game's functions" recomp 30 99 \
        lift_py -m tools.recomp "$xbe" --game-name "$GAME_NAME" --all --split 250 --gen-dir "$work/gen" \
          --exclude-manual "$lift/hooks.c" --mmio-sections "$MMIO_SECTIONS" ${opts[@]+"${opts[@]}"} -v ||
      die "The game's program could not be translated. Details: $(lift_lines | tail -n 2 | tr '\n' ' ')"
    { printf '%s\n' "$stamp"; lift_files "$work/gen"; } > "$work/gen/.done.tmp" && mv "$work/gen/.done.tmp" "$work/gen/.done" ||
      die "The translation could not be recorded in the work folder."
  fi
  say 100 "Translated"
}

compile_one() {   # run once per source by compile(); CC, WORK are exported
  local src="$1" obj
  obj="$WORK/obj/$(basename "${src%.c}").o"
  [ -f "$obj" ] && [ "$obj" -nt "$src" ] && return 0
  nice -n 10 "$CC" @"$WORK/flags.rsp" -c "$src" -o "$obj.tmp" 2>>"$WORK/compile.log" && mv "$obj.tmp" "$obj"
}

objects_done() { find "$WORK/obj" -name '*.o' | wc -l | tr -d ' '; }

compile() {
  local kit game libs work out
  kit="$(absolute "$1")"; game="$2"; libs="$(absolute "$3")"; WORK="$(absolute "$4")"; out="$(absolute "$5")"
  [ -f "$kit/games/$game/lib/link.txt" ] || die "The kit has no game code libraries for the game $game."
  work="$WORK"
  find_tools
  local sources=("$work"/gen/*.c) total=${#sources[@]}
  [ "$total" -gt 1 ] || die "There is no translated game code to compile."
  local jobs="${RECOMP_BUILD_JOBS:-}"
  [ -n "$jobs" ] || jobs="$(/usr/sbin/sysctl -n hw.perflevel0.physicalcpu 2>/dev/null || /usr/sbin/sysctl -n hw.ncpu)"

  mkdir -p "$work/obj"
  { printf '"%s"\n' -isysroot "$SDK" -I "$work/gen"; sed 's/.*/"&"/' "$kit/games/$game/lib/cflags.txt"; } >"$work/flags.rsp"
  export CC WORK
  export -f compile_one
  printf '%s\0' "${sources[@]}" | xargs -0 -n 1 -P "$jobs" bash -c 'compile_one "$1"' _ &
  local pid=$!
  echo "LOG Compiling $total files with $jobs jobs"
  local n lastlog=0
  while kill -0 "$pid" 2>/dev/null; do
    n="$(objects_done)"
    say $((95 * n / total)) "Compiling the game: $n of $total files"
    # a LOG line at every 10 % (also printed when a tick skips one)
    if [ $((10 * n / total)) -gt "$lastlog" ]; then
      lastlog=$((10 * n / total))
      echo "LOG Compiled $n of $total files"
    fi
    sleep 2
  done
  wait "$pid"
  n="$(objects_done)"
  echo "LOG Compiled $n of $total files"
  [ "$(objects_done)" -eq "$total" ] ||
    die "The game code could not be compiled. Details: $(grep -m2 error "$work/compile.log" | tr '\n' ' ')"

  say 96 "Linking the game"
  echo "LOG Linking the game"
  local args=() line
  while IFS= read -r line; do
    line="${line//@KIT@/$kit}"
    args+=("${line//@FW@/$libs}")
  done <"$kit/games/$game/lib/link.txt"
  mkdir -p "$(dirname "$out")"
  "$CXX" -isysroot "$SDK" -arch arm64 -mmacosx-version-min=15.0 -Wl,-headerpad_max_install_names \
      -Wl,-rpath,@executable_path/../Frameworks -o "$out.tmp" "$work"/obj/*.o "${args[@]}" >"$work/link.log" 2>&1 ||
    die "The game could not be linked. Details: $(grep -m2 -i error "$work/link.log" | tr '\n' ' ')"
  mv "$out.tmp" "$out"
  say 100 "Linked"
}

# when sourced (by the tests), only the functions are defined
[ "${BASH_SOURCE[0]}" = "$0" ] || return 0
case "${1:-}" in
  translate) [ $# -eq 5 ] || { echo "usage: $0 translate <kit> <game id> <default.xbe> <work>" >&2; exit 2; }
             translate "$2" "$3" "$4" "$5" ;;
  compile)   [ $# -eq 6 ] || { echo "usage: $0 compile <kit> <game id> <libs dir> <work> <out binary>" >&2; exit 2; }
             compile "$2" "$3" "$4" "$5" "$6" ;;
  *)         echo "usage: $0 translate|compile ..." >&2; exit 2 ;;
esac
