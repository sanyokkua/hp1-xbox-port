#!/usr/bin/python3 -IB
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
"""The one icon a DMG may hold: the installer's, made from the port's own drawing.   own_icon.py <mounted DMG> [port folder]

Prints its path inside the DMG when <the only app>/Contents/Resources/icon.icns has the same bytes as an icon made again from the port's
installer/icon.svg; else prints nothing and exits 1. The checks for game code refuse every other .icns: a game's icon is the game's."""
import glob
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.realpath(__file__))


def find(top, port=os.path.join(HERE, "..", "..")):
    """The path of the installer's own icon inside the folder `top`, or None."""
    apps, drawing = glob.glob(os.path.join(glob.escape(top), "*.app")), os.path.join(port, "installer", "icon.svg")
    if len(apps) != 1 or not os.path.isfile(drawing):
        return None
    icon = os.path.join(apps[0], "Contents", "Resources", "icon.icns")
    if not os.path.isfile(icon) or os.path.islink(icon) or os.path.islink(apps[0]):
        return None
    with tempfile.TemporaryDirectory() as folder:
        again = os.path.join(folder, "icon.icns")
        if subprocess.run(["/bin/bash", os.path.join(HERE, "make_icon.sh"), drawing, again]).returncode:
            return None
        with open(icon, "rb") as a, open(again, "rb") as b:
            return os.path.relpath(icon, top) if a.read() == b.read() else None


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    found = find(*sys.argv[1:])
    if found:
        print(found)
    sys.exit(0 if found else 1)
