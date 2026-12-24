#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# HP1's upgrade from 0.1.x (the bash installer), run by the shared install script after the app swap
# (installer/install_steps.sh migrate_old_layout; it ships as kit/games/hp1/installer/migrate.sh):
#   bash migrate.sh <version of the app it replaced>     PORT_DATA, PORT_SAVES, PORT_APP, PORT_LOGS, PLAYER_ROOT set
# 0.1.x kept the game's own saves in the data folder (UDATA, TDATA), the build in the player folder's build/, and
# settings.ini with other keys. This version reads the saves from <saves>/xboxrecomp (the runtime's save folder).
# Every part looks at the files, not the version: what was moved is not there any more, so a run that did not finish
# is finished by the next one. Nothing here is announced: saves and settings are kept on Remove. Prints LOG lines;
# exit 1 when something could not be moved (the old files stay where they are and the next install tries again).
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
failed=0

# Moves what is in $1 into $2, folder by folder; a file that $2 already has stays where it was (never overwritten).
merge_saves() {
  local child name list
  list="$(mktemp)" || { echo "LOG Could not list $1."; failed=1; return; }
  find "$1" -mindepth 1 -maxdepth 1 -print0 > "$list" || { echo "LOG Could not read $1; its saves stay there."; failed=1; }
  while IFS= read -r -d '' child; do
    name="${child##*/}"
    if [ ! -e "$2/$name" ] && [ ! -L "$2/$name" ]; then
      if mv "$child" "$2/$name"; then echo "LOG Moved the earlier version's saves $child to $2/$name."
      else echo "LOG Could not move $child to $2."; failed=1; fi
    elif [ -d "$child" ] && [ ! -L "$child" ] && [ -d "$2/$name" ] && [ ! -L "$2/$name" ]; then
      merge_saves "$child" "$2/$name"
    else
      echo "LOG Kept $child where it was: $2 already has $name."
    fi
  done < "$list"
  rm -f "$list"
  rmdir "$1" 2>/dev/null || true   # what stays in it (a save the new folder already has) keeps it
}

# True when one of the paths after the first is the first or inside it, whatever the letters' case: the Mac's volume
# ignores it (on one that does not, a folder is then kept that could have gone).
lower() { printf '%s' "$1" | tr '[:upper:]' '[:lower:]'; }
inside() {
  local dir p
  dir="$(lower "${1%/}")"
  shift
  for p in "$@"; do
    [ -n "$p" ] || continue
    case "$(lower "${p%/}")/" in "$dir"/*) return 0 ;; esac
  done
  return 1
}

for name in UDATA TDATA; do
  src="$PORT_DATA/$name"; dst="$PORT_SAVES/xboxrecomp/$name"
  [ -d "$src" ] && [ ! -L "$src" ] || continue
  mkdir -p "$dst" || { echo "LOG Could not make $dst; the saves stay in $src."; failed=1; continue; }
  merge_saves "$src" "$dst"
done
root="${PLAYER_ROOT:-}"
[ -n "$root" ] || { echo "LOG The player folder is unknown; the earlier settings were not looked at."; exit "$failed"; }
if [ -d "$root/player" ]; then
  /usr/bin/python3 -IB "$HERE/migrate_settings.py" "$root/player" || failed=1   # it logs why
fi
# the old build folder goes, unless the player chose a target inside it
if [ -d "$root/build" ] && [ ! -L "$root/build" ] && ! inside "$root/build" "$PORT_APP" "$PORT_DATA" "$PORT_SAVES" "${PORT_LOGS:-}"; then
  if rm -rf "$root/build"; then echo "LOG Removed the earlier installer's build folder $root/build."
  else echo "LOG Could not remove all of the earlier installer's build folder $root/build."; failed=1; fi
fi
exit "$failed"
