#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# tests/post/run.sh [plain dump .bmp]: build and run the offline harness (macOS, Metal); without a picture on its test card.
# The old post shaders (the removed implementation, commit ab5cb17) are written from git history to a scratch
# file and compared with the new ones on the same input; without that commit in the history the comparison is skipped.
set -euo pipefail
D="$(cd "$(dirname "$0")" && pwd)"; T="$(mktemp -d)"
OLD="$T/old_post.inc"
git -C "$D" show ab5cb17:engine/xboxrecomp/src/nv2a_metal/nv2a_metal_post.inc > "$OLD" 2>/dev/null || rm -f "$OLD"
clang -fobjc-arc -O1 -Wno-unguarded-availability-new -o "$T/post_harness" "$D/post_harness.m" \
  "$D/../../engine/xboxrecomp/src/nv2a_metal/mtl_util.c" -framework Metal -framework Foundation -framework QuartzCore -framework AppKit -lm
trap 'rm -rf "$T"' EXIT
if [ -f "$OLD" ]; then "$T/post_harness" "${1:--}" "$OLD"; else "$T/post_harness" "${1:--}"; fi
