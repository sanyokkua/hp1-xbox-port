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

# A folder given with a slash at its end: the names made from it ("<data>.merge-log", "<app>/Contents/") would miss.
# mac/copy_disc.py drops it too.
while [[ "${PORT_DATA:-}" == ?*/ ]]; do PORT_DATA="${PORT_DATA%/}"; done
while [[ "${PORT_APP:-}" == ?*/ ]]; do PORT_APP="${PORT_APP%/}"; done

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

# Why the disc image cannot be used, in `disc_problem`; empty when it can.
check_disc() {
  local answer verdict game
  disc_problem=""
  answer="$(/usr/bin/python3 -IB "$PORT_KIT/bin/probe" "${PORT_SOURCE:-}")" ||
    { disc_problem="The disc image could not be read. Check that the file is still there and try again."; return; }
  verdict="$(printf '%s' "$answer" | /usr/bin/python3 -IB -c 'import json,sys; print(json.load(sys.stdin)["verdict"])')"
  game="$(printf '%s' "$answer" | /usr/bin/python3 -IB -c 'import json,sys; print(json.load(sys.stdin).get("game_id", ""))')"
  if [ "$verdict" != ok ]; then
    disc_problem="$(printf '%s' "$answer" | /usr/bin/python3 -IB -c 'import json,sys; print(json.load(sys.stdin).get("message", ""))')"
    disc_problem="${disc_problem:-That disc image is not the one this port supports.}"
  elif [ -n "${PORT_GAME:-}" ] && [ "$game" != "$PORT_GAME" ]; then
    disc_problem="This disc image now holds another game than the one chosen. Start the installer again and pick your disc image."
  fi
  disc_problem="${disc_problem//[[:cntrl:]]/ }"     # one protocol line, whatever a file on the disc is called
}

step_disc() {
  game_running && fail "$(quit_message)"
  if [ "$PORT_MODE" != rebuild ]; then
    # the probe already said ok when the disc was chosen; the player may have moved or swapped the file since
    if [ -e "${PORT_SOURCE:-}" ] || [ "$PORT_MODE" = install ]; then check_disc; else disc_problem="It was not found."; fi
    [ -n "$disc_problem" ] || return 0
    # Reinstall uses the disc image of the first install and never asks for one. When it cannot be used (or was never
    # known: an install the 0.1.x installer made), the installed game files do; step_copy then has nothing to copy.
    [ "$PORT_MODE" = reinstall ] || fail "$disc_problem"
    echo "LOG The disc image of the first install cannot be used ($disc_problem) Using the installed game files."
    PORT_MODE=rebuild
  fi
  # a copy that was killed half way is undone first, so the build never goes on with a file missing
  if [ -e "$PORT_DATA.merge-log" ] || [ -e "$PORT_DATA.merge-done" ]; then
    run_relayed "An earlier copy of the game files that was cut short could not be undone." \
      /usr/bin/python3 -IB "$PORT_KIT/mac/copy_disc.py" --recover "$PORT_DATA"
  fi
  # the game's files are already in place: check the program the build starts from
  /usr/bin/python3 -IB "$PORT_KIT/mac/xbe_check.py" ${GAME_ARGS[@]+"${GAME_ARGS[@]}"} "$PORT_DATA/default.xbe" >/dev/null 2>&1 ||
    fail "The game files in $PORT_DATA are missing or damaged. Close this window and open the installer again, choose Remove (your saves are kept), then install from your disc image."
  run_relayed "The game files in $PORT_DATA could not be checked." \
    /usr/bin/python3 -IB "$PORT_KIT/mac/copy_disc.py" ${GAME_ARGS[@]+"${GAME_ARGS[@]}"} --check "$PORT_DATA"
}

# True when the game folder holds nothing but the kept saves (PORT_KEEP, installer.json legacy_install.keep, one a
# line): what Remove leaves. Rollback and Remove never delete those, but they do delete all else in a folder that was
# announced, so any doubt (another name, other letter case, a link) means no.
only_kept_saves() {
  local entry name found=1
  [ -d "$PORT_DATA" ] && [ ! -L "$PORT_DATA" ] || return 1
  while IFS= read -r -d '' entry; do
    name="${entry##*/}"
    case "$name" in
      .DS_Store) [ -f "$entry" ] && [ ! -L "$entry" ] && continue; return 1 ;;
      ""|*$'\n'*) return 1 ;;
    esac
    case $'\n'"${PORT_KEEP:-}"$'\n' in *$'\n'"$name"$'\n'*) found=0 ;; *) return 1 ;; esac
  done < <(find "$PORT_DATA" -mindepth 1 -maxdepth 1 -print0 2>/dev/null || printf '/\0')     # unreadable: no
  return "$found"
}

