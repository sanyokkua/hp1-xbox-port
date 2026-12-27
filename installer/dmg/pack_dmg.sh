#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
# Packs the players' DMG: adds the papers (papers.py) to the folder that holds the installer app, then makes the DMG and its checksum file.
#   installer/dmg/pack_dmg.sh <stage folder with the installer app> <out.dmg>
# Run by tools/make_dmg.sh. The PDFs are made by macOS itself (html_to_pdf.swift); it needs a logged-in user, no window opens.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"; PORT="$(cd "$HERE/../.." && pwd)"
[ $# = 2 ] && [ -d "$1" ] || { sed -n '5p' "$0" >&2; exit 2; }
STAGE="$(cd "$1" && pwd)"; DMG="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"
WORK="$(mktemp -d)"; trap 'rm -rf "$WORK"' EXIT

/usr/bin/python3 -IB "$HERE/papers.py" "$PORT" "$WORK"
swiftc -O -o "$WORK/html_to_pdf" "$HERE/html_to_pdf.swift"
for name in "Read me first" "Credits and licenses"; do
  "$WORK/html_to_pdf" "$WORK/$name.html" "$STAGE/$name.pdf" 2>"$WORK/log" || { cat "$WORK/log" >&2; echo "no PDF: $name" >&2; exit 1; }
done
cp "$WORK/What's new.txt" "$STAGE/"
TITLE="$(/usr/bin/python3 -IB -c 'import json,sys; print(json.load(open(sys.argv[1]))["title"])' "$PORT/installer/installer.json")"
rm -f "$DMG"
hdiutil create -quiet -volname "$TITLE" -srcfolder "$STAGE" -fs HFS+ -format UDZO "$DMG"
cd "$(dirname "$DMG")" && shasum -a 256 "$(basename "$DMG")" > "$(basename "$DMG").sha256"
