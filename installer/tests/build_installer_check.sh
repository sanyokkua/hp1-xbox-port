#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
# Builds the installer with RELATIVE paths from a scratch folder and checks the result:
#   - the app is made where the relative path says, and nothing else is created in the caller's folder;
#   - the binary holds no builder folder (the user folders or $HOME) in its strings, and is still signed.
# Slow (a release build). Run: installer/tests/build_installer_check.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$(mktemp -d)"; trap 'rm -rf "$WORK"' EXIT
cd "$WORK"
mkdir kit; echo "# log" > CHANGELOG.md; echo x > kit/readme.txt
cp "$HERE/installer.json" ./cfg.json
echo '<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024"><rect width="1024" height="1024" fill="red"/></svg>' > icon.svg
fail=0
U=U   # keeps the folder name out of this file
bad() { echo "FAIL: $*" >&2; fail=1; }

"$HERE/build_installer.sh" out --config cfg.json --changelog CHANGELOG.md --kit kit >build.log 2>&1 || { cat build.log; exit 1; }
APP="$(ls -d out/*" - Installer "[0-9]*.app 2>/dev/null | head -1)"
[ -n "$APP" ] || { cat build.log; bad "no app in the relative out folder"; exit 1; }
[ -f "$APP/Contents/Resources/CHANGELOG.md" ] || bad "relative --changelog not copied"
[ -f "$APP/Contents/Resources/kit/readme.txt" ] || bad "relative --kit not copied"
[ -f "$APP/Contents/Resources/installer.json" ] || bad "relative --config not copied"
[ -s "$APP/Contents/Resources/icon.icns" ] || bad "icon.svg next to the config did not become the icon"
extra="$(ls -A | grep -vxE 'out|build.log|cfg.json|CHANGELOG.md|icon.svg|kit' || true)"
[ -z "$extra" ] || bad "stray files in the caller's folder: $extra"

BIN="$APP/Contents/MacOS/InstallerApp"
if strings -a "$BIN" | grep -F -e "/${U}sers/" -e "$HOME" >hits.txt; then
  bad "the binary holds builder folders:"; head -5 hits.txt >&2
fi
codesign -v "$APP" || bad "the app is not validly signed"
[ "$fail" = 0 ] && echo "build_installer_check: ok"
exit "$fail"
