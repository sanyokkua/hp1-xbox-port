#!/bin/bash
# Before a push or a release: what git would publish holds no game files, no generated code, nothing large, no secrets and no path
# of this Mac; LICENSE is there.   tools/publish_check.sh
set -euo pipefail
cd "$(dirname "$0")/.."
fail=0
bad() { echo "FAIL: $1"; fail=1; }
[ -f LICENSE ] || bad "no LICENSE"
/usr/bin/python3 -IB tools/kit_check.py || bad "the shared code is not the porting kit's (tools/kit_check.py: see above)"
n=0
# NUL-separated, so names with non-ASCII characters are not quoted (a quoted name would miss every pattern);
# extensions match whatever their case.
shopt -s nocasematch
list=$(mktemp); trap 'rm -f "$list"' EXIT
# Each game's own disc layout (tools/game_patterns.py, from games/<id>/game.json; it fails closed): its "copy" entries
# (the disc's top files and folders, refused at the top of the repo, where a copied disc would land) and its
# "data_files" patterns (refused anywhere).
pats=$(mktemp); trap 'rm -f "$list" "$pats"' EXIT
if ! /usr/bin/python3 -IB tools/game_patterns.py . > "$pats"; then
  echo "publish_check: FAILED (games/<id>/game.json: see above)"; exit 1
fi
GAME_PATTERNS=()
while IFS=' ' read -r kind p; do
  case "$kind" in
    top) GAME_PATTERNS+=("$p" "$p/*") ;;
    data) GAME_PATTERNS+=("$p") ;;
    *) echo "publish_check: FAILED (tools/game_patterns.py printed: $kind $p)"; exit 1 ;;
  esac
done < "$pats"
# Each file's name, then its bytes: the staged blob of a tracked file (what a commit would hold, whatever the working
# copy says), the working copy of an untracked one (what `git add` would take). A read error fails the check.
check_name() {
  local f="$1" p
  n=$((n + 1))
  case "$f" in
    engine/xboxrecomp/tools/conformance/test.xbe) ;;   # xboxrecomp's 4 KB synthetic test image (its mkxbe.py), no game code
    upstream/*|engine/gen/*|gen/*|*/gen/*|ppc/*|ppc-*/*|mirror/*|game/*|game-*/*|build/*|logs/*|private/*|.venv/*) bad "not ours to publish: $f" ;;
    *.iso|*.xiso|*.xbe|*.xex|*.xexp|*.elf|*.pdb|*.bin|*.xmv|*.bundle|*.dmg) bad "a game or binary file: $f" ;;
    *.bfs|*.fsb|*.xwb|*.bed|*.thp|*.big|*.wmv) bad "a game data file: $f" ;;
    *recomp_[0-9][0-9][0-9][0-9].c|*recomp_dispatch.c|*recomp_stubs*.c|*ppc_recomp*.cpp|*ppc_recomp_shared.h|*ppc_func_mapping.cpp) bad "generated code: $f" ;;
  esac
  for p in ${GAME_PATTERNS[@]+"${GAME_PATTERNS[@]}"}; do
    # shellcheck disable=SC2053  # a glob from the game's config
    [[ "$f" == $p ]] && { bad "a file of a game's disc (games/*/game.json): $f"; break; }
  done
  return 0
}
check_bytes() {   # <name> <file holding its bytes> <size>
  local rc
  [ "$3" -le 2000000 ] || bad "larger than 2 MB: $1 ($3 bytes)"
  rc=0; grep -qIF "$HOME" "$2" || rc=$?
  [ $rc -eq 0 ] && bad "this Mac's home path in $1"
  [ $rc -gt 1 ] && bad "could not read $1"
  rc=0; grep -qIE "(ghp_|github_pat_|sk-ant-|AKIA)[A-Za-z0-9_]{16,}|BEGIN (RSA|OPENSSH) PRIVATE KEY" "$2" || rc=$?
  [ $rc -eq 0 ] && bad "a secret in $1"
  [ $rc -gt 1 ] && bad "could not read $1"
  return 0
}
blob=$(mktemp); trap 'rm -f "$list" "$pats" "$blob"' EXIT
git ls-files -z --stage > "$list" || { echo "publish_check: FAILED (git ls-files)"; exit 1; }
while IFS= read -r -d '' line; do
  [ -n "$line" ] || continue
  meta=${line%%$'\t'*}; f=${line#*$'\t'}
  read -r mode sha _ <<< "$meta"
  check_name "$f"
  [ "$mode" = 160000 ] && continue                       # a submodule: its own repo
  size=$(git cat-file -s "$sha") && git cat-file blob "$sha" > "$blob" ||
    { bad "could not read the staged $f"; continue; }
  check_bytes "$f" "$blob" "$size"
done < "$list"
git ls-files -z --others --exclude-standard > "$list" || { echo "publish_check: FAILED (git ls-files)"; exit 1; }
while IFS= read -r -d '' f; do
  [ -n "$f" ] || continue
  check_name "$f"
  [ -L "$f" ] && continue
  [ -f "$f" ] || continue
  size=$(stat -f %z "$f") || { bad "could not read $f"; continue; }
  check_bytes "$f" "$f" "$size"
done < "$list"
[ "$n" -gt 0 ] || bad "no files listed"
[ $fail -eq 0 ] && echo "publish_check: PASS ($n files)" || { echo "publish_check: FAILED"; exit 1; }
