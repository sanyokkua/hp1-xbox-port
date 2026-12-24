# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests of tests/shared_neutral.sh: no game is named in a tracked shared file (code or script outside games/<id>/).
Runs the script on a temporary git repo shaped like this one.
Run: /usr/bin/python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import os
import shutil
import subprocess
import tempfile
import unittest

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
SCRIPT = os.path.join(REPO, "tests", "shared_neutral.sh")
TARGETS = ("engine/CMakeLists.txt", "engine/tools/a.sh", "engine/xboxrecomp/templates/a.h", "overlay/metal/a.mm",
           "overlay/sdl/a.cpp", "overlay/tests/a.cpp", "installer/probe.py", "overlay/overlay.cmake", "installer/build_installer.sh", "engine/src/common/a.c", "engine/src/apple/a.m", "engine/src/xdk/a.c", "engine/xboxrecomp/src/a.c",
           "engine/xboxrecomp/tools/a.py", "engine/tests/t.c", "overlay/core/a.cpp", "overlay/input/a.cpp", "installer/install_steps.sh",
           "installer/Sources/A.swift", "mac/a.py", "tools/a.sh", "games/common/a.inc")


class SharedNeutral(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        for rel in TARGETS:
            self.write(rel, "/* nothing */\n")
        self.write("games/hp1/hooks.c", '/* "Harry Potter" 0x45410037 HP1_SCALE hp1 */\n')    # the game's own folder
        self.write("tests/test_x.py", 'GAME = "hp1"\n')                                     # its tests' fixtures
        self.write("docs/x.md", "hp1\n")

    def write(self, rel, text):
        path = os.path.join(self.root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)

    def check(self):
        subprocess.run(["git", "init", "-q", self.root], check=True)
        subprocess.run(["git", "-C", self.root, "add", "-A"], check=True)
        r = subprocess.run(["/bin/sh", SCRIPT, self.root], capture_output=True, text=True)
        return r.returncode, r.stdout + r.stderr

    def test_a_clean_tree_passes(self):
        self.write("engine/src/common/b.c", "/* from hpcos-xbox-port (PORTING-flatout.md): games/<id>/ */\n")
        self.assertEqual(self.check(), (0, "shared_neutral: ok\n"))

    def test_each_kind_of_game_name_is_found(self):
        for rel, line in (("engine/src/common/b.c", "x = 0x4541004C;"), ("mac/b.py", "t = 'Prisoner of Azkaban'"),
                          ("tools/b.sh", 'echo "Goblet of Fire"'), ("tools/b.sh", "export HP1_SCALE=4"),
                          ("installer/Sources/B.swift", "let k = hp1_scale"), ("overlay/core/b.cpp", "// hpgof only"),
                          ("engine/xboxrecomp/tools/b.py", "# e.g. nfsu2"), ("engine/src/xdk/b.c", "x = 0x45410077;"),
                          ("tests/dmg_x.py", "NAMES = ['nfsu']"),
                          ("overlay/overlay.cmake", "set(X hpcos)"), ("installer/build_installer.sh", "echo hp1")):
            self.write(rel, line + "\n")
            code, out = self.check()
            self.assertEqual(code, 1, (rel, line, out))
            self.assertIn(rel, out)
            if rel in TARGETS:
                self.write(rel, "/* nothing */\n")
            else:
                os.remove(os.path.join(self.root, rel))

    def test_a_missing_scan_target_fails(self):
        shutil.rmtree(os.path.join(self.root, "overlay", "input"))
        code, out = self.check()
        self.assertEqual(code, 1)
        self.assertIn("overlay/input", out)


if __name__ == "__main__":
    unittest.main()
