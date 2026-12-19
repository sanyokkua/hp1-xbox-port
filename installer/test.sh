#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
# Runs the unit tests with the Command Line Tools. They ship Swift Testing but not the folder of its macro plugin on
# the default search path, so it is passed here. With full Xcode a plain "swift test" works.
set -euo pipefail
cd "$(dirname "$0")"
PLUGINS="$(xcode-select -p)/usr/lib/swift/host/plugins/testing"
if [ -d "$PLUGINS" ]; then
  exec swift test -Xswiftc -plugin-path -Xswiftc "$PLUGINS" "$@"
fi
exec swift test "$@"
