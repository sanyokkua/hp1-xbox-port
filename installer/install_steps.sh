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

# The game's title (games/<id>/game.json); "the game" when it cannot be read.
game_title() {
  /usr/bin/python3 -IB -c 'import json,sys; print(json.load(open(sys.argv[1]))["title"])' \
    "$PORT_KIT/games/$GAME/game.json" 2>/dev/null || echo "the game"
}

# True while a program from inside the installed app runs (the game). It writes its settings on quit and its saves
# while it plays, so they must not move under it, and its app is the one being replaced.
game_running() {
  local cmd
  [ -d "$PORT_APP" ] || return 1
  while IFS= read -r cmd; do
    case "$cmd" in "$PORT_APP/Contents/"*) return 0 ;; esac
  done < <(/bin/ps -axww -o command= 2>/dev/null)
  return 1
}

quit_message() { echo "Quit $(game_title) first (it is running), then press Try again."; }

# At the end of the app step, while Stop still works: the player may have started the game during the build. Waits
# up to PORT_GAME_WAIT seconds (default 10 minutes) for it to quit.
wait_for_game() {
  local waited=0 limit="${PORT_GAME_WAIT:-600}"
  game_running || return 0
  echo "PROGRESS 95 Waiting: Quit $(game_title) to finish the install."
  while game_running; do
    [ "$waited" -ge "$limit" ] && fail "$(quit_message)"
    sleep 1; waited=$((waited + 1))
  done
}

step_disc() {
  game_running && fail "$(quit_message)"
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
  wait_for_game
}

step_finish() {
  # The commit: the installer offers no Stop here, and a Stop signal sent just before is ignored from the first line,
  # so the run never ends between the swap and the saves and settings move (the player would have the new app while
  # the installer reports a rollback). Everything that can fail comes before the swap.
  trap '' TERM INT
  game_running && fail "$(quit_message)"
  # the build work goes; the new app waits in PORT_WORK/app.new for the swap
  find "$PORT_WORK" -mindepth 1 -maxdepth 1 ! -name app.new -exec rm -rf {} +
  [ -d "$PORT_WORK/app.new" ] || fail "The new app was not built."
  swap_app
  migrate_old_layout
  # the signals stay ignored to the end of the script: Finish is the last step, and a Stop sent just before it began
  # may still arrive; ending after the swap but before DONE would make the installer roll back the record only
}

# The player folder: ~/Library/Application Support/<the game's title> (the game's own, fixed; never a target).
player_root() {
  local title
  title="$(game_title)" && [ -n "$title" ] && [ "$title" != "the game" ] || return 1
  printf '%s\n' "$HOME/Library/Application Support/$title"
}

# 0.1.x (the bash installer) kept the game's own saves in the data folder (UDATA, TDATA), the build in the player
# folder's build/, and settings.ini with other keys. This version reads the saves from <saves>/xboxrecomp (the
# runtime's save folder). Done once, after the new app is in place: until the swap the old app may still be the one
# that runs, and it reads them where they were. Nothing here is announced: saves and settings are kept on Remove.
# A failure is only logged; the old files stay where they are.
# Moves what is in $1 into $2, folder by folder; a file that $2 already has stays where it was (never overwritten).
merge_saves() {
  local child name
  while IFS= read -r -d '' child; do
    name="${child##*/}"
    if [ ! -e "$2/$name" ] && [ ! -L "$2/$name" ]; then
      if mv "$child" "$2/$name"; then echo "LOG Moved the earlier version's saves $child to $2/$name."
      else echo "LOG Could not move $child to $2."; fi
    elif [ -d "$child" ] && [ ! -L "$child" ] && [ -d "$2/$name" ] && [ ! -L "$2/$name" ]; then
      merge_saves "$child" "$2/$name"
    else
      echo "LOG Kept $child where it was: $2 already has $name."
    fi
  done < <(find "$1" -mindepth 1 -maxdepth 1 -print0)
  rmdir "$1" 2>/dev/null || true
}

# True when one of the paths after the first is the first or inside it.
inside() {
  local dir="${1%/}" p
  shift
  for p in "$@"; do
    [ -n "$p" ] || continue
    case "${p%/}/" in "$dir"/*) return 0 ;; esac
  done
  return 1
}

migrate_old_layout() {
  local name src dst root
  for name in UDATA TDATA; do
    src="$PORT_DATA/$name"; dst="$PORT_SAVES/xboxrecomp/$name"
    [ -d "$src" ] && [ ! -L "$src" ] || continue
    mkdir -p "$dst" || { echo "LOG Could not make $dst; the saves stay in $src."; continue; }
    merge_saves "$src" "$dst"
  done
  root="$(player_root)" || { echo "LOG The player folder is unknown; the earlier settings were not looked at."; return 0; }
  if [ -d "$root/player" ]; then
    /usr/bin/python3 -IB "$PORT_KIT/mac/migrate_settings.py" "$root/player" ||
      echo "LOG The earlier settings could not be moved; the game starts with its defaults."
  fi
  # the old build folder goes, unless the player chose a target inside it
  if [ -d "$root/build" ] && [ ! -L "$root/build" ] && ! inside "$root/build" "$PORT_APP" "$PORT_DATA" "$PORT_SAVES" "${PORT_LOGS:-}"; then
    rm -rf "$root/build" && echo "LOG Removed the earlier installer's build folder $root/build."
  fi
  return 0
}

# The old app is moved aside inside PORT_WORK, the new one renamed into place, then the old one deleted. Anything that
# fails before the rename leaves the old app where it was. A Stop (TERM, INT) is ignored while the two moves run, and an
# EXIT trap puts the old app back if the script ends with no app in place. The Stop signals stay ignored after it: the
# caller (step_finish) moves the saves and settings next and ends the ignoring itself. app.old is not announced (a rollback must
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
}

# when sourced (by the tests), only the functions are defined
[ "${BASH_SOURCE[0]}" = "$0" ] || return 0
resolve_game
for id in clt disc copy translate compile app finish; do run_step "$id"; done
exit 0
