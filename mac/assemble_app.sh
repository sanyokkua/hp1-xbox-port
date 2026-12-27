#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# Puts the game's .app together from the built program: its libraries (SDL2 = sdl2-compat, and SDL3, when game.json names
# no others) in Frameworks, the icon in Resources, ad hoc signed.
#
#   assemble_app.sh <game.json> <binary> <libs dir> <icon .icns, or - for none> <app path> <version>
#
# From game.json: "title" is the app's name, "bundle_id" its identifier, "id" the name of the executable and the icon,
# "category" (optional) the LSApplicationCategoryType (default public.app-category.games).
# "frameworks" (optional) lists the libraries to copy from <libs dir>, under their own names (a game written against SDL3
# or Vulkan: ["libSDL3.0.dylib", "libMoltenVK.dylib"]). Without it <libs dir> holds libSDL2-2.0.0.dylib and
# libSDL3.0.dylib. It writes only inside <app path> (made if missing) and
# refuses a folder that already holds an app. Moving the app into place is the caller's job (install_steps.sh).
set -euo pipefail

[ $# -eq 6 ] || { echo "usage: $0 <game.json> <binary> <libs dir> <icon.icns|-> <app path> <version>" >&2; exit 2; }
GAME_JSON="$1" BIN="$2" LIBS="$3" ICON="$4" APP="$5" VERSION="$6"
field() { /usr/bin/python3 -IB -c 'import json,sys; print(json.load(open(sys.argv[1]))[sys.argv[2]])' "$GAME_JSON" "$1"; }
TITLE="$(field title)" BUNDLE_ID="$(field bundle_id)" ID="$(field id)"
CATEGORY="$(/usr/bin/python3 -IB -c 'import json,sys; print(json.load(open(sys.argv[1])).get("category") or "public.app-category.games")' "$GAME_JSON")"
[ -n "$TITLE" ] && [ -n "$BUNDLE_ID" ] && [ -n "$ID" ] || { echo "$GAME_JSON lacks id, title or bundle_id" >&2; exit 1; }
# one name a line; empty when game.json lists none
FRAMEWORKS="$(/usr/bin/python3 -IB - "$GAME_JSON" "$LIBS" <<'PY'
import json, os, sys
game, libs = json.load(open(sys.argv[1])), sys.argv[2]
names = game.get("frameworks")
if names is not None:
    if not isinstance(names, list) or not names:
        sys.exit('"frameworks" is not a list of library names')
    for name in names:
        if not isinstance(name, str) or not name.endswith(".dylib") or "/" in name or "\n" in name:
            sys.exit('"frameworks" holds %r: not a library name' % (name,))
        if not os.path.isfile(os.path.join(libs, name)):
            sys.exit("%s is not in %s" % (name, libs))
    print("\n".join(names))
PY
)" || { echo "$GAME_JSON: bad \"frameworks\"" >&2; exit 1; }
[ ! -e "$APP/Contents" ] || { echo "$APP already holds an app" >&2; exit 1; }

mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Frameworks" "$APP/Contents/Resources"
cp "$BIN" "$APP/Contents/MacOS/$ID"
if [ -n "$FRAMEWORKS" ]; then
  while IFS= read -r lib; do cp "$LIBS/$lib" "$APP/Contents/Frameworks/$lib"; done <<< "$FRAMEWORKS"
else
  cp "$LIBS/libSDL2-2.0.0.dylib" "$APP/Contents/Frameworks/"
  cp "$LIBS/libSDL3.0.dylib" "$APP/Contents/Frameworks/libSDL3.dylib"   # sdl2-compat loads @loader_path/libSDL3.dylib
fi
[ "$ICON" = - ] || cp "$ICON" "$APP/Contents/Resources/$ID.icns"

# plistlib escapes ampersands and angle brackets in the title
/usr/bin/python3 -IB - "$APP/Contents/Info.plist" "$TITLE" "$BUNDLE_ID" "$ID" "$CATEGORY" "$VERSION" <<'PY'
import plistlib, sys
path, title, bundle_id, game_id, category, version = sys.argv[1:]
with open(path, "wb") as f:
    plistlib.dump({
        "CFBundleName": title,
        "CFBundleDisplayName": title,
        "CFBundleIdentifier": bundle_id,
        "CFBundleExecutable": game_id,
        "CFBundleIconFile": game_id,
        "CFBundlePackageType": "APPL",
        "CFBundleShortVersionString": version,
        "CFBundleVersion": version,
        "LSMinimumSystemVersion": "15.0",
        "LSApplicationCategoryType": category,
        "NSHighResolutionCapable": True,
        "GCSupportsControllerUserInteraction": True,
    }, f)
PY

codesign --force --sign - "$APP"/Contents/Frameworks/*.dylib >/dev/null 2>&1
codesign --force --sign - "$APP" >/dev/null 2>&1
