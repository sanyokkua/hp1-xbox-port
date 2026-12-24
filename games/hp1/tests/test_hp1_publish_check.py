# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""tools/publish_check.sh refuses HP1's real disc layout (games/hp1/game.json).

Run: /usr/bin/python3 -IB -m unittest discover -s games/hp1/tests -p 'test_*.py'
"""
import os
import shutil
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tests"))
import test_publish_check as shared  # noqa: E402


class Hp1PublishCheck(shared.PublishCase):
    def test_hp1s_disc_layout_is_still_caught(self):
        shutil.copytree(os.path.join(shared.REPO, "games", "hp1"), os.path.join(self.root, "games", "hp1"),
                        ignore=shutil.ignore_patterns("*.c", "*.cpp", "*.h", "tests"))
        rels = ("cut/intro.bik", "movies/m.xmv", "resource/r.dat", "disk.txt", "x/level.hog")
        for rel in rels:
            self.write(rel)
        code, fails = self.check()
        self.assertEqual(code, 1)
        for rel in rels:
            self.assertTrue(any(l.endswith(rel) for l in fails), (rel, fails))


if __name__ == "__main__":
    unittest.main()
