#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Regenerate one game's lifted C from its XBE: disasm -> func_id -> abi -> recomp.
#
#   engine/tools/regen.sh <game id>        (a folder games/<id>/)
#
# Inputs (games/<id>/): seed_functions.json (entry points the static pass cannot see), hooks.c (the one file of
# overrides the lifter scans), lift.env (GAME_NAME, MMIO_SECTIONS, optional SSE_FZ=1: apply MXCSR.FZ to the SSE
# add/sub/mul/div, for a title that sets it; the run log says so; optional TABLE_ENTRY_OWN_BODY=1: a function that only
# a data table names ends at its own end, not at the next known function), and optionally icall_caller_pop.json (indirect
# call sites verified to have the caller pop the arguments: a skipped call there pops only its return address;
# {"xbe_sha1": <sha1 of the XBE they were checked against>, "sites": [...]}, refused for another XBE).
# Environment:
#   XBOXRECOMP_DIR  overrides the bundled toolkit path (unset: xboxrecomp/)
#   PYTHON          python with capstone<6 (default: python3)
#   GAME_XBE        default.xbe        (default: <repo>/game/<id>/default.xbe)
#   RECOMP_GEN_DIR  output directory   (default: <repo>/engine/gen/<id>)
#   LIFT_ONLY=1     skip disasm/func_id/abi (enough after editing hooks.c; seeds need the full run); the lift stamp
#                   (engine/tools/lift_stamp.py, <gen>/.lift_stamp) is written by a full run only, and removed here when
#                   it is not that of these inputs and lifter switches
#
# The toolkit's output folders (tools/disasm/output and friends) hold one game at a time, the last one lifted
# (tools/disasm/output/.game names it): lift games one after the other, never in parallel. Seeds from a run log
# (python -m tools.seed_from_log) grow the function list; check each before keeping it, since a seed that lands
# inside a function splits that function in two.
set -euo pipefail

[ $# -eq 1 ] || { sed -n '2,/^set -euo/p' "$0" | sed -e '$d' -e 's/^# \{0,1\}//'; exit 1; }
ID="$1"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
GAMEDIR="$REPO/games/$ID"
[ -f "$GAMEDIR/lift.env" ] || { echo "regen: no $GAMEDIR/lift.env" >&2; exit 1; }
TK="${XBOXRECOMP_DIR:-$HERE/xboxrecomp}"
PY="${PYTHON:-python3}"
XBE="${GAME_XBE:-$REPO/game/$ID/default.xbe}"
GEN="${RECOMP_GEN_DIR:-$HERE/gen/$ID}"
[ -f "$XBE" ] || { echo "regen: no XBE at $XBE" >&2; exit 1; }
XBE="$(cd "$(dirname "$XBE")" && pwd)/$(basename "$XBE")"

# One lift or build of this gen folder at a time (engine/tools/lift_lock.sh). The stamp (engine/tools/lift_stamp.py:
# seeds, lift.env, hook declarations, toolkit, XBE) is taken from the inputs before the lift reads them, and written
# only if they are the same after it: an edit saved while the lift ran leaves no stamp, so the next build lifts again.
# shellcheck source=lift_lock.sh
. "$HERE/tools/lift_lock.sh"
lift_lock "$GEN"
STAMP=""
# LIFT_ONLY: the last full lift's stamp goes when it does not name the inputs of what is lifted now
drop_old_stamp() {
    /usr/bin/python3 -IB "$HERE/tools/lift_stamp.py" "$ID" --check "$GEN" --xbe "$XBE" || rm -f "$GEN/.lift_stamp"
}
if [ "${LIFT_ONLY:-0}" != "1" ]; then
    rm -f "$GEN/.lift_stamp"
    STAMP="$(/usr/bin/python3 -IB "$HERE/tools/lift_stamp.py" "$ID" --xbe "$XBE")"
else
    drop_old_stamp
fi
# lift.env is read under the lock and after the stamp: an edit before this is in both, one after it fails the check
TABLE_ENTRY_OWN_BODY=0
# shellcheck source=/dev/null
. "$GAMEDIR/lift.env"

cd "$TK"
if [ "${LIFT_ONLY:-0}" != "1" ]; then
    # The analysis is named after the XBE and lies in the disassembler's output folder: the later tools look there.
    XBE_NAME="$(basename "$XBE")"
    ANALYSIS="$TK/tools/disasm/output/${XBE_NAME%.*}_analysis.json"
    mkdir -p "$TK/tools/disasm/output"
    DISASM_OPTS=()
    [ "$TABLE_ENTRY_OWN_BODY" = "1" ] && DISASM_OPTS=(--table-entry-own-body)
    "$PY" -m tools.xbe_parser "$XBE" --json "$ANALYSIS" --quiet
    "$PY" -m tools.disasm "$XBE" --analysis-json "$ANALYSIS" --seed-functions "$GAMEDIR/seed_functions.json" \
        ${DISASM_OPTS[@]+"${DISASM_OPTS[@]}"}
    "$PY" -m tools.func_id "$XBE"
    "$PY" -m tools.abi_analysis "$XBE"
    echo "$ID" > "$TK/tools/disasm/output/.game"
elif [ "$(cat "$TK/tools/disasm/output/.game" 2>/dev/null)" != "$ID" ]; then
    echo "regen: LIFT_ONLY=1 but the toolkit output is not $ID's: run without LIFT_ONLY" >&2; exit 1
fi
mkdir -p "$GEN"
# recomp_types.h is written only when absent, so a stale copy would hide register-model changes in the toolkit.
# recomp_dispatch.c is the lift's last file: without it the lift is not complete (tools/build_release.sh lifts again),
# so a lift stopped half way is never taken for a finished one.
rm -f "$GEN/recomp_types.h" "$GEN/recomp_dispatch.c"
LIFT_OPTS=()
[ -f "$GAMEDIR/icall_caller_pop.json" ] && LIFT_OPTS=(--icall-caller-pop "$GAMEDIR/icall_caller_pop.json")
[ "${SSE_FZ:-0}" = "1" ] && LIFT_OPTS+=(--sse-fz)
"$PY" -m tools.recomp "$XBE" --game-name "$GAME_NAME" --all --split 250 \
    --gen-dir "$GEN" --exclude-manual "$GAMEDIR/hooks.c" \
    --mmio-sections "$MMIO_SECTIONS" ${LIFT_OPTS[@]+"${LIFT_OPTS[@]}"}
# A full lift records what it was made from; LIFT_ONLY=1 (the lift step alone, after a hooks.c edit) keeps a stamp that
# still holds before and after it and removes any other, so a later build lifts in full if anything else changed.
if [ -n "$STAMP" ]; then
    if [ "$(/usr/bin/python3 -IB "$HERE/tools/lift_stamp.py" "$ID" --xbe "$XBE")" != "$STAMP" ]; then
        echo "regen: the seeds, lift.env, hooks, lifter or XBE changed while the lift ran; no stamp written: run again" >&2
        exit 1
    fi
    printf '%s\n' "$STAMP" > "$GEN/.lift_stamp"
else
    drop_old_stamp                # an input edited while it ran
fi
