#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
# The port's install script. The installer app runs it with PORT_SOURCE, PORT_APP, PORT_DATA, PORT_SAVES, PORT_LOGS,
# PORT_KIT, PORT_WORK, PORT_MODE (install|rebuild|reinstall) and PORT_JOBS set (with several games, installer.json
# schema 2, also PORT_GAME=<games[].id>), and reads its stdout lines (docs/release-and-installer.md section 2.4):
#   STEP <id>   PROGRESS <0-100> [text]   CREATED <absolute path>   LOG <text>   ERROR <plain message>   DONE <id>
# Every file or folder this script creates must be reported with CREATED, before it is used: the installer deletes
# exactly those paths when the install is stopped or fails. Only paths inside the four targets and PORT_WORK are
# accepted. stderr goes to the install log. Copy to kit/bin/install_steps.sh and fill every TODO(port).
set -u

fail() { echo "ERROR $1"; exit 1; }
created() { echo "CREATED $1"; }
# A first install may land in a data folder that already holds files (an earlier copy, the player's own). Announce only
# paths that did not exist before; leave existing ones alone (do not overwrite, do not announce): a rollback would
# otherwise delete files the player had. Use this for every file or folder you create outside PORT_WORK.
make_new() { [ -e "$1" ] && { echo "LOG kept existing $1"; return 1; }; return 0; }
make_dir() { [ -d "$1" ] || { mkdir -p "$1" || fail "Could not create $1."; created "$1"; }; }
run_step() { echo "STEP $1"; "step_$1"; echo "DONE $1"; }

step_clt() {
  # Apple's Command Line Tools: needed for clang.
  if ! { dir="$(xcode-select -p 2>/dev/null)" && [ -d "$dir" ] && xcrun --find clang >/dev/null 2>&1; }; then
    fail "Apple's Command Line Tools are missing. Open Terminal, type: xcode-select --install   Wait until it finishes, then press Try again."
  fi
}

step_disc() {
  [ "$PORT_MODE" = rebuild ] && return 0          # rebuild reuses the game data and needs no source
  # TODO(port): check the source again (the probe already said ok, but the player may have swapped the file).
  verdict="$("$PORT_KIT/bin/probe" "$PORT_SOURCE" | /usr/bin/python3 -IB -c 'import json,sys; print(json.load(sys.stdin)["verdict"])')"
  [ "$verdict" = ok ] || fail "That disc image is not the one this port supports."
}

step_copy() {
  [ "$PORT_MODE" = rebuild ] && return 0
  make_dir "$PORT_DATA"
  make_dir "$PORT_WORK"
  # TODO(port): copy the game's files from PORT_SOURCE (image or folder) into PORT_DATA, one CREATED per top-level
  # file or folder, PROGRESS lines as it goes. Check each file against the port's hash list.
  # PORT_DATA may already hold files. For each top-level path: `if make_new "$dest"; then copy; created "$dest"; fi`.
  # An existing path is left alone and not announced. If an existing game file fails the hash list, fail with a plain
  # message ("... already holds a different file named X. Move it away and try again.") instead of overwriting it.
  echo "PROGRESS 100 TODO(port): copy the game files"
}

step_translate() {
  make_dir "$PORT_WORK"
  # TODO(port): run the recompiler on the main executable in PORT_DATA; write its output under PORT_WORK.
  # A long step must print "PROGRESS <percent> <text>" every 2 to 5 seconds and "LOG <line>" for what the tool says
  # (docs/release-and-installer.md section 2.4): run the tool in the background with its output in a file, and
  # loop `while kill -0 $pid` printing the progress it has made. Without that the window looks frozen.
  echo "PROGRESS 100 TODO(port): run the recompiler"
}

step_compile() {
  # TODO(port): compile PORT_WORK's generated code with clang using PORT_JOBS jobs, link with the kit's objects in
  # PORT_KIT. Print PROGRESS lines. On failure: fail "The game code could not be compiled. ..."
  echo "PROGRESS 100 TODO(port): compile with $PORT_JOBS jobs"
}

step_app() {
  # The folder $PORT_APP sits in (for example ~/Applications) is made by the installer: do not announce it.
  # APP SWAP RULE: a rebuild must never leave the player without an app. So do NOT touch $PORT_APP here. Build the new
  # app in the work folder and announce it; the swap is the very last action of this script (step_finish).
  make_dir "$PORT_WORK"
  make_dir "$PORT_WORK/app.new"
  # TODO(port): assemble the app inside "$PORT_WORK/app.new" (Info.plist, program, libraries, icon from the disc, ad hoc
  # codesign). It is a folder: it is announced above, so every file in it is rolled back with it.
  make_dir "$PORT_SAVES"
  echo "PROGRESS 100 TODO(port): assemble the app"
}

step_finish() {
  # The last step is the commit: the installer offers no Stop in it, and a Stop signal sent just before is ignored here,
  # so the run never ends between the swap and what follows it (release-and-installer.md 2.4).
  trap '' TERM INT
  # TODO(port): refuse while the game runs (install_steps.sh: game_running), before the swap.
  # TODO(port): remove temporary build files that are not worth keeping (only paths you reported with CREATED).
  # Nothing after the swap below may fail, so keep every other check and cleanup above it.
  swap_app
}

# The last action of the script. Move the old app aside inside PORT_WORK, rename the new one into place, then delete
# the old one. If anything fails before the rename, the old app is still where it was. A "CREATED" for $PORT_APP is
# harmless on a rebuild (it is already in the manifest, so a rollback does not delete the earlier app) and needed on a
# first install (the app is new then, and rollback must be able to remove it).
swap_app() {
  [ -d "$PORT_WORK/app.new" ] || fail "The new app was not built."
  if [ -e "$PORT_APP" ]; then
    mv "$PORT_APP" "$PORT_WORK/app.old" || fail "The old app could not be moved aside: $PORT_APP"
    created "$PORT_WORK/app.old"
  fi
  created "$PORT_APP"
  if ! mv "$PORT_WORK/app.new" "$PORT_APP"; then
    [ -e "$PORT_WORK/app.old" ] && mv "$PORT_WORK/app.old" "$PORT_APP"      # put the old app back
    fail "The new app could not be put in place: $PORT_APP"
  fi
  rm -rf "$PORT_WORK/app.old"
}

for id in clt disc copy translate compile app finish; do run_step "$id"; done
exit 0
