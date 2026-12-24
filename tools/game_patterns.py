#!/usr/bin/python3 -IB
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Each game's disc layout, from games/<id>/game.json: "copy" (the disc's top files and folders) and "data_files"
(name patterns of its data files, e.g. "*.hog"). tools/publish_check.sh and tests/dmg_scan.py refuse them; the shared
scripts hold no game's names.

    /usr/bin/python3 -IB tools/game_patterns.py [repo]   ->  "top <name>" lines, then "data <pattern>" lines

Fails closed (exit 1, the reason on stderr): no readable games/ folder or games/<id>/ folder, no game, a games/<id>/ with a build target
(game.cmake) but no game.json, a game.json that cannot be read or parsed, or one without both keys as lists of
non-empty strings. Python 3.9 standard library only.
"""
import json
import os
import sys


class PatternError(Exception):
    pass


def _strings(info, key, rel):
    value = info.get(key) if isinstance(info, dict) else None
    if not isinstance(value, list) or not all(isinstance(v, str) and v for v in value):
        raise PatternError("%s: \"%s\" must be a list of names" % (rel, key))
    return value


def load(repo):
    """(sorted top entries, sorted data patterns) over every game; PatternError on any problem."""
    games = os.path.join(repo, "games")
    try:
        ids = sorted(os.listdir(games))
    except OSError as e:
        raise PatternError("games: cannot be read (%s)" % e.strerror)
    top, data, found = set(), set(), 0
    for gid in ids:
        folder = os.path.join(games, gid)
        if not os.path.isdir(folder) and not os.path.islink(folder) and os.path.exists(folder):
            continue                                    # a file next to the game folders
        try:
            names = os.listdir(folder)                  # a folder that cannot be listed may hide a game.json
            if not os.access(folder, os.X_OK):
                raise PermissionError(13, "cannot be entered")
        except OSError as e:
            raise PatternError("games/%s: cannot be read (%s)" % (gid, e.strerror))
        rel = "games/%s/game.json" % gid
        path = os.path.join(folder, "game.json")
        if "game.json" not in names:
            if "game.cmake" in names:
                raise PatternError("%s: missing (games/%s has a build target)" % (rel, gid))
            continue
        try:
            with open(path, encoding="utf-8") as f:
                info = json.load(f)
        except (OSError, ValueError) as e:
            raise PatternError("%s: cannot be read (%s)" % (rel, e))
        top.update(_strings(info, "copy", rel))
        data.update(_strings(info, "data_files", rel))
        found += 1
    if not found:
        raise PatternError("games: no game (no games/<id>/game.json)")
    return sorted(top), sorted(data)


def main(argv):
    repo = argv[1] if len(argv) > 1 else os.path.join(os.path.dirname(os.path.realpath(__file__)), "..")
    try:
        top, data = load(repo)
    except PatternError as e:
        print("game_patterns: %s" % e, file=sys.stderr)
        return 1
    for line in ["top " + t for t in top] + ["data " + d for d in data]:
        print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
