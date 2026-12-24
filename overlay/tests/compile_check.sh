#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
#
# Compiles every source of the overlay with -Wall -Wextra -Werror, links each backend with each SDL adapter, and builds
# and runs the headless tests. Needs clang++. SDL2, SDL3 and the Vulkan headers are optional: a backend whose headers
# are missing is skipped with a "skipped: no X" line. Where they are (defaults under $BREW_PREFIX, /opt/homebrew):
#   SDL3_INCLUDE (folder with SDL3/SDL.h)   SDL3_LIB (folder with libSDL3)
#   SDL2_INCLUDE (folder with SDL.h)        SDL2_LIB
#   VULKAN_INCLUDE (folder with vulkan/vulkan.h)
# Usage: tests/compile_check.sh [build dir]        (default: a new folder in $TMPDIR)
set -eu

HERE=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${1:-$(mktemp -d "${TMPDIR:-/tmp}/overlay_check.XXXXXX")}
BREW=${BREW_PREFIX:-/opt/homebrew}
SDL3_INCLUDE=${SDL3_INCLUDE:-$BREW/include}; SDL3_LIB=${SDL3_LIB:-$BREW/lib}
SDL2_INCLUDE=${SDL2_INCLUDE:-$BREW/include/SDL2}; SDL2_LIB=${SDL2_LIB:-$BREW/lib}
VULKAN_INCLUDE=${VULKAN_INCLUDE:-$BREW/include}
HAVE_SDL3=0; HAVE_SDL2=0; HAVE_VULKAN=0
[ -f "$SDL3_INCLUDE/SDL3/SDL.h" ] && HAVE_SDL3=1
[ -f "$SDL2_INCLUDE/SDL.h" ] && HAVE_SDL2=1
[ -f "$VULKAN_INCLUDE/vulkan/vulkan.h" ] && HAVE_VULKAN=1
# A port may trim what it does not ship (the Vulkan backend, the SDL3 adapter): a missing source is skipped as well.
[ -f "$HERE/sdl/overlay_sdl3.cpp" ] || { HAVE_SDL3=0; }
[ -f "$HERE/vulkan/overlay_vulkan.cpp" ] || { HAVE_VULKAN=0; }
IMGUI=$HERE/third_party/imgui
GEN=$BUILD/generated
mkdir -p "$BUILD" "$GEN"

WARN="-std=c++17 -Wall -Wextra -Werror"
OURS="-I$HERE -I$IMGUI -I$IMGUI/backends -I$GEN"
step() { printf '%s\n' "== $*"; }

step "font: overlay_font.inc from Roboto-Medium.ttf"
od -An -v -tx1 "$HERE/fonts/Roboto-Medium.ttf" | sed 's/ \([0-9a-f][0-9a-f]\)/0x\1,/g' > "$GEN/overlay_font.inc"

# ---- our sources, one by one, with warnings as errors ----
cc() {   # cc <name> <flags...> -- <source>
  name=$1; shift
  step "compile $name"
  clang++ $WARN "$@"
}
for src in core/overlay_core.cpp core/overlay_draw.cpp core/resolution_scale.cpp input/input_map.cpp input/consoles.cpp example_options.cpp; do
  cc "$src" $OURS -DOVERLAY_PREFIX='"CHECK"' -c "$HERE/$src" -o "$BUILD/$(basename "$src").o"
done
cc core/draw_imgui.cpp $OURS -c "$HERE/core/draw_imgui.cpp" -o "$BUILD/draw_imgui.o"
if [ $HAVE_SDL3 = 1 ]; then
  cc sdl/overlay_sdl3.cpp $OURS -I$SDL3_INCLUDE -c "$HERE/sdl/overlay_sdl3.cpp" -o "$BUILD/overlay_sdl3.o"
else step "skipped: no SDL3 (sdl/overlay_sdl3.cpp; set SDL3_INCLUDE)"; fi
if [ $HAVE_SDL2 = 1 ]; then
  cc sdl/overlay_sdl2.cpp $OURS -I$SDL2_INCLUDE -c "$HERE/sdl/overlay_sdl2.cpp" -o "$BUILD/overlay_sdl2.o"
else step "skipped: no SDL2 (sdl/overlay_sdl2.cpp; set SDL2_INCLUDE)"; fi
if [ $HAVE_VULKAN = 1 ]; then
  cc vulkan/overlay_vulkan.cpp $OURS -I$VULKAN_INCLUDE -DIMGUI_IMPL_VULKAN_NO_PROTOTYPES -c "$HERE/vulkan/overlay_vulkan.cpp" -o "$BUILD/overlay_vulkan.o"
else step "skipped: no Vulkan headers (vulkan/overlay_vulkan.cpp; set VULKAN_INCLUDE)"; fi
step "compile metal/overlay_metal.mm"
clang++ $WARN -fobjc-arc -x objective-c++ $OURS -c "$HERE/metal/overlay_metal.mm" -o "$BUILD/overlay_metal.o"
step "compile tests/link_stub.cpp"
clang++ $WARN $OURS -c "$HERE/tests/link_stub.cpp" -o "$BUILD/link_stub.o"

# ---- Dear ImGui and its backends (vendored: no -Werror) ----
for f in imgui imgui_draw imgui_tables imgui_widgets; do
  step "compile third_party/imgui/$f.cpp"
  clang++ -std=c++17 -c "$IMGUI/$f.cpp" -o "$BUILD/$f.o"
