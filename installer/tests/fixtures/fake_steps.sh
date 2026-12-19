#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
# Test install script: creates small files, no game data. FAKE_FAIL_AT=<step id> fails that step.
# FAKE_IGNORE_TERM=1 ignores SIGTERM (to test the SIGKILL fallback).
set -u
[ -n "${FAKE_IGNORE_TERM:-}" ] && trap '' TERM
step() { # id, body function
  echo "STEP $1"; echo "PROGRESS 50 half of $1"
  if [ "${FAKE_FAIL_AT:-}" = "$1" ]; then echo "ERROR $1 broke, run xcode-select --install"; exit 1; fi
  "${@:2}"; echo "DONE $1"; sleep 0.3
}
mk() { mkdir -p "$1"; echo "CREATED $1"; }
s_clt() { :; }
s_disc() { :; }
s_copy() { mk "$PORT_DATA"; mk "$PORT_WORK"; echo data > "$PORT_DATA/game.bin"; echo "CREATED $PORT_DATA/game.bin"; }
s_translate() { echo code > "$PORT_WORK/game.c"; echo "CREATED $PORT_WORK/game.c"; echo "LOG translated 1 file"; }
s_compile() { echo obj > "$PORT_WORK/game.o"; echo "CREATED $PORT_WORK/game.o"; }
s_app() { mk "$PORT_APP"; echo exe > "$PORT_APP/run"; echo "CREATED $PORT_APP/run"; mk "$PORT_SAVES"; }
s_finish() { :; }
echo "stderr line" >&2
echo "mode=${PORT_MODE:-} source=${PORT_SOURCE:-} game=${PORT_GAME:-}" >&2
for s in clt disc copy translate compile app finish; do step "$s" "s_$s"; done
exit 0
