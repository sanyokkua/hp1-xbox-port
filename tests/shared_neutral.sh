#!/bin/sh
# SPDX-License-Identifier: MIT
# The shared files name no game. Game facts live in games/<id>/ only. Exit 1 on a hit or a missing scan target.
#   tests/shared_neutral.sh [repo]
# Scanned: every tracked code or script file (.c .h .m .mm .cpp .hpp .inc .swift .py .sh .cmake, CMakeLists.txt)
# outside games/<id>/ (games/common/ is shared and scanned), docs/, vendored third_party/, the repo's tests of its own games (tests/test_*.py, installer/tests/:
# their fixtures name the game) and this script, under the TARGETS below. A hit is
#  - a title id (HP1 45410037, CoS 4541000E, HP3 4541004C, HP4 45410077, Futurama 56550008, the 454D00.. family),
#  - a game's settings prefix (HP1_..., NFSU2_..., or lower case: hp1_..., fo1_...),
#  - a game title word in a string ('...' or "..."),
#  - a bare game id (hp1, hpcos, hppoa, hpgof, flatout, nfsu, futurama, ...).
# Allowed: a port's project name as a credit (<id>-xbox-port) and its docs (PORTING-<id>.md); games/<id> paths.
cd "${1:-$(dirname "$0")/..}" || exit 2
GREP=/usr/bin/grep
TARGETS="engine/CMakeLists.txt engine/tools engine/src/common engine/src/apple engine/src/xdk engine/xboxrecomp/src
engine/xboxrecomp/tools engine/xboxrecomp/templates engine/tests overlay/metal overlay/sdl overlay/tests installer/probe.py
overlay/core overlay/input overlay/overlay.cmake installer/install_steps.sh installer/build_installer.sh installer/Sources mac
tools tests games/common"
missing=""
for t in $TARGETS; do [ -e "$t" ] || missing="$missing $t"; done
if [ -n "$missing" ]; then
    echo "shared_neutral: scan targets missing:$missing"
    exit 1
fi
IDS='hp1|hp3|hp4|hpcos|hppoa|hpgof|flatout|flatout1|flatout2|fo1|fo2|nfsu|nfsu1|nfsu2|futurama'
WORDS='FlatOut|Flatout|flatout|Underground|NFSU|nfsu|Harry|Potter|Sorcerer|Chamber|Prisoner|Azkaban|Goblet|Futurama|Bender|Fry'
PAT="0x454[Dd]00|0x4541(0037|000[Ee]|004[Cc]|0077)|0x56550008|\\b(HP[0-9]|HPCOS|HPPOA|HPGOF|NFSU[0-9]?|FO[0-9]|FUTURAMA)_[A-Z]|\\b($IDS)_[a-z]"
# a single quote after a letter is an apostrophe (FlatOut's), not the start of a string
PAT="$PAT|\"[^\"]*($WORDS)[^\"]*\"|(^|[^A-Za-z0-9])'[^']*($WORDS)[^']*'|\\b($IDS)\\b"
list=$(git ls-files -- $TARGETS | $GREP -E '\.(c|h|m|mm|cpp|hpp|inc|swift|py|sh|cmake)$|(^|/)CMakeLists\.txt$' |
       $GREP -vE '(^|/)third_party/|^installer/tests/|^tests/test_[^/]*\.py$|^tests/shared_neutral\.sh$' )
[ -n "$list" ] || { echo "shared_neutral: no tracked file to scan"; exit 1; }
# the allowed forms are taken out of each line before it is matched
hits=$(printf '%s\n' "$list" | while IFS= read -r f; do
    sed -E 's/[a-z0-9]+-xbox-port//g; s/PORTING-[a-z0-9]+//g; s#games/[a-z0-9]+#games/#g' "$f" |
        $GREP -nE "$PAT" | sed "s|^|$f:|"
done)
if [ -n "$hits" ]; then
    printf '%s\n' "$hits"
    echo "shared_neutral: game names in shared code (move them to games/<id>/)"
    exit 1
fi
echo "shared_neutral: ok"
