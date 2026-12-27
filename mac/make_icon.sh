#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# Makes the app icon from the title image inside the player's own program.
#
#   make_icon.sh <default.xbe (Xbox 360: image.bin)> <out.icns>
#
# The console's layer has the reader of its title image: icon/<format>_title_image.py.
# It runs on the player's Mac during the install; the image comes from their disc, so it is never stored in this
# repository or in the DMG. The round art is cut to the macOS icon shape first (mac/icon/squircle, or its Swift source).
# Exit 0 when <out.icns> was written, non-zero otherwise.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
[ $# -eq 2 ] || { echo "usage: $0 <program> <out.icns>" >&2; exit 2; }
PROGRAM="$1" OUT="$2"

TMP="$(mktemp -d "${TMPDIR:-/tmp}/game-icon.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

/usr/bin/python3 -IB "$HERE"/icon/*_title_image.py "$PROGRAM" "$TMP/title.png" >/dev/null
if [ -x "$HERE/icon/squircle" ]; then
  "$HERE/icon/squircle" "$TMP/title.png" "$TMP/shaped.png"
else
  swift "$HERE/icon/squircle.swift" "$TMP/title.png" "$TMP/shaped.png"
fi

SET="$TMP/icon.iconset"
mkdir "$SET"
for size in 16 32 128 256 512; do
  sips -z "$size" "$size" "$TMP/shaped.png" --out "$SET/icon_${size}x${size}.png" >/dev/null
  double=$((size * 2))
  sips -z "$double" "$double" "$TMP/shaped.png" --out "$SET/icon_${size}x${size}@2x.png" >/dev/null
done
iconutil -c icns -o "$OUT" "$SET"
