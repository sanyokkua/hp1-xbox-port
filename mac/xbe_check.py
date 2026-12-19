#!/usr/bin/python3 -IB
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tell which of the port's games a default.xbe is, from games/*/game.json (xbe.title_id and xbe.sections).

The title ID picks the game; then every section's name, raw size and the SHA-1 digest stored in its header must match
the game's list, and every section's data must match its stored digest. Only .text may differ from its digest: disc
dumps and extract-xiso apply media patches there. The game list is read from `games/` next to this file's folder
(repo: mac/ + games/; kit: kit/mac/ + kit/games/).
Exit 0 = a listed game (with --game: that game), 5 = a listed game but another build or region, or a modified
executable, 4 = another game, 2 = not an XBE.
    python3 -IB mac/xbe_check.py [--game <id>] <default.xbe>     (installer/probe.py imports identify())"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys


def games_dir():
    return Path(__file__).resolve().parents[1] / "games"


def load_games(dir=None):
    """Read game manifests in game ID order."""
    directory = games_dir() if dir is None else Path(dir)
    games = [json.loads(path.read_text(encoding="utf-8")) for path in directory.glob("*/game.json")]
    return sorted(games, key=lambda game: game["id"])


def identify(data, games):
    """Return (exit code, message, game) for the bytes of a default.xbe."""
    not_xbe = (2, "not an XBE", None)
    if data[:4] != b"XBEH":
        return not_xbe
    try:
        return _identify(data, games)
    except struct.error:
        return 2, "not an XBE", None


def _identify(data, games):
    not_xbe = (2, "not an XBE", None)
    try:
        base, = struct.unpack_from("<I", data, 0x104)
        cert, count, table = struct.unpack_from("<III", data, 0x118)
        if cert < base:
            return not_xbe
        title_id, = struct.unpack_from("<I", data, cert - base + 8)
    except struct.error:
        return not_xbe

    game = next((game for game in games if int(game["xbe"]["title_id"], 16) == title_id), None)
    if game is None:
        return 4, f"title {title_id:08X}: unsupported Xbox game", None

    title = game["title"]
    sections = game["xbe"]["sections"]
    if count != len(sections):
        return 5, f"{title} has a different section count. This is another build or region.", game

    table -= base
    if table < 0 or table + count * 56 > len(data):
        return not_xbe

    raw_sections = []
    for index, (name, size, digest) in enumerate(sections):
        offset = table + index * 56
        raw, raw_size, name_addr = struct.unpack_from("<III", data, offset + 12)
        name_start = name_addr - base
        name_end = data.find(b"\0", name_start) if name_start >= 0 else -1
        if name_end < 0:
            return not_xbe
        stored = data[offset + 36:offset + 56]
        if data[name_start:name_end] != name.encode("ascii") or raw_size != size or stored.hex() != digest.lower():
            return 5, f"{title} has a different {name} section. This is another build or region.", game
        raw_sections.append((name, raw, raw_size, stored))

    text_pristine = True
    for name, raw, size, stored in raw_sections:
        same = hashlib.sha1(struct.pack("<I", size) + data[raw:raw + size]).digest() == stored
        if raw + size > len(data) or (not same and name != ".text"):
            return 5, f"{title} has a modified executable. The {name} section data differs.", game
        if name == ".text":
            text_pristine = text_pristine and same
    return 0, f"{title} ({'pristine' if text_pristine else 'media-patched'} .text)", game


def check(data):
    """Return (exit code, message) against the games in games/."""
    code, message, _ = identify(data, load_games())
    return code, message


def main(path, game_id=None):
    try:
        code, message, game = identify(Path(path).read_bytes(), load_games())
    except (OSError, ValueError, KeyError) as error:
        code, message, game = 2, f"could not check the executable ({error})", None
    if code == 0 and game_id is not None and game["id"] != game_id:
        code, message = 4, f"found {game['title']} while checking for {game_id}"
    print(f"xbe_check: {'OK, ' if code == 0 else ''}{message}")
    return code


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", metavar="ID")
    parser.add_argument("path", metavar="default.xbe")
    args = parser.parse_args()
    sys.exit(main(args.path, args.game))
