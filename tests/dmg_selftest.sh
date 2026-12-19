#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# Proves tests/dmg_no_game_code.sh can fail: builds a DMG that holds only a 4 KB slice of default.xbe's .text and
# expects the check to reject it (the kit files are missing there too, so the layout check fails as well; the point is
# the code windows line).
#   tests/dmg_selftest.sh <disc>        (a disc image, or a folder of extracted files)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ $# -eq 1 ] && [ -e "$1" ] || { echo "usage: $0 <disc>" >&2; exit 2; }
DISC="$1"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/portbad.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

mkdir "$WORK/stage"
/usr/bin/python3 -IB - "$ROOT" "$DISC" "$WORK/stage/readme-data.txt" <<'PY'
import os, struct, sys
root, disc, out = sys.argv[1:4]
sys.path.insert(0, os.path.join(root, "mac"))
import xdvdfs
if os.path.isdir(disc):
    xbe = open(os.path.join(disc, "default.xbe"), "rb").read()
else:
    with xdvdfs.open_disc(disc) as d:
        xbe = d.read_file("default.xbe")
base = struct.unpack_from("<I", xbe, 0x104)[0]
count, table = struct.unpack_from("<II", xbe, 0x11C)
for i in range(count):
    _, _, _, raw, size, name_at = struct.unpack_from("<IIIIII", xbe, table - base + i * 56)
    if xbe[name_at - base:name_at - base + 6] == b".text\0":
        with open(out, "wb") as f:
            f.write(xbe[raw + 100000:raw + 100000 + 4096])
        sys.exit(0)
sys.exit("no .text section in default.xbe")
PY
hdiutil create -quiet -volname bad -srcfolder "$WORK/stage" -fs HFS+ -format UDZO "$WORK/bad.dmg"
if "$ROOT/tests/dmg_no_game_code.sh" "$WORK/bad.dmg" "$DISC" >"$WORK/out.txt" 2>&1; then
  cat "$WORK/out.txt"
  echo "dmg_selftest: FAILED: the check accepted a DMG with game code in it"
  exit 1
fi
grep -q "code windows of default.xbe" "$WORK/out.txt" || { cat "$WORK/out.txt"; echo "dmg_selftest: FAILED: rejected, but not for the code"; exit 1; }
cat "$WORK/out.txt"
echo "dmg_selftest: PASS (the check rejects a DMG that holds 4 KB of .text)"
