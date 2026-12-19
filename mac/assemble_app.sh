#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# Puts the game's .app together from the built program: SDL2 (sdl2-compat) and SDL3 in Frameworks, the icon in
# Resources, ad hoc signed.
#
#   assemble_app.sh <game.json> <binary> <libs dir> <icon .icns, or - for none> <app path> <version>
#
# From game.json: "title" is the app's name, "bundle_id" its identifier, "id" the name of the executable and the icon.
# <libs dir> holds libSDL2-2.0.0.dylib and libSDL3.0.dylib. It writes only inside <app path> (made if missing) and
# refuses a folder that already holds an app. Moving the app into place is the caller's job (install_steps.sh).
set -euo pipefail

[ $# -eq 6 ] || { echo "usage: $0 <game.json> <binary> <libs dir> <icon.icns|-> <app path> <version>" >&2; exit 2; }
GAME_JSON="$1" BIN="$2" LIBS="$3" ICON="$4" APP="$5" VERSION="$6"
field() { /usr/bin/python3 -IB -c 'import json,sys; print(json.load(open(sys.argv[1]))[sys.argv[2]])' "$GAME_JSON" "$1"; }
TITLE="$(field title)" BUNDLE_ID="$(field bundle_id)" ID="$(field id)"
[ -n "$TITLE" ] && [ -n "$BUNDLE_ID" ] && [ -n "$ID" ] || { echo "$GAME_JSON lacks id, title or bundle_id" >&2; exit 1; }
[ ! -e "$APP/Contents" ] || { echo "$APP already holds an app" >&2; exit 1; }

mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Frameworks" "$APP/Contents/Resources"
cp "$BIN" "$APP/Contents/MacOS/$ID"
cp "$LIBS/libSDL2-2.0.0.dylib" "$APP/Contents/Frameworks/"
cp "$LIBS/libSDL3.0.dylib" "$APP/Contents/Frameworks/libSDL3.dylib"   # sdl2-compat loads @loader_path/libSDL3.dylib
[ "$ICON" = - ] || cp "$ICON" "$APP/Contents/Resources/$ID.icns"

cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleName</key><string>$TITLE</string>
  <key>CFBundleDisplayName</key><string>$TITLE</string>
  <key>CFBundleIdentifier</key><string>$BUNDLE_ID</string>
  <key>CFBundleExecutable</key><string>$ID</string>
  <key>CFBundleIconFile</key><string>$ID</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$VERSION</string>
  <key>CFBundleVersion</key><string>$VERSION</string>
  <key>LSMinimumSystemVersion</key><string>15.0</string>
  <key>LSApplicationCategoryType</key><string>public.app-category.racing-games</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>GCSupportsControllerUserInteraction</key><true/>
</dict></plist>
PLIST

codesign --force --sign - "$APP"/Contents/Frameworks/*.dylib >/dev/null 2>&1
codesign --force --sign - "$APP" >/dev/null 2>&1