done
if [ $HAVE_VULKAN = 1 ]; then
  step "compile imgui_impl_vulkan.cpp"
  clang++ -std=c++17 -I$IMGUI -I$VULKAN_INCLUDE -DIMGUI_IMPL_VULKAN_NO_PROTOTYPES -c "$IMGUI/backends/imgui_impl_vulkan.cpp" -o "$BUILD/imgui_impl_vulkan.o"
else step "skipped: no Vulkan headers (imgui_impl_vulkan.cpp)"; fi
step "compile imgui_impl_metal.mm"
clang++ -std=c++17 -Wno-deprecated-declarations -fobjc-arc -x objective-c++ -I$IMGUI -c "$IMGUI/backends/imgui_impl_metal.mm" -o "$BUILD/imgui_impl_metal.o"

# ---- every backend with every SDL adapter must link ----
CORE="$BUILD/overlay_core.cpp.o $BUILD/overlay_draw.cpp.o $BUILD/resolution_scale.cpp.o $BUILD/input_map.cpp.o $BUILD/consoles.cpp.o $BUILD/example_options.cpp.o $BUILD/draw_imgui.o"
IMGUI_OBJS="$BUILD/imgui.o $BUILD/imgui_draw.o $BUILD/imgui_tables.o $BUILD/imgui_widgets.o"
for backend in metal vulkan; do
  for sdl in 3 2; do
    eval "have_sdl=\$HAVE_SDL$sdl"
    if [ "$have_sdl" != 1 ]; then step "skipped: no SDL$sdl (link $backend + SDL$sdl)"; continue; fi
    if [ "$backend" = vulkan ] && [ $HAVE_VULKAN != 1 ]; then step "skipped: no Vulkan headers (link vulkan + SDL$sdl)"; continue; fi
    step "link $backend + SDL$sdl"
    eval "sdl_lib=\$SDL${sdl}_LIB"
    if [ "$backend" = metal ]; then
      BACKEND="$BUILD/overlay_metal.o $BUILD/imgui_impl_metal.o -framework Metal -framework QuartzCore -framework Foundation"
    else
      BACKEND="$BUILD/overlay_vulkan.o $BUILD/imgui_impl_vulkan.o"
    fi
    clang++ $CORE $IMGUI_OBJS $BACKEND "$BUILD/overlay_sdl$sdl.o" "$BUILD/link_stub.o" \
      -L$sdl_lib -lSDL$sdl -o "$BUILD/link_${backend}_sdl$sdl"
  done
done

# ---- the Metal screenshot handler must own its path (the caller's string is gone when the GPU is done) ----
step "metal shot captures the path by value"
if sed -n '/addCompletedHandler/,/^  }];/p' "$HERE/metal/overlay_metal.mm" | grep -qE '\bpath\b'; then
  echo "overlay_metal.mm: the completion handler uses the caller's path; copy it first" >&2; exit 1
fi

# ---- OVERLAY_PORT_VERSION in overlay.cmake ----
"$HERE/tests/cmake_version_check.sh"

# ---- the headless tests ----
TESTFLAGS="$WARN -I$HERE -DOVERLAY_PREFIX=\"TEST\""
step "build tests"
clang++ $TESTFLAGS "$HERE/tests/input_map_test.cpp" "$HERE/input/input_map.cpp" "$HERE/input/consoles.cpp" -o "$BUILD/input_map_test"
clang++ $TESTFLAGS "$HERE/tests/overlay_core_test.cpp" "$HERE/core/overlay_core.cpp" "$HERE/core/overlay_draw.cpp" \
  "$HERE/input/input_map.cpp" "$HERE/input/consoles.cpp" -o "$BUILD/overlay_core_test"
clang++ $TESTFLAGS "$HERE/tests/example_table_test.cpp" "$HERE/example_options.cpp" "$HERE/core/overlay_core.cpp" \
  "$HERE/core/overlay_draw.cpp" "$HERE/core/resolution_scale.cpp" "$HERE/input/input_map.cpp" "$HERE/input/consoles.cpp" \
  -o "$BUILD/example_table_test"
clang++ $TESTFLAGS "$HERE/tests/resolution_scale_test.cpp" "$HERE/core/resolution_scale.cpp" -o "$BUILD/resolution_scale_test"
if [ $HAVE_SDL2 = 1 ]; then      # keys are scancodes: needs the SDL2 adapter itself
  clang++ $TESTFLAGS -I$SDL2_INCLUDE "$HERE/tests/sdl2_key_test.cpp" "$HERE/sdl/overlay_sdl2.cpp" "$HERE/core/overlay_core.cpp" \
    "$HERE/core/overlay_draw.cpp" "$HERE/input/input_map.cpp" "$HERE/input/consoles.cpp" -L$SDL2_LIB -lSDL2 -o "$BUILD/sdl2_key_test"
  KEY_TEST=sdl2_key_test
else step "skipped: no SDL2 (tests/sdl2_key_test.cpp)"; KEY_TEST=; fi
for t in input_map_test overlay_core_test example_table_test resolution_scale_test $KEY_TEST; do
  step "run $t"
  "$BUILD/$t"
done
step "all checks passed (build dir: $BUILD)"
