#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# The install script of the porting kit's installer. It ships as kit/bin/install_steps.sh.
#
# The installer app runs it with PORT_SOURCE, PORT_APP, PORT_DATA, PORT_SAVES, PORT_LOGS, PORT_KIT, PORT_WORK,
# PORT_MODE (install|rebuild|reinstall) and PORT_JOBS set (and PORT_GAME=<games[].id>), and reads its stdout lines (porting kit,
# docs/release-and-installer.md section 2.4): STEP, PROGRESS, CREATED, LOG, ERROR, DONE.
#
# Rules this script keeps:
#  - every path it creates inside a target or PORT_WORK is announced with CREATED before it is written;
#  - the player's saves and settings are never announced (they are kept on a rollback and on Remove), and the new
#    app is built in PORT_WORK and swapped into PORT_APP as the very last action.
set -u

APP_VERSION_FILE="VERSION"

fail() { echo "ERROR $1"; exit 1; }
created() { echo "CREATED $1"; }
make_dir() { [ -d "$1" ] || { created "$1"; mkdir -p "$1" || fail "Could not create $1."; }; }
run_step() { echo "STEP $1"; "step_$1"; echo "DONE $1"; }
# The game: PORT_GAME, or the only game in the kit that has a lift/ folder (a ready game).
# GAME_ARGS is "--game <id>" for the kit's Python tools when the installer names the game, else nothing.
GAME="${PORT_GAME:-}"
GAME_ARGS=()
[ -n "$GAME" ] && GAME_ARGS=(--game "$GAME")
resolve_game() {
  [ -n "$GAME" ] && return 0
  local dir found=()
  for dir in "$PORT_KIT"/games/*/; do
    [ -d "${dir}lift" ] && found+=("$(basename "$dir")")
  done
  [ "${#found[@]}" -eq 1 ] ||
    fail "The installer did not say which game to build, and the kit holds ${#found[@]} ready games (it needs exactly one)."
  GAME="${found[0]}"
  GAME_ARGS=(--game "$GAME")
}

# Runs a command and passes its stdout lines (PROGRESS, ERROR, ...) on. When it fails, the script ends: with the
# command's own ERROR line, or with the message given as the first argument when it printed none.
run_relayed() {
  local fallback="$1" line rc=1 saw_error=0
  shift
  while IFS= read -r line; do
    case "$line" in
      "@exit "*) rc="${line#@exit }" ;;
      ERROR*) saw_error=1; echo "$line" ;;
      *) echo "$line" ;;
    esac
  done < <("$@"; echo "@exit $?")
  [ "$rc" = 0 ] && return 0
  [ "$saw_error" = 1 ] && exit 1
  fail "$fallback"
}

step_clt() {
  if ! { dir="$(xcode-select -p 2>/dev/null)" && [ -d "$dir" ] && xcrun --find clang >/dev/null 2>&1 &&
         /usr/bin/python3 -IB -c pass >/dev/null 2>&1; }; then
    fail "Apple's Command Line Tools are missing. Open Terminal, type: xcode-select --install   Wait until it finishes, then press Try again."
  fi
}

step_disc() {
  if [ "$PORT_MODE" = rebuild ]; then
    # the game's files are already in place: check the program the build starts from
    /usr/bin/python3 -IB "$PORT_KIT/mac/xbe_check.py" ${GAME_ARGS[@]+"${GAME_ARGS[@]}"} "$PORT_DATA/default.xbe" >/dev/null 2>&1 ||
      fail "The game files in $PORT_DATA are missing or are not the supported disc. Choose Reinstall and pick your disc image again."
    return 0
  fi
  # the probe already said ok when the disc was chosen; the player may have swapped the file since
  local answer verdict message game
  answer="$(/usr/bin/python3 -IB "$PORT_KIT/bin/probe" "$PORT_SOURCE")" ||
    fail "The disc image could not be read. Check that the file is still there and try again."
  verdict="$(printf '%s' "$answer" | /usr/bin/python3 -IB -c 'import json,sys; print(json.load(sys.stdin)["verdict"])')"
  game="$(printf '%s' "$answer" | /usr/bin/python3 -IB -c 'import json,sys; print(json.load(sys.stdin).get("game_id", ""))')"
  if [ -n "${PORT_GAME:-}" ] && [ "$verdict" = ok ] && [ "$game" != "$PORT_GAME" ]; then
    fail "This disc image now holds another game than the one chosen. Start the installer again and pick your disc image."
  fi
  if [ "$verdict" != ok ]; then
    message="$(printf '%s' "$answer" | /usr/bin/python3 -IB -c 'import json,sys; print(json.load(sys.stdin).get("message", ""))')"
    fail "${message:-That disc image is not the one this port supports.}"
  fi
}

step_copy() {
  [ "$PORT_MODE" = rebuild ] && return 0
  # copy_disc.py fills "<data>.part" and renames it, or merges it into an existing folder (UDATA and TDATA stay)
  trap 'rm -rf "$PORT_DATA.part"; exit 143' TERM INT
  [ -e "$PORT_DATA" ] || created "$PORT_DATA"
  run_relayed "The game files could not be copied from the disc image." \
    /usr/bin/python3 -IB "$PORT_KIT/mac/copy_disc.py" ${GAME_ARGS[@]+"${GAME_ARGS[@]}"} "$PORT_SOURCE" "$PORT_DATA"
  trap - TERM INT
}

step_translate() {
  make_dir "$PORT_WORK"
  run_relayed "The game's program could not be translated." \
    bash "$PORT_KIT/mac/build_game.sh" translate "$PORT_KIT" "$GAME" "$PORT_DATA/default.xbe" "$PORT_WORK"
}

step_compile() {
  make_dir "$PORT_WORK"
  RECOMP_BUILD_JOBS="${PORT_JOBS:-}" run_relayed "The game code could not be compiled." \
    bash "$PORT_KIT/mac/build_game.sh" compile "$PORT_KIT" "$GAME" "$PORT_KIT/libs" "$PORT_WORK" "$PORT_WORK/$GAME"
}

step_app() {
  # The folder PORT_APP sits in is made by the installer. PORT_APP itself is untouched until the swap in step_finish.
  make_dir "$PORT_WORK"
  # a leftover from a run that died without a rollback must not block this one
  rm -rf "$PORT_WORK/app.new"
  make_dir "$PORT_WORK/app.new"
  local icon="$PORT_WORK/$GAME.icns"
  echo "PROGRESS 10 Making the icon from the disc's title image"
  if ! bash "$PORT_KIT/mac/make_icon.sh" "$PORT_DATA/default.xbe" "$icon" >/dev/null; then
    echo "LOG No icon could be made; the app gets the plain one."
    icon=-
  fi
  echo "PROGRESS 50 Assembling the app"
  bash "$PORT_KIT/mac/assemble_app.sh" "$PORT_KIT/games/$GAME/game.json" "$PORT_WORK/$GAME" "$PORT_KIT/libs" "$icon" "$PORT_WORK/app.new" \
    "$(cat "$PORT_KIT/$APP_VERSION_FILE")" || fail "The app could not be put together."
}

step_finish() {
  # the build work goes; the new app waits in PORT_WORK/app.new for the swap
  find "$PORT_WORK" -mindepth 1 -maxdepth 1 ! -name app.new -exec rm -rf {} +
  [ -d "$PORT_WORK/app.new" ] || fail "The new app was not built."
  swap_app
}

# The old app is moved aside inside PORT_WORK, the new one renamed into place, then the old one deleted. Anything that
# fails before the rename leaves the old app where it was. A Stop (TERM, INT) is ignored while the two moves run, and an
# EXIT trap puts the old app back if the script ends with no app in place. app.old is not announced (a rollback must
# never delete the only app), and PORT_APP is announced once the rename has worked.
restore_old_app() {
  if [ ! -e "$PORT_APP" ] && [ -e "$PORT_WORK/app.old" ]; then mv "$PORT_WORK/app.old" "$PORT_APP"; fi
}

swap_app() {
  trap '' TERM INT
  trap restore_old_app EXIT
  if [ -e "$PORT_APP" ]; then
    mv "$PORT_APP" "$PORT_WORK/app.old" || fail "The old app could not be moved aside: $PORT_APP"
  fi
  mv "$PORT_WORK/app.new" "$PORT_APP" || fail "The new app could not be put in place: $PORT_APP"
  created "$PORT_APP"
  trap - EXIT
  rm -rf "$PORT_WORK/app.old"
  rmdir "$PORT_WORK" 2>/dev/null || true   # nothing is left in it
  trap - TERM INT
}

# when sourced (by the tests), only the functions are defined
[ "${BASH_SOURCE[0]}" = "$0" ] || return 0
resolve_game
for id in clt disc copy translate compile app finish; do run_step "$id"; done
exit 0
