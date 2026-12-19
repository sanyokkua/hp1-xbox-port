#!/bin/bash
# Before a push or a release: what git would publish holds no game files, no generated code, nothing large, no secrets and no path
# of this Mac; LICENSE is there.   tools/publish_check.sh
set -euo pipefail
cd "$(dirname "$0")/.."
fail=0
bad() { echo "FAIL: $1"; fail=1; }
[ -f LICENSE ] || bad "no LICENSE"
n=0
# NUL-separated, so names with non-ASCII characters are not quoted (a quoted name would miss every pattern);
# extensions match whatever their case.
shopt -s nocasematch
list=$(mktemp); trap 'rm -f "$list"' EXIT
git ls-files -z --cached --others --exclude-standard > "$list" || { echo "publish_check: FAILED (git ls-files)"; exit 1; }
while IFS= read -r -d '' f; do
  [ -n "$f" ] || continue
  n=$((n + 1))
  case "$f" in
    engine/xboxrecomp/tools/conformance/test.xbe) ;;   # xboxrecomp's 4 KB synthetic test image (its mkxbe.py), no game code
    upstream/*|engine/gen/*|gen/*|*/gen/*|mirror/*|game/*|build/*|logs/*|private/*|.venv/*) bad "not ours to publish: $f" ;;
    *.iso|*.xiso|*.xbe|*.bin|*.xmv|*.bundle|*.dmg) bad "a game or binary file: $f" ;;
    *.bfs|*.fsb|*.xwb|*.bed|*.hog|*.thp) bad "a game data file: $f" ;;
    cut/*|movies/*|resource/*|disk.txt) bad "HP1's disc folders and files are not ours to publish: $f" ;;
    *recomp_[0-9][0-9][0-9][0-9].c|*recomp_dispatch.c|*recomp_stubs*.c) bad "generated code: $f" ;;
  esac
  [ -f "$f" ] || continue
  size=$(stat -f %z "$f")
  [ "$size" -le 2000000 ] || bad "larger than 2 MB: $f ($size bytes)"
  grep -qIF "$HOME" "$f" 2>/dev/null && bad "this Mac's home path in $f"
  grep -qIE "(ghp_|github_pat_|sk-ant-|AKIA)[A-Za-z0-9_]{16,}|BEGIN (RSA|OPENSSH) PRIVATE KEY" "$f" 2>/dev/null && bad "a secret in $f"
done < "$list"
[ "$n" -gt 0 ] || bad "no files listed"
[ $fail -eq 0 ] && echo "publish_check: PASS ($n files)" || { echo "publish_check: FAILED"; exit 1; }
