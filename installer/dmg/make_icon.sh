#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
# Makes the installer's icon from the port's own drawing. The same drawing gives the same bytes: own_icon.py compares them.
#   make_icon.sh <icon.svg> <out.icns>
set -euo pipefail
[ $# -eq 2 ] && [ -f "$1" ] || { echo "usage: $0 <icon.svg> <out.icns>" >&2; exit 2; }
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
mkdir "$T/icon.iconset"
sips -s format png "$1" --out "$T/icon.png" >/dev/null
for size in 16 32 128 256 512; do
  sips -z $size $size "$T/icon.png" --out "$T/icon.iconset/icon_${size}x$size.png" >/dev/null
  sips -z $((size * 2)) $((size * 2)) "$T/icon.png" --out "$T/icon.iconset/icon_${size}x$size@2x.png" >/dev/null
done
iconutil -c icns "$T/icon.iconset" -o "$2"
