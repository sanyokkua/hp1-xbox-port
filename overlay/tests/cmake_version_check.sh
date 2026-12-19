#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
# overlay.cmake: OVERLAY_PORT_VERSION keeps a preset value, else reads the project root's VERSION (also when the engine
# is in a subfolder), else is "dev". Needs cmake.
set -eu
HERE=$(cd "$(dirname "$0")/.." && pwd)
command -v cmake >/dev/null 2>&1 || { echo "skipped: no cmake"; exit 0; }
T=$(mktemp -d "${TMPDIR:-/tmp}/overlay_cmake.XXXXXX"); trap 'rm -rf "$T"' EXIT
fail=0
# run <name> <preset or empty> <version file text or empty> -> prints the OVERLAY_PORT_VERSION the project got
run() {
  d="$T/$1"; mkdir -p "$d/engine"
  [ -z "$3" ] || printf '%s\n' "$3" > "$d/VERSION"
  pre=""; [ -z "$2" ] || pre="set(OVERLAY_PORT_VERSION \"$2\")"
  cat > "$d/CMakeLists.txt" <<CM
cmake_minimum_required(VERSION 3.20)
project(t NONE)
add_subdirectory(engine)
CM
  cat > "$d/engine/CMakeLists.txt" <<CM
$pre
include($HERE/overlay.cmake)
message(STATUS "RESULT=\${OVERLAY_PORT_VERSION}")
CM
  cmake -S "$d" -B "$d/b" 2>&1 | sed -n 's/.*RESULT=//p'
}
check() { [ "$2" = "$3" ] || { echo "FAIL $1: got '$2', want '$3'"; fail=1; }; }
check "root VERSION from a subfolder" "$(run a "" "1.2.3")" "1.2.3"
check "preset kept" "$(run b "9.9.9" "1.2.3")" "9.9.9"
check "no VERSION file" "$(run c "" "")" "dev"
[ "$fail" = 0 ] && echo "cmake_version_check: ok"
exit "$fail"