step_copy() {
  [ "$PORT_MODE" = rebuild ] && return 0
  # copy_disc.py fills "<data>.part" and renames it, or merges it into an existing folder (UDATA and TDATA stay)
  trap 'rm -rf "$PORT_DATA.part"; exit 143' TERM INT
  if [ ! -e "$PORT_DATA" ] || only_kept_saves; then created "$PORT_DATA"; fi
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
  local old_version
  # only a game's own migration needs the version: without one, a damaged app is simply replaced
  old_version="$(app_version "$PORT_APP")" || [ ! -f "$(migration_script)" ] ||
    fail "The installed app's version could not be read ($PORT_APP/Contents/Info.plist is damaged). Nothing was changed."
  mark_migration "$old_version"   # before the swap: a migration that fails or is cut short after it is tried again
  swap_app
  migrate_old_layout "$old_version"
  # the signals stay ignored to the end of the script: Finish is the last step, and a Stop sent just before it began
  # may still arrive; ending after the swap but before DONE would make the installer roll back the record only
}

# The player folder: ~/Library/Application Support/<the game's title> (the game's own, fixed; never a target).
player_root() {
  local title
  title="$(game_title)" && [ -n "$title" ] && [ "$title" != "the game" ] || return 1
  printf '%s\n' "$HOME/Library/Application Support/$title"
}

# A game's own upgrade of an earlier version's files (saves in another folder, renamed settings): the kit's
# games/<id>/installer/migrate.sh, when the game has one. It runs after the swap (until then the old app may still be
# the one that runs, and it reads them where they were) as
#   bash migrate.sh <version of the app it replaced ("" when none)>
# with the PORT_* variables and PLAYER_ROOT (the player folder, "" when unknown) set, prints LOG lines, and exits 0
# once everything is moved. Before the swap a pending mark (<player folder>/migrate.pending: that version) is written,
# and it is removed only after the migration succeeded: a run that fails, or that ends between the swap and the
# migration, is retried by the next install with the version it first marked (the swap has put the new app in place
# by then). A failure is only logged; nothing here is announced (saves and settings are kept on Remove).
# A game may also have games/<id>/installer/before_swap.sh, run the same way (same variables, the marked version) after
# the mark and before the swap, e.g. to copy files the new app would write over on quit before a retry: its failure
# ends the install there, nothing swapped.
MIGRATE_MARK="migrate.pending"
migration_script() { printf '%s\n' "$PORT_KIT/games/$GAME/installer/migrate.sh"; }

migration_env() {   # <player folder> <command...>: a game's migration script, with the variables it is given
  local root="$1"; shift
  PLAYER_ROOT="$root" PORT_DATA="$PORT_DATA" PORT_SAVES="$PORT_SAVES" PORT_APP="$PORT_APP" PORT_LOGS="${PORT_LOGS:-}" \
    PORT_KIT="$PORT_KIT" "$@"
}

# The version of an installed app ("" when there is none or its Info.plist has no version); 1 when the Info.plist is
# there but cannot be read.
app_version() {
  [ -e "$1/Contents/Info.plist" ] || return 0
  /usr/bin/plutil -lint -s "$1/Contents/Info.plist" >/dev/null 2>&1 || return 1
  /usr/bin/plutil -extract CFBundleShortVersionString raw -o - "$1/Contents/Info.plist" 2>/dev/null || true
}

# Before the swap; an earlier run's mark is kept, with its version. A mark that cannot be written and read back as
# written, or an earlier one that cannot be read, ends the install here (nothing swapped, the installer rolls back):
# without it a failed migration would never be tried again. Then the game's before_swap.sh, if any.
mark_migration() {     # <old version>
  local root m version before
  [ -f "$(migration_script)" ] || return 0
  root="$(player_root)" || return 0
  m="$root/$MIGRATE_MARK"
  if [ -e "$m" ] || [ -L "$m" ]; then
    [ -f "$m" ] && [ -r "$m" ] && version="$(cat "$m" 2>/dev/null)" ||
      fail "$m cannot be read (it should be a file holding the earlier version, needed to move that version's files safely). Check that it is a readable file, then press Try again."
  else
    { mkdir -p "$root" && printf '%s\n' "$1" > "$m.tmp" && mv "$m.tmp" "$m"; } 2>/dev/null &&
      version="$(cat "$m" 2>/dev/null)" && [ "$version" = "$1" ] ||
      fail "Could not write $m (needed to move the earlier version's files safely). Check that the folder can be written, then press Try again."
  fi
  before="$PORT_KIT/games/$GAME/installer/before_swap.sh"
  [ ! -f "$before" ] || migration_env "$root" bash "$before" "$version" ||
    fail "The earlier version's files could not be prepared for the update (see the log). Nothing was changed; press Try again."
}

migrate_old_layout() {     # <old version>
  local script root="" version="${1:-}"
  script="$(migration_script)"
  [ -f "$script" ] || return 0
  root="$(player_root)" || root=""
  [ -n "$root" ] && [ -f "$root/$MIGRATE_MARK" ] && version="$(cat "$root/$MIGRATE_MARK")"
  if migration_env "$root" bash "$script" "$version"; then
    [ -z "$root" ] || rm -f "$root/$MIGRATE_MARK"
  else
    echo "LOG Some files of the earlier version were not moved; the next install or rebuild tries again."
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
  # on another volume mv copies, and a full disk leaves half an app: it goes, and the EXIT trap brings the old one back
  mv "$PORT_WORK/app.new" "$PORT_APP" || { rm -rf "$PORT_APP"; fail "The new app could not be put in place: $PORT_APP"; }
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
