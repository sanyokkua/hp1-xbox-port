#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# HP1's step before the app swap (installer/install_steps.sh mark_migration; it ships as
# kit/games/hp1/installer/before_swap.sh):   bash before_swap.sh <marked version>     PLAYER_ROOT set
# Copies player/settings.ini to player/settings.ini.v01 (migrate_settings.py --snapshot), unless an earlier run's copy
# is there: the new app may write settings.ini on quit before a failed settings move is retried, and the retry reads
# the copy. Exit 1 (with a LOG line) when the copy cannot be made: the install stops before the swap.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
root="${PLAYER_ROOT:-}"
[ -n "$root" ] && [ -d "$root/player" ] || exit 0
exec /usr/bin/python3 -IB "$HERE/migrate_settings.py" --snapshot "$root/player"
