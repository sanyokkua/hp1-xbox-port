# SPDX-License-Identifier: MIT
# Sourced by engine/tools/regen.sh, tools/build_release.sh, tools/relift.sh and tools/make_dmg.sh: one lift, build or
# kit of a gen folder at a time, so a build never compiles a lift being written and a stamp never names another lift's
# inputs.
#   lift_lock <gen dir>
# takes <gen dir>/.lift.flock for the rest of the script, waiting while another one has it; a script may take several.
# It is the system's lock on an open file (flock), not the file itself, which stays: it ends with the script and the
# commands it started, however they end, so there is no dead lock to take over. LIFT_LOCK_HELD=<gen dir>[:...]
# (exported here) tells a script which ones its caller already holds.
lift_lock() {
  local gen="$1" fd
  case ":${LIFT_LOCK_HELD:-}:" in *":$gen:"*) return 0 ;; esac
  mkdir -p "$gen"
  export LIFT_LOCKS=$(( ${LIFT_LOCKS:-0} + 1 ))     # a child's own lock must not take the descriptor of ours
  fd=$(( 99 + LIFT_LOCKS ))              # this shell keeps it open; python only locks it (bash has no flock)
  eval "exec $fd>\"\$gen/.lift.flock\""
  /usr/bin/python3 -IB -c '
import fcntl, sys
fd = int(sys.argv[1])
try:
    fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
except BlockingIOError:
    print("lift_lock: waiting for another lift or build of " + sys.argv[2], file=sys.stderr, flush=True)
    fcntl.flock(fd, fcntl.LOCK_EX)
' "$fd" "$gen"
  export LIFT_LOCK_HELD="${LIFT_LOCK_HELD:+$LIFT_LOCK_HELD:}$gen"
}
