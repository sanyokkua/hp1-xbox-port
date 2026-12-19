#!/bin/bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
# Test probe of a two-game installer: no game data. The file's first word picks the answer.
f="$1"; [ -d "$f" ] && f="$f/disc.txt"
[ -r "$f" ] || { echo '{"verdict":"unreadable","message":"Cannot read it."}'; exit 0; }
case "$(head -c 8 "$f")" in
  ONE*)   echo '{"verdict":"ok","game_id":"one","game":"Racer One","region":"USA","hash":{"file":"default.xbe","algo":"sha1","value":"aa01"}}' ;;
  TWO*)   echo '{"verdict":"ok","game_id":"two","game":"Racer Two","region":"USA","hash":{"file":"default.xbe","algo":"sha1","value":"aa02"}}' ;;
  WIP*)   echo '{"verdict":"not_ready","game_id":"wip","game":"Racer WIP","message":"Racer WIP is recognised, but its port is not finished yet."}' ;;
  GHOST*) echo '{"verdict":"ok","game_id":"ghost","game":"Ghost"}' ;;
  *)      echo '{"verdict":"wrong_game","message":"This is an Xbox game, but not one this installer supports (Racer One, Racer Two)."}' ;;
esac
