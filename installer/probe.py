#!/usr/bin/python3 -IB
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""The port's probe: `probe <path>` reads a disc image or a folder of game files and prints one JSON object
(porting kit docs/release-and-installer.md section 2.3). Read-only: it writes nothing anywhere.
Python 3.9 standard library only; run it as `/usr/bin/python3 -IB`.

Sources: an Xbox disc image (.iso, .xiso, .bin with 2048 or 2352 byte sectors, .cue) or a folder of the game's files.
default.xbe is checked with mac/xbe_check.py (section digests, because disc dumps differ in a few media-patched bytes).

Where it finds its helpers (xdvdfs.py, xbe_check.py): in the folder `mac/` next to this file's folder.
  repo:        installer/probe.py   with  mac/xdvdfs.py, mac/xbe_check.py
  kit in DMG:  kit/bin/probe        with  kit/mac/xdvdfs.py, kit/mac/xbe_check.py
Both are "../mac" from this file, and `-I` does not put the script's folder on sys.path, so it is added here.
"""
import hashlib
import json
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.realpath(__file__)), "..", "mac"))
import xbe_check  # noqa: E402
import xdvdfs  # noqa: E402

MAIN_EXE = "default.xbe"
MAX_XBE = 64 * 1024 * 1024  # the real default.xbe is about 3 MB

NOT_IMAGE = ("This is not a disc image. Drop an Xbox disc image (.iso, .xiso, .bin/.cue) "
             "or a folder with the game's files.")
ARCHIVES = (".zip", ".7z", ".rar")


def result(verdict, **more):
    base = {"verdict": verdict, "game_id": "", "game": "", "platform": "Xbox", "region": "", "edition": "", "kind": "",
            "size_bytes": 0, "hash": None, "message": "", "expected": [], "missing": []}
    base.update(more)
    return base


def incomplete(name, **base):
    missing = base["missing"]
    verb = "is" if len(missing) == 1 else "are"
    return result("incomplete", message=f"This looks like {name}, but {', '.join(missing)} {verb} missing.", **base)


def judge_xbe(data, games, top=None, **base):
    """Identify the executable and check the required files for folder sources."""
    base["hash"] = {"file": MAIN_EXE, "algo": "sha1", "value": hashlib.sha1(data).hexdigest()}
    code, message, game = xbe_check.identify(data, games)
    if game is not None:
        region = re.search(r"\(([^()]*)\)", game["disc"])
        base.update(game_id=game["id"], game=game["title"], region=region[1] if region else "",
                    edition=f"title {int(game['xbe']['title_id'], 16):08X}")
        if top is not None:
            base["expected"] = game["copy"]
            base["missing"] = [name for name in game["copy"] if name.lower() not in top]
    if code == 5:
        return result("wrong_edition", message=message, **base)
    if code == 4:
        titles = ", ".join(game["title"] for game in games)
        return result("wrong_game", message=f"This is an Xbox game, but not one this installer supports ({titles}).",
                      **base)
    if code == 2:
        return result("not_platform", message="default.xbe is not an Xbox program.", **base)
    if base.get("missing"):
        return incomplete(game["title"], **base)
    if not game["ready"]:
        return result("not_ready", message=game["not_ready_message"], **base)
    return result("ok", **base)


def probe_image(path, games):
    kind = "image"
    size = os.path.getsize(path)
    try:
        with xdvdfs.open_disc(path) as disc:
            entries = disc.walk()
            files = {e.path.lower(): e for e in entries if not e.is_dir}
            top = {e.path.split("/")[0].lower() for e in entries}
            entry = files.get(MAIN_EXE)
            if entry is None:
                return result("not_platform", kind=kind, size_bytes=size, message="This is an Xbox disc, but it has no "
                              "default.xbe.")
            if entry.size > MAX_XBE:
                return result("not_platform", kind=kind, size_bytes=size,
                              message="default.xbe is too large to be an Xbox program.")
            data = disc.read_file(MAIN_EXE)
    except xdvdfs.DiscError as e:
        if e.not_xdvdfs:
            return result("not_platform", kind=kind, size_bytes=size, message=NOT_IMAGE)
        return result("unreadable", kind=kind, size_bytes=size, message="%s. Check that the whole image was copied." % str(e).rstrip("."))
    return judge_xbe(data, games, top=top, kind=kind, size_bytes=size)


def probe_folder(path, games):
    kind = "folder"
    size = 0
    for root, dirs, files in os.walk(path):
        for n in dirs + files:
            if os.path.islink(os.path.join(root, n)):
                return result("unreadable", kind=kind, message="The folder holds a symbolic link (%s). "
                              "Copy the real files into the folder and try again." % n)
        for n in files:
            size += os.path.getsize(os.path.join(root, n))
    top = {n.lower(): n for n in os.listdir(path)}
    base = dict(kind=kind, size_bytes=size)
    if MAIN_EXE not in top:
        for game in games:
            if any(name.lower() in top for name in game["copy"]):
                return incomplete(game["title"], expected=game["copy"], missing=[MAIN_EXE], **base)
        return result("not_platform", message="This folder does not hold a supported Xbox game's files.", **base)
    xbe = os.path.join(path, top[MAIN_EXE])
    if not os.path.isfile(xbe) or os.path.getsize(xbe) > MAX_XBE:
        return result("not_platform", message="default.xbe is not a usable Xbox program.", **base)
    with open(xbe, "rb") as f:
        data = f.read()
    return judge_xbe(data, games, top=top, **base)


def probe(path):
    try:
        if os.path.isdir(path):
            return probe_folder(path, xbe_check.load_games())
        if not os.path.exists(path):
            return result("unreadable", message="This could not be found. Check the path and try again.")
        if path.lower().endswith(ARCHIVES):
            return result("not_platform", kind="image", message=NOT_IMAGE)
        return probe_image(path, xbe_check.load_games())
    except Exception:
        return result("unreadable", message="This could not be read. Check that you may open it and that it is not damaged.")


def main(argv):
    if len(argv) != 2:
        print(json.dumps(result("unreadable", message="No path was given.")))
        return 0
    print(json.dumps(probe(argv[1])))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
