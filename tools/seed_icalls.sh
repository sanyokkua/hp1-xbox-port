#!/bin/bash
# SPDX-License-Identifier: MIT
# tools/seed_icalls.sh [--force <va>]... <game id> <run.log>...: add every "[ICALL] Failed to resolve VA" target of
# the given runs to games/<id>/seed_functions.json as an observed seed (a run called it); an existing seed the logs
# confirm is marked observed. tools/seedcheck.py checks every target first: if it reports a PROBLEM (inside an
# instruction, outside code, no plausible entry) the script lists them and changes nothing, unless each such target is
# given with --force after you checked it by hand. A seedcheck failure, or a log that cannot be read, exits non-zero
# and writes nothing.
# Env: GAME_XBE (for seedcheck), PYTHON (default .venv/bin/python3), SEEDS (another seeds file),
# SEEDCHECK (another checker, run as `$SEEDCHECK --observed <va>...`). From the HP4 GoF port (06f52a5).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
FORCE=()
while [ $# -gt 0 ] && [ "$1" = "--force" ]; do
    [ $# -ge 2 ] || { echo "--force needs an address" >&2; exit 2; }
    FORCE+=("$(printf '0x%08X' "$(( $2 ))")"); shift 2
done
[ $# -ge 2 ] || { sed -n '3,10p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
ID="$1"; shift
PY="${PYTHON:-$ROOT/.venv/bin/python3}"
SEEDS="${SEEDS:-$ROOT/games/$ID/seed_functions.json}"
for log in "$@"; do
    [ -r "$log" ] && [ -f "$log" ] || { echo "cannot read $log; seeds unchanged" >&2; exit 2; }
done
set +e
hits=$(grep -ho 'Failed to resolve VA 0x[0-9A-Fa-f]*' "$@")
rc=$?
set -e
[ "$rc" -le 1 ] || { echo "reading the logs failed (grep exit $rc); seeds unchanged" >&2; exit 2; }
vas=$(printf '%s\n' "$hits" | awk 'NF {print $5}' | sort -u)
[ -n "$vas" ] || { echo "no unresolved ICALL targets"; exit 0; }

set +e
# shellcheck disable=SC2086
if [ -n "${SEEDCHECK:-}" ]; then report=$("$SEEDCHECK" --observed $vas)
else report=$("$PY" -I "$ROOT/tools/seedcheck.py" --observed $vas); fi
rc=$?
set -e
printf '%s\n' "$report"
problems=$(printf '%s\n' "$report" | awk '/^PROBLEM 0x/ {sub(":", "", $2); print $2}' | while read -r va; do
    printf '0x%08X\n' "$(( va ))"; done | sort -u)
if [ "$rc" -ne 0 ] && [ -z "$problems" ]; then
    echo "seedcheck failed (exit $rc); seeds unchanged" >&2; exit "$rc"
fi
left=""
for va in $problems; do
    case " ${FORCE[*]-} " in *" $va "*) ;; *) left="$left $va" ;; esac
done
if [ -n "$left" ]; then
    echo "not seeded (seedcheck PROBLEM):$left" >&2
    echo "check each by hand; seed it anyway with --force <va>. Seeds unchanged." >&2
    exit 1
fi

# shellcheck disable=SC2086
"$PY" -I - "$SEEDS" $vas <<'PY'
import json, sys
p = sys.argv[1]
with open(p) as f:
    s = json.load(f)
have = {}
for e in s:
    have[int(e["start"], 16) if isinstance(e, dict) else int(e, 16) if isinstance(e, str) else e] = e
for v in sys.argv[2:]:
    va = int(v, 16)
    e = have.get(va)
    if e is None:
        e = {"start": "0x%08X" % va, "observed": True, "note": "observed at runtime: unresolved ICALL"}
        s.append(e)
        have[va] = e
        print("seeded", v)
    elif isinstance(e, dict) and not e.get("observed"):
        e["observed"] = True
        print("marked observed", v)
    elif not isinstance(e, dict):
        i = s.index(e)
        s[i] = have[va] = {"start": "0x%08X" % va, "observed": True, "note": "observed at runtime: unresolved ICALL"}
        print("marked observed", v)
import os
tmp = p + ".tmp"
with open(tmp, "w") as f:                 # one write of the whole batch, then a rename: never a partial file
    json.dump(s, f, indent=1)
    f.write("\n")
os.replace(tmp, p)
PY
