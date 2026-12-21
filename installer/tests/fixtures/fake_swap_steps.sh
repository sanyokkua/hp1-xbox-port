#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
# Test install script that follows the app swap rule (docs/release-and-installer.md section 2.4): the new app is built
# in $PORT_WORK and swapped into $PORT_APP as the very last action. FAKE_BUILD=<text> goes into the app's "run" file.
# FAKE_FAIL_AT=<step id> fails that step. FAKE_FINISH_SECONDS: Finish takes that long after the swap. It announces $PORT_APP early too (the worst case for a rebuild).
set -u
step() { echo "STEP $1"; if [ "${FAKE_FAIL_AT:-}" = "$1" ]; then echo "ERROR $1 broke"; exit 1; fi; "${@:2}"; echo "DONE $1"; }
mk() { mkdir -p "$1"; echo "CREATED $1"; }
s_copy() { mk "$PORT_DATA"; mk "$PORT_WORK"; echo data > "$PORT_DATA/game.bin"; echo "CREATED $PORT_DATA/game.bin"; }
s_app() {
  echo "CREATED $PORT_APP"
  mk "$PORT_WORK/app.new"; echo "build ${FAKE_BUILD:-1}" > "$PORT_WORK/app.new/run"; echo "CREATED $PORT_WORK/app.new/run"
  mk "$PORT_SAVES"
}
s_finish() {
  trap '' TERM INT          # as the real script: the swap and the settings move are not stopped
  [ -e "$PORT_APP" ] && mv "$PORT_APP" "$PORT_WORK/app.old" && echo "CREATED $PORT_WORK/app.old"
  echo "CREATED $PORT_APP"; mv "$PORT_WORK/app.new" "$PORT_APP" || { echo "ERROR swap failed"; exit 1; }
  rm -rf "$PORT_WORK/app.old"
  sleep "${FAKE_FINISH_SECONDS:-0}"   # the settings move
}
for s in clt disc copy translate compile app finish; do
  case $s in copy|app|finish) step "$s" "s_$s" ;; *) step "$s" : ;; esac
done
exit 0
