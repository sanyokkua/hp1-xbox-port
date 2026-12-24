#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# The players' DMG: "<title> Installer.app" (the porting kit's SwiftUI installer) with its kit: the lifter, each ready game's
# runtime and Apple host as compiled objects, our scripts, SDL for macOS 15+. No game code and no game data: the installer
# builds the game on the player's Mac from their own disc image. tests/dmg_no_game_code.sh checks the result.
#   tools/make_dmg.sh <disc>...  -> build/dmg/<Title-with-dashes, no apostrophe>-<version>.dmg (+ .sha256)
# <disc>: one disc image (or folder of extracted files) per ready game, for the no-game-code check.
# Needs: build/deps (tools/build_deps.sh) and a release build of every ready game (tools/build_release.sh <id>).
# Title and version come from installer/installer.json; the VERSION file must say the same.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; cd "$ROOT"
# the kit's lifter is the vendored toolkit (tools/kit.py packs engine/xboxrecomp; lift stamps are checked against it)
[ -z "${XBOXRECOMP_DIR:-}" ] || { echo "XBOXRECOMP_DIR is set: a kit is made from the vendored toolkit only; unset it"; exit 1; }
export PATH="/opt/homebrew/bin:$PATH"
[ $# -ge 1 ] || { echo "usage: $0 <disc>...   (one disc per ready game, for the no-game-code check)"; exit 2; }
json() { /usr/bin/python3 -IB -c 'import json,sys; print(json.load(open(sys.argv[1]))[sys.argv[2]])' "$1" "$2"; }
[ -f build/deps/lib/libSDL3.0.dylib ] || { echo "run tools/build_deps.sh first"; exit 1; }
# the games that are ready (game.json "ready": true)
ready_games() {
  local f
  for f in games/*/game.json; do
    if [ "$(json "$f" ready)" = True ]; then json "$f" id; fi
  done
}
READY=($(ready_games))
[ "${#READY[@]}" -gt 0 ] || { echo "no game is ready (games/*/game.json)"; exit 1; }
# no lift or build of these games runs from the check of their lifts to the end of this script (the kit is packed from them)
# shellcheck source=../engine/tools/lift_lock.sh
. engine/tools/lift_lock.sh
for id in "${READY[@]}"; do lift_lock "$ROOT/build/gen/$id"; done
# Everything the DMG is made from is read after the wait for the locks, so a commit made meanwhile is packed whole.
[ "$(ready_games)" = "$(printf '%s\n' "${READY[@]}")" ] ||
  { echo "the ready games changed while waiting for the lock: run again"; exit 1; }
[ -z "$(git status --porcelain -- engine games mac installer overlay tools LICENSES docs/dmg VERSION CHANGELOG.md \
        LICENSE NOTICE THIRD_PARTY_NOTICES.md README.md)" ] ||
  { echo "uncommitted changes in the kit's sources (engine, games, mac, installer, overlay, tools, the licences and texts): commit them first"; exit 1; }
/usr/bin/python3 -IB tools/kit_check.py || exit 1        # the shared code is the porting kit's (kit.lock)
REV="$(git rev-parse --short HEAD)"
NAME="$(json installer/installer.json title)"; IVER="$(json installer/installer.json version)"
[ -f VERSION ] || { echo "VERSION is missing: it must hold the version from installer/installer.json ($IVER)"; exit 1; }
VERSION="$(cat VERSION)"
[ "$IVER" = "$VERSION" ] || { echo "installer/installer.json says version $IVER, VERSION says $VERSION: make them the same"; exit 1; }
OUT=build/dmg; STAGE="$OUT/stage"; KIT="$OUT/kit"; APP="$STAGE/$NAME Installer.app"
DASHED="${NAME// /-}"; DMG="$OUT/${DASHED//\'/}-$VERSION.dmg"   # no apostrophe in a download name
# each kit is made from the lift of its game's current inputs (engine/tools/lift_stamp.py; the XBE is the player's)
for id in "${READY[@]}"; do
  /usr/bin/python3 -IB engine/tools/lift_stamp.py "$id" --check "build/gen/$id" ||
    { echo "the lift of $id is older than its inputs (seeds, lift.env, hooks, lifter): GAME_XBE=<xbe> tools/build_release.sh $id first"; exit 1; }
done
# configured again first: the objects hold the version and the commit that CMake read (a version commit changes no source)
for id in "${READY[@]}"; do cmake "build/release/$id" >/dev/null; cmake --build "build/release/$id" >/dev/null; done

rm -rf "$OUT" && mkdir -p "$STAGE" "$KIT/bin" "$KIT/mac/icon" "$KIT/libs" "$KIT/licenses" "$KIT/games"

# the kit: lifter (shared), each ready game's lift files, runtime objects and link line (tools/kit.py)
for id in "${READY[@]}"; do /usr/bin/python3 -IB tools/kit.py "$id" "build/release/$id" "$KIT"; done
# every game's description, ready or not: the probe reads them all, so a game that is not ready gets its own answer
for f in games/*/game.json; do
  mkdir -p "$KIT/games/$(basename "$(dirname "$f")")"
  cp "$f" "$KIT/games/$(basename "$(dirname "$f")")/game.json"
done
# each ready game's own install files (games/<id>/installer/: its upgrade of an earlier version's files, run by the
# install steps when present)
for id in "${READY[@]}"; do
  [ ! -d "games/$id/installer" ] || cp -R "games/$id/installer" "$KIT/games/$id/installer"
done
# what the installer app runs: the probe and the install steps (installer.json names them under kit/bin/)
cp installer/probe.py "$KIT/bin/probe"
cp installer/install_steps.sh "$KIT/bin/install_steps.sh"
chmod 755 "$KIT/bin/probe" "$KIT/bin/install_steps.sh"
# the scripts they call
cp mac/xdvdfs.py mac/xbe_check.py mac/copy_disc.py mac/build_game.sh mac/assemble_app.sh mac/make_icon.sh "$KIT/mac/"
cp mac/icon/xbe_title_image.py mac/icon/squircle.swift "$KIT/mac/icon/"
swiftc -O -o "$KIT/mac/icon/squircle" mac/icon/squircle.swift -target arm64-apple-macos15.0 2>/dev/null ||
  echo "note: no swiftc here, so the icon shape is compiled on the player's Mac"
cp build/deps/lib/libSDL2-2.0.0.dylib build/deps/lib/libSDL3.0.dylib "$KIT/libs/"
echo "$VERSION" > "$KIT/VERSION"
# licences and notices
cp -R LICENSES/. "$KIT/licenses/"
cp -R build/deps/share/licenses/. "$KIT/licenses/"
cp LICENSE NOTICE THIRD_PARTY_NOTICES.md "$KIT/"
echo "$NAME for Mac $VERSION ($REV): the source of everything in this kit is $(json installer/installer.json source)/tree/v$VERSION plus the upstream projects listed in NOTICE." > "$KIT/SOURCE.txt"

# the installer app: built here with the Command Line Tools' Swift, signed ad hoc. The script changes into installer/,
# so every path is given absolute.
installer/build_installer.sh "$ROOT/$STAGE" --config "$ROOT/installer/installer.json" --changelog "$ROOT/CHANGELOG.md" \
  --kit "$ROOT/$KIT"
[ -d "$APP" ] || { echo "the installer app was not built: $APP"; exit 1; }
# (build_installer.sh strips the debug symbols and signs the app again)

# the DMG's other files
cp docs/dmg/read-me-first.txt "$STAGE/Read me first.txt"
cp THIRD_PARTY_NOTICES.md "$STAGE/Third-party notices.md"
ln -s /Applications "$STAGE/Applications"
hdiutil create -quiet -volname "$NAME" -srcfolder "$STAGE" -fs HFS+ -format UDZO "$DMG"
(cd "$OUT" && shasum -a 256 "$(basename "$DMG")" > "$(basename "$DMG").sha256")
tests/dmg_no_game_code.sh "$DMG" "$@"
echo "dmg: $DMG ($(du -h "$DMG" | cut -f1))"
