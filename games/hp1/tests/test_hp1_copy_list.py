# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""HP1's real copy list (games/hp1/game.json), run through the shared tests of tests/test_copy_disc.py.

Run: /usr/bin/python3 -IB -m unittest discover -s games/hp1/tests -p 'test_*.py'
"""
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tests"))
import test_copy_disc as shared  # noqa: E402


class Hp1CopyList(shared.GameListTests):
    GAME = "hp1"
    DISC = {
        "default.xbe": b"XBEH" + b"\x01" * 100,
        "disk.txt": b"1",
        "cut": {"hpm04a.hog": b"C" * 3000},
        "movies": {"splashwb.xmv": b"m"},
        "resource": {"x.hog": b"x", "sub": {"y.hog": b"y"}},
        "update.xbe": b"XBEH-update",
        "dashupdate.xbe": b"XBEH-dash",
        "$SystemUpdate": {"u.bin": b"u"},
        "loose.dat": b"not in hp1's list",
    }
    COPIED = ["cut/hpm04a.hog", "default.xbe", "disk.txt", "movies/splashwb.xmv", "resource/sub/y.hog",
              "resource/x.hog"]
    FOLDER = (("default.xbe", b"X"), ("DISK.TXT", b"1"), ("Cut/a.hog", b"c"), ("movies/m.xmv", b"m"),
              ("resource/r.hog", b"r"), ("update.xbe", b"U"))
    FOLDER_COPIED = ["Cut/a.hog", "DISK.TXT", "default.xbe", "movies/m.xmv", "resource/r.hog"]
    REQUIRED = "disk.txt"

    def tool(self):
        return shared.COPY


if __name__ == "__main__":
    unittest.main()
