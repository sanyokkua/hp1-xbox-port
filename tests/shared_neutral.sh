#!/bin/sh
# SPDX-License-Identifier: MIT
# The shared engine names no game: no title id, no game title in a string, no game-layer file.
# Game facts live in games/<id>/ only. Exit 1 on a hit.
cd "$(dirname "$0")/.." || exit 2
hits=$(grep -rnE '0x454[Dd]00|0x45410037|0x4541000[Ee]|"[^"]*(FlatOut|Flatout|flatout|Underground|NFSU|nfsu|Harry|Potter|Sorcerer|Chamber)[^"]*"' \
       engine/src/apple engine/src/common engine/src/xdk engine/xboxrecomp/src overlay/core overlay/input 2>/dev/null)
if [ -n "$hits" ]; then
    echo "$hits"
    echo "shared_neutral: game names in shared code (move them to games/<id>/)"
    exit 1
fi
echo "shared_neutral: ok"
