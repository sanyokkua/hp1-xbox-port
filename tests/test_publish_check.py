# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests of tools/publish_check.sh: a game's disc folders, files and data files (games/<id>/game.json "copy" and
"data_files") are refused, from the game's own config; the shared script names none. Runs the script in a temporary
git repo. Run: /usr/bin/python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import json
import os
import shutil
import subprocess
import tempfile
import unittest

from disc_sample import sample

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")


class PublishCase(unittest.TestCase):
    """A temporary git repo with a copy of the check."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        subprocess.run(["git", "init", "-q", self.root], check=True)
        os.makedirs(os.path.join(self.root, "tools"))
        for name in ("publish_check.sh", "game_patterns.py"):
            shutil.copy2(os.path.join(REPO, "tools", name), os.path.join(self.root, "tools"))
        self.write("LICENSE", "MIT")
        self.write("tools/kit_check.py", "")                # the shared code is the kit's (its own tests: the kit's)

    def write(self, rel, text="x"):
        path = os.path.join(self.root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)

    def check(self):
        r = subprocess.run(["/bin/bash", os.path.join(self.root, "tools", "publish_check.sh")], capture_output=True,
                           text=True)
        return r.returncode, [l for l in r.stdout.splitlines() if l.startswith("FAIL")]


class PublishCheck(PublishCase):
    def test_a_clean_tree_passes(self):
        self.write("games/gx/game.json", json.dumps({"copy": ["default.xbe", "art"], "data_files": ["*.pak"]}))
        self.write("games/gx/game.cmake", "")
        self.write("games/gx/art.c")                 # a name like a disc folder, not at the top: ours
        self.assertEqual(self.check(), (0, []))

    def test_a_games_disc_entries_and_data_files_are_refused(self):
        self.write("games/gx/game.json", json.dumps({"copy": ["default.xbe", "notes.txt", "art"], "data_files": ["*.pak"]}))
        for rel in ("art/a.tex", "notes.txt", "docs/level1.PAK"):
            self.write(rel)
        code, fails = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(len(fails), 3, fails)
        for rel in ("art/a.tex", "notes.txt", "docs/level1.PAK"):
            self.assertTrue(any(l.endswith(": " + rel) for l in fails), (rel, fails))

    def test_each_of_the_repos_games_disc_layouts_is_caught(self):
        ids = [g for g in os.listdir(os.path.join(REPO, "games"))
               if os.path.isfile(os.path.join(REPO, "games", g, "game.json"))]
        self.assertTrue(ids)
        rels = []
        for gid in ids:
            shutil.copytree(os.path.join(REPO, "games", gid), os.path.join(self.root, "games", gid),
                            ignore=shutil.ignore_patterns("*.c", "*.cpp", "*.h", "tests"))
            with open(os.path.join(REPO, "games", gid, "game.json")) as f:
                game = json.load(f)
            rels += [name + "/a.bin" for name in game["copy"] if name != "default.xbe"]
            for pattern in game["data_files"]:
                name = sample(pattern)                  # one that does not start with "*" matches from the top only
                if name:
                    rels.append("x/" + name if pattern.startswith("*") else name)
        for rel in rels:
            self.write(rel)
        code, fails = self.check()
        self.assertEqual(code, 1)
        for rel in rels:
            # without case: on a Mac volume "Data/a.bin" lands in an earlier game's "data" folder
            self.assertTrue(any(l.lower().endswith(rel.lower()) for l in fails), (rel, fails))

    def test_a_broken_game_config_fails_closed(self):
        self.write("games/gx/game.json", json.dumps({"copy": ["art"], "data_files": ["*.pak"]}))
        self.write("games/gx/game.cmake", "")
        self.write("games/gy/game.cmake", "")              # a game target with no game.json
        code, out = self.check_all()
        self.assertEqual(code, 1)
        self.assertIn("games/gy/game.json", out)
        self.write("games/gy/game.json", "{ not json")
        code, out = self.check_all()
        self.assertEqual(code, 1)
        self.assertIn("games/gy/game.json", out)
        self.write("games/gy/game.json", json.dumps({"copy": ["x"]}))   # no data_files
        self.assertEqual(self.check_all()[0], 1)

    def test_a_new_ports_empty_lists_pass(self):
        self.write("games/gx/game.json", json.dumps({"copy": [], "data_files": []}))
        self.assertEqual(self.check(), (0, []))

    def test_other_consoles_executables_and_recompiler_output_are_refused(self):
        self.write("games/gx/game.json", json.dumps({"copy": [], "data_files": []}))
        rels = ("default.xex", "a/patch.xexp", "SLUS_1.elf", "a/x.pdb", "a/x.wmv", "a/x.big", "game-eu/readme", "ppc/a.txt",
                "ppc-eu/a.txt", "x/ppc_recomp.12.cpp", "x/ppc_func_mapping.cpp", "x/ppc_recomp_shared.h")
        for rel in rels:
            self.write(rel)
        code, fails = self.check()
        self.assertEqual((code, len(fails)), (1, len(rels)), fails)

    def test_changed_shared_code_is_refused(self):
        self.write("games/gx/game.json", json.dumps({"copy": ["art"], "data_files": ["*.pak"]}))
        self.write("tools/kit_check.py", "import sys\nprint('kit_check: differs: mac/a')\nsys.exit(1)\n")
        code, out = self.check_all()
        self.assertEqual(code, 1)
        self.assertIn("kit_check: differs: mac/a", out)
        os.remove(os.path.join(self.root, "tools/kit_check.py"))
        self.assertEqual(self.check()[0], 1)                # no check, no push

    def check_all(self):
        r = subprocess.run(["/bin/bash", os.path.join(self.root, "tools", "publish_check.sh")], capture_output=True,
                           text=True)
        return r.returncode, r.stdout + r.stderr

    def git(self, *args):
        subprocess.run(["git", "-C", self.root] + list(args), check=True, capture_output=True)

    def test_what_is_staged_is_checked_not_the_working_copy(self):
        self.write("games/gx/game.json", json.dumps({"copy": ["art"], "data_files": ["*.pak"]}))
        home = os.path.expanduser("~")
        self.write("notes.txt", "see " + home + "/x\n")
        self.git("add", "notes.txt")
        self.write("notes.txt", "clean\n")                  # the working copy is clean, the index is not
        code, fails = self.check()
        self.assertEqual(code, 1)
        self.assertTrue(any("notes.txt" in l and "home path" in l for l in fails), fails)
        self.git("add", "notes.txt")
        self.write("notes.txt", "see " + home + "/y\n")     # not staged: not what git would publish
        self.assertEqual(self.check(), (0, []))
        self.write("notes.txt", "see " + home + "/z\n")
        self.git("add", "notes.txt")
        os.remove(os.path.join(self.root, "notes.txt"))      # gone from the working copy, still staged: still checked
        self.assertEqual(self.check()[0], 1)
        self.git("rm", "-q", "--cached", "notes.txt")
        self.write("big.txt", "a" * 10)
        self.git("add", "big.txt")
        with open(os.path.join(self.root, "big.txt"), "w") as f:
            f.write("a" * 2_000_001)                         # large in the working copy only
        self.assertEqual(self.check(), (0, []))

    def test_a_file_that_cannot_be_read_fails_the_check(self):
        self.write("games/gx/game.json", json.dumps({"copy": ["art"], "data_files": ["*.pak"]}))
        self.write("new.txt", "x")                           # not yet added: its working copy is checked
        path = os.path.join(self.root, "new.txt")
        os.chmod(path, 0)
        self.addCleanup(lambda: os.path.exists(path) and os.chmod(path, 0o644))
        code, out = self.check_all()
        self.assertEqual(code, 1)
        self.assertIn("new.txt", out)

    def test_the_shared_script_names_no_game_folder(self):
        with open(os.path.join(REPO, "tools", "publish_check.sh")) as f:
            text = f.read()
        for word in ("HP1", "cut/", "movies/", "resource/", "disk.txt", "*.hog"):
            self.assertNotIn(word, text)


if __name__ == "__main__":
    unittest.main()
