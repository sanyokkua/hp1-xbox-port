#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Regenerate one game's lifted C from its XBE: disasm -> func_id -> abi -> recomp.
#
#   engine/tools/regen.sh <game id>        e.g. flatout
#
# Inputs (games/<id>/): seed_functions.json (entry points the static pass cannot see), hooks.c (the one file of
# overrides the lifter scans), lift.env (GAME_NAME, MMIO_SECTIONS).
# Environment:
#   XBOXRECOMP_DIR  toolkit            (default: the vendored xboxrecomp/)
#   PYTHON          python with capstone<6 (default: python3)
#   GAME_XBE        default.xbe        (default: <repo>/game/<id>/default.xbe)
#   RECOMP_GEN_DIR  output directory   (default: <repo>/engine/gen/<id>)
#   LIFT_ONLY=1     skip disasm/func_id/abi (enough after editing hooks.c; seeds need the full run)
#
# The toolkit's tools/*/output/ folders hold the last game lifted (stamped in tools/disasm/output/.game); lift one
# game at a time. Grow the seeds with python -m tools.seed_from_log and review every addition: a seed inside a
# function splits it.
set -euo pipefail

[ $# -eq 1 ] || { sed -n '2,/^set -euo/p' "$0" | sed -e '$d' -e 's/^# \{0,1\}//'; exit 1; }
ID="$1"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
GAMEDIR="$REPO/games/$ID"
[ -f "$GAMEDIR/lift.env" ] || { echo "regen: no $GAMEDIR/lift.env" >&2; exit 1; }
# shellcheck source=/dev/null
. "$GAMEDIR/lift.env"
TK="${XBOXRECOMP_DIR:-$HERE/xboxrecomp}"
PY="${PYTHON:-python3}"
XBE="${GAME_XBE:-$REPO/game/$ID/default.xbe}"
GEN="${RECOMP_GEN_DIR:-$HERE/gen/$ID}"
[ -f "$XBE" ] || { echo "regen: no XBE at $XBE" >&2; exit 1; }

cd "$TK"
if [ "${LIFT_ONLY:-0}" != "1" ]; then
    ANALYSIS="$TK/tools/disasm/output/$(basename "${XBE%.*}")_analysis.json"
    mkdir -p "$(dirname "$ANALYSIS")"
    "$PY" -m tools.xbe_parser "$XBE" --json "$ANALYSIS" --quiet
    "$PY" -m tools.disasm "$XBE" --seed-functions "$GAMEDIR/seed_functions.json" --analysis-json "$ANALYSIS"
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
"$PY" -m tools.recomp "$XBE" --game-name "$GAME_NAME" --all --split 250 \
    --gen-dir "$GEN" --exclude-manual "$GAMEDIR/hooks.c" \
    --mmio-sections "$MMIO_SECTIONS"
