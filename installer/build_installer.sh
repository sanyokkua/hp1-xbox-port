#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
# Builds "<name> - Installer <version>.app" with the Command Line Tools' Swift (arm64, macOS 15 or newer) and signs it ad hoc.
#
#   build_installer.sh <out dir> [--config installer.json] [--changelog CHANGELOG.md] [--kit <kit folder>]
#
# --config defaults to the installer.json next to this script. --changelog and --kit are copied into the app's
# Resources when given. <name> is the config's "installer_name", else its title: the version keeps saved installers apart.
# icon.svg next to the config becomes the app's icon. The app holds no game code: put none in the kit folder.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="" CONFIG="$HERE/installer.json" CHANGELOG="" KIT=""
while [ $# -gt 0 ]; do
  case "$1" in
    --config) CONFIG="$2"; shift 2 ;;
    --changelog) CHANGELOG="$2"; shift 2 ;;
    --kit) KIT="$2"; shift 2 ;;
    -*) echo "unknown option: $1" >&2; exit 2 ;;
    *) [ -z "$OUT" ] || { echo "only one output folder" >&2; exit 2; }; OUT="$1"; shift ;;
  esac
done
[ -n "$OUT" ] || { echo "usage: $0 <out dir> [--config f] [--changelog f] [--kit dir]" >&2; exit 2; }
[ -f "$CONFIG" ] || { echo "no such config: $CONFIG" >&2; exit 2; }
[ -z "$CHANGELOG" ] || [ -f "$CHANGELOG" ] || { echo "no such changelog: $CHANGELOG" >&2; exit 2; }
[ -z "$KIT" ] || [ -d "$KIT" ] || { echo "no such kit folder: $KIT" >&2; exit 2; }

# the script changes directory to build, so every path argument becomes absolute first
abs_dir() { mkdir -p "$1" && (cd "$1" && pwd); }
abs_file() { echo "$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"; }
OUT="$(abs_dir "$OUT")"
CONFIG="$(abs_file "$CONFIG")"
[ -z "$CHANGELOG" ] || CHANGELOG="$(abs_file "$CHANGELOG")"
[ -z "$KIT" ] || KIT="$(cd "$KIT" && pwd)"

# name, bundle id and version come from the config; python3 (a Command Line Tools tool) reads the JSON
field() { /usr/bin/python3 -IB -c 'import json,sys; print(json.load(open(sys.argv[1]))[sys.argv[2]])' "$CONFIG" "$1"; }
NAME="$(/usr/bin/python3 -IB -c 'import json,sys; c=json.load(open(sys.argv[1])); print(c.get("installer_name") or c["title"])' "$CONFIG")"; VERSION="$(field version)"; BUNDLE_ID="$(field bundle_id)"
case "$NAME" in */*|"") echo "the name must not be empty or contain a slash" >&2; exit 2 ;; esac

APP="$OUT/$NAME - Installer $VERSION.app"
rm -rf "$APP"
ICON="$(dirname "$CONFIG")/icon.svg"; [ -f "$ICON" ] || ICON=""

cd "$HERE"
swift build -c release --arch arm64 --product InstallerApp
BIN="$(swift build -c release --arch arm64 --show-bin-path)/InstallerApp"
[ -x "$BIN" ] || { echo "build did not produce $BIN" >&2; exit 1; }

mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp "$BIN" "$APP/Contents/MacOS/InstallerApp"
cp "$CONFIG" "$APP/Contents/Resources/installer.json"
[ -z "$CHANGELOG" ] || cp "$CHANGELOG" "$APP/Contents/Resources/CHANGELOG.md"
[ -z "$ICON" ] || "$HERE/dmg/make_icon.sh" "$ICON" "$APP/Contents/Resources/icon.icns"
[ -z "$KIT" ] || cp -R "$KIT" "$APP/Contents/Resources/kit"

# plistlib escapes quotes, apostrophes and ampersands in the name
/usr/bin/python3 -IB - "$APP/Contents/Info.plist" "$NAME - Installer $VERSION" "$BUNDLE_ID" "$VERSION" "$ICON" <<'PY'
import plistlib, sys
path, name, bundle_id, version, icon = sys.argv[1:6]
info = {
    "CFBundleName": name,
    "CFBundleDisplayName": name,
    "CFBundleIdentifier": bundle_id,
    "CFBundleVersion": version,
    "CFBundleShortVersionString": version,
    "CFBundleExecutable": "InstallerApp",
    "CFBundlePackageType": "APPL",
    "CFBundleInfoDictionaryVersion": "6.0",
    "LSMinimumSystemVersion": "15.0",
    "NSHighResolutionCapable": True,
    "NSPrincipalClass": "NSApplication",
}
if icon:
    info["CFBundleIconFile"] = "icon"
plistlib.dump(info, open(path, "wb"))
PY

# the build keeps debug symbols with the builder's folders in them: strip them, then sign again (strip breaks the signature)
strip -S "$APP/Contents/MacOS/InstallerApp"
codesign -s - --force "$APP"
codesign -v "$APP"
echo "built: $APP"
