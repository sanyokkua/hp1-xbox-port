#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
# Test probe: no game data. A file (or disc.txt in a folder) holding GOOD is the supported disc, EU is another edition.
f="$1"; [ -d "$f" ] && f="$f/disc.txt"
[ -r "$f" ] || { echo '{"verdict":"unreadable","message":"Cannot read it."}'; exit 0; }
case "$(head -c 8 "$f")" in
  GOOD*) echo '{"verdict":"ok","game":"Sample Racer","platform":"PlayStation 2","region":"USA (NTSC-U)","edition":"SLUS-20000","kind":"image","size_bytes":9,"hash":{"file":"SLUS_200.00","algo":"sha1","value":"3f1c"}}' ;;
  EU*)   echo '{"verdict":"wrong_edition","game":"Sample Racer","message":"This is the European edition."}' ;;
  *)     echo '{"verdict":"not_platform","message":"Not a PlayStation 2 disc."}' ;;
esac
