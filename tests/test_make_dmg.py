# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests of tools/make_dmg.sh on a small copy of the repo's layout: the check for uncommitted changes holds for the tree
the kit is packed from, so it is made after the wait for the lift lock.
Run: python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import fcntl
import os
import shutil
import subprocess
import tempfile
import unittest

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")


class Tree(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        for rel in ("tools/make_dmg.sh", "engine/tools/lift_lock.sh"):
            os.makedirs(os.path.dirname(os.path.join(self.root, rel)), exist_ok=True)
            shutil.copy(os.path.join(REPO, rel), os.path.join(self.root, rel))
        # the lift check after the tree check stops the script: nothing is built here
        self.write("engine/tools/lift_stamp.py", "import sys\nsys.exit(1)\n")
        self.write("tools/kit_check.py", "")
        self.write("installer/installer.json", '{"title": "Game X", "version": "1.0"}')
        self.write("games/gx/game.json", '{"id": "gx", "ready": true}')
        self.write("VERSION", "1.0\n")
        self.write("CHANGELOG.md", "x\n")
        self.write(".gitignore", "build/\n")
        for rel in ("mac/a", "overlay/a", "docs/dmg/read-me-first.txt", "LICENSES/a", "LICENSE", "NOTICE",
                    "THIRD_PARTY_NOTICES.md", "README.md"):
            self.write(rel, "x\n")
        subprocess.run(["git", "-C", self.root, "init", "-q"], check=True)
        self.commit()
        self.write("build/deps/lib/libSDL3.0.dylib", "")

    def commit(self):
        for args in (["add", "-A"], ["-c", "user.name=t", "-c", "user.email=t@example.org", "commit", "-qm", "x"]):
            subprocess.run(["git", "-C", self.root] + args, check=True)

    def write(self, rel, text):
        path = os.path.join(self.root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)

    def waited(self, during):
        """Runs make_dmg while the test holds the lift lock; `during` happens while it waits. -> what it printed."""
        lock = os.path.join(self.root, "build", "gen", "gx", ".lift.flock")
        self.write("build/gen/gx/.lift.flock", "")
        env = {k: v for k, v in os.environ.items() if k not in ("LIFT_LOCK_HELD", "LIFT_LOCKS", "XBOXRECOMP_DIR")}
        with open(lock) as held:
            fcntl.flock(held, fcntl.LOCK_EX)
            p = subprocess.Popen(["/bin/bash", os.path.join(self.root, "tools", "make_dmg.sh"), "disc"], env=env,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            self.addCleanup(p.kill)
            said = p.stderr.readline()                       # make_dmg waits for the lock now (or has failed)
            during()
        out, err = p.communicate(timeout=60)
        self.assertIn("waiting for another lift", said)
        self.assertNotEqual(p.returncode, 0)
        return out + err

    def test_a_change_made_while_it_waits_for_the_lock_is_refused(self):
        for rel in ("mac/a", "overlay/a", "docs/dmg/read-me-first.txt", "LICENSES/a", "LICENSE", "NOTICE",
                    "THIRD_PARTY_NOTICES.md", "README.md", "CHANGELOG.md"):
            with self.subTest(rel=rel):
                self.assertIn("uncommitted changes", self.waited(lambda: self.write(rel, "changed\n")))
                subprocess.run(["git", "-C", self.root, "checkout", "-q", "--", "."], check=True)

    def test_shared_code_that_is_not_the_kits_is_refused(self):
        def change():
            self.write("tools/kit_check.py", "import sys\nprint('kit_check: differs: mac/a')\nsys.exit(1)\n")
            self.commit()
        out = self.waited(change)
        self.assertIn("kit_check: differs: mac/a", out)
        self.assertNotIn("is older than its inputs", out)   # it stopped there

    def test_a_version_committed_while_it_waits_is_the_one_read(self):
        def bump():
            self.write("VERSION", "1.1\n")
            self.commit()
        self.assertIn("installer.json says version 1.0, VERSION says 1.1", self.waited(bump))

    def test_a_game_that_becomes_ready_while_it_waits_is_refused(self):
        def add():
            self.write("games/gy/game.json", '{"id": "gy", "ready": true}')
            self.commit()
        self.assertIn("ready games changed", self.waited(add))


if __name__ == "__main__":
    unittest.main()
