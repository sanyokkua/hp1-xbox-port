#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# The players' DMG holds no game code and no game data. Mounts the DMG read-only and runs tests/dmg_scan.py on it.
#
#   tests/dmg_no_game_code.sh <dmg> <disc>...
#
# The discs to compare with, one per game in the DMG: each a disc image (read with mac/xdvdfs.py) or a folder of
# extracted files. Without a disc the check refuses to run: names alone do not prove there is no game code.
# Fails (exit 1) on: the disc's file names, any default.xbe, .bfs, .fsb, .xmv or .thp file, each game's own disc names and data
# files (games/<id>/game.json "copy" and "data_files"), recompiler output names, any
# file equal to a disc file of 64 bytes or more, 64-byte windows of default.xbe's code in a file, lifted function
# names, a Python cache, a .icns but the installer's own icon, this Mac's home folder path, or a missing kit file (for every ready game). tests/dmg_selftest.sh proves it fails on a bad DMG.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ $# -ge 2 ] && [ -f "$1" ] || { echo "usage: $0 <dmg> <disc>..." >&2; exit 2; }
DMG="$1"; shift
for disc in "$@"; do
  [ -e "$disc" ] || { echo "dmg_no_game_code: no disc to compare with ($disc)." >&2; exit 2; }
done

MNT="$(mktemp -d "${TMPDIR:-/tmp}/portdmg.XXXXXX")"
hdiutil attach -quiet -nobrowse -readonly -mountpoint "$MNT" "$DMG" || {
  rmdir "$MNT"; echo "dmg_no_game_code: could not mount $DMG (mounted already? hdiutil detach it first)" >&2; exit 2; }
trap 'hdiutil detach -quiet "$MNT"; rmdir "$MNT"' EXIT

if /usr/bin/python3 -IB "$ROOT/tests/dmg_scan.py" "$MNT" "$@"; then
  echo "dmg_no_game_code: PASS ($DMG)"
else
  echo "dmg_no_game_code: FAILED ($DMG)"
  exit 1
fi
