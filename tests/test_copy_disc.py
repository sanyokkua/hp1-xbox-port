# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
COPY = os.path.join(ROOT, "mac", "copy_disc.py")
sys.path.insert(0, HERE)
import xdvdfs_build as B  # noqa: E402

TREE = {
    "default.xbe": b"XBEH" + b"\x07" * 5000,
    "MOVIES": {"intro.xmv": b"M" * 300000},
    "CARS": {"a": {"deep.bin": b"deep"}},
    "EMPTY": {},
    "zero": b"",
}
FILES = {"default.xbe": TREE["default.xbe"], "MOVIES/intro.xmv": b"M" * 300000, "CARS/a/deep.bin": b"deep",
         "zero": b""}


def tree_files(root):
    out = {}
    for r, _d, fs in os.walk(root):
        for f in fs:
            p = os.path.join(r, f)
            with open(p, "rb") as h:
                out[os.path.relpath(p, root).replace(os.sep, "/")] = h.read()
    return out


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dest = os.path.join(self.tmp.name, "out", "game")

    def path(self, name):
        return os.path.join(self.tmp.name, name)

    def image(self, tree=None, name="g.iso"):
        data, _ = B.build(TREE if tree is None else tree)
        p = self.path(name)
        B.write_image(p, data)
        return p

    def run_copy(self, src, dest=None):
        p = subprocess.run(["/usr/bin/python3", "-I", COPY, src, dest or self.dest], capture_output=True, text=True,
                           timeout=120)
        return p.returncode, p.stdout.splitlines()

    def write(self, rel, data=b"x"):
        p = os.path.join(self.dest, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)


class ImageCopyTests(Base):
    def test_copies_an_image(self):
        code, out = self.run_copy(self.image())
        self.assertEqual(code, 0, out)
        self.assertEqual(tree_files(self.dest), FILES)
        self.assertTrue(os.path.isdir(os.path.join(self.dest, "EMPTY")))
        self.assertFalse(os.path.exists(self.dest + ".part"))

    def test_progress_lines(self):
        code, out = self.run_copy(self.image())
        prog = [l for l in out if l.startswith("PROGRESS")]
        self.assertTrue(prog)
        nums = []
        for l in prog:
            m = re.match(r"PROGRESS (\d{1,3}) \S", l)
            self.assertTrue(m, l)
            nums.append(int(m.group(1)))
        self.assertEqual(nums, sorted(nums))
        self.assertEqual(nums[-1], 100)
        self.assertTrue(all(0 <= n <= 100 for n in nums))

    def test_raw_bin_with_cue(self):
        data, _ = B.build(TREE)
        with open(self.path("g.bin"), "wb") as f:
            f.write(B.to_raw(data, 2))
        with open(self.path("g.cue"), "w") as f:
            f.write('FILE "g.bin" BINARY\n')
        code, out = self.run_copy(self.path("g.cue"))
        self.assertEqual(code, 0, out)
        self.assertEqual(tree_files(self.dest), FILES)

    def test_truncated_image_fails_cleanly(self):
        p = self.image()
        with open(p, "r+b") as f:
            f.truncate(36 * 2048)
        code, out = self.run_copy(p)
        self.assertEqual(code, 1)
        errs = [l for l in out if l.startswith("ERROR ")]
        self.assertEqual(len(errs), 1, out)
        self.assertFalse(os.path.exists(self.dest))
        self.assertFalse(os.path.exists(self.dest + ".part"))

    def test_failure_keeps_an_existing_game(self):
        self.write("default.xbe", b"old")
        p = self.image()
        with open(p, "r+b") as f:
            f.truncate(36 * 2048)
        code, _ = self.run_copy(p)
        self.assertEqual(code, 1)
        self.assertEqual(tree_files(self.dest), {"default.xbe": b"old"})
        self.assertFalse(os.path.exists(self.dest + ".part"))

    def test_path_escape_name_writes_nothing(self):
        for bad in ("..", "a/b"):
            code, out = self.run_copy(self.image({"default.xbe": b"x", bad: b"evil"}, name="e.iso"))
            self.assertEqual(code, 1, bad)
            self.assertTrue(any(l.startswith("ERROR ") for l in out))
            self.assertFalse(os.path.exists(self.dest))
        self.assertEqual(sorted(os.listdir(self.tmp.name)), ["e.iso"] + (["out"] if os.path.isdir(self.path("out")) else []))
        self.assertFalse(os.path.exists(self.path("evil")))

    def test_not_a_disc(self):
        p = self.path("x.iso")
        with open(p, "wb") as f:
            f.write(b"\0" * 100000)
        code, out = self.run_copy(p)
        self.assertEqual(code, 1)
        self.assertTrue(any(l.startswith("ERROR ") for l in out))

    def test_missing_source(self):
        code, out = self.run_copy(self.path("nope.iso"))
        self.assertEqual(code, 1)
        self.assertTrue(any(l.startswith("ERROR ") for l in out))

    def test_stale_part_is_replaced(self):
        os.makedirs(self.dest + ".part")
        with open(os.path.join(self.dest + ".part", "junk"), "wb") as f:
            f.write(b"junk")
        code, out = self.run_copy(self.image())
        self.assertEqual(code, 0, out)
        self.assertEqual(tree_files(self.dest), FILES)


class FolderCopyTests(Base):
    def make_folder(self):
        root = self.path("src")
        for rel, data in FILES.items():
            p = os.path.join(root, rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "wb") as f:
                f.write(data)
        return root

    def test_copies_a_folder(self):
        code, out = self.run_copy(self.make_folder())
        self.assertEqual(code, 0, out)
        self.assertEqual(tree_files(self.dest), FILES)

    def test_symlink_in_folder_is_refused(self):
        root = self.make_folder()
        os.symlink("/etc/hosts", os.path.join(root, "CARS", "link"))
        code, out = self.run_copy(root)
        self.assertEqual(code, 1)
        self.assertTrue(any(l.startswith("ERROR ") and "link" in l.lower() for l in out), out)
        self.assertFalse(os.path.exists(self.dest))
        self.assertFalse(os.path.exists(self.dest + ".part"))


class GameListTests(Base):
    """--game <id>: only the game's `copy` list from games/<id>/game.json, matched without case.

    The game here is a made-up one in a temporary repo that holds a copy of the tool. A game's own tests subclass
    this with its real list and the repo's tool (games/<id>/tests/)."""
    GAME = "gx"
    COPY_LIST = ["default.xbe", "info.txt", "art", "films", "levels"]
    DISC = {
        "default.xbe": b"XBEH" + b"\x01" * 100,
        "info.txt": b"1",
        "art": {"a01.pak": b"C" * 3000},
        "films": {"intro.xmv": b"m"},
        "levels": {"x.pak": b"x", "sub": {"y.pak": b"y"}},
        "update.xbe": b"XBEH-update",
        "dashupdate.xbe": b"XBEH-dash",
        "$SystemUpdate": {"u.bin": b"u"},
        "loose.dat": b"not in the game's list",
    }
    COPIED = ["art/a01.pak", "default.xbe", "films/intro.xmv", "info.txt", "levels/sub/y.pak", "levels/x.pak"]
    FOLDER = (("default.xbe", b"X"), ("INFO.TXT", b"1"), ("Art/a.pak", b"c"), ("films/m.xmv", b"m"),
              ("levels/r.pak", b"r"), ("update.xbe", b"U"))
    FOLDER_COPIED = ["Art/a.pak", "INFO.TXT", "default.xbe", "films/m.xmv", "levels/r.pak"]
    REQUIRED = "info.txt"

    def tool(self):
        """The copy_disc.py to run: a copy beside a games/ folder that holds only this class's game."""
        repo = Path(self.path("repo"))
        if not repo.exists():
            (repo / "mac").mkdir(parents=True)
            for name in ("copy_disc.py", "xdvdfs.py"):
                shutil.copy2(os.path.join(ROOT, "mac", name), repo / "mac" / name)
            B.write_game(repo / "games", {"id": self.GAME, "title": "Test Game", "copy": self.COPY_LIST}, 1, [])
        return str(repo / "mac" / "copy_disc.py")

    def run_game(self, src, game):
        p = subprocess.run(["/usr/bin/python3", "-I", self.tool(), "--game", game, src, self.dest],
                           capture_output=True, text=True, timeout=120)
        return p.returncode, p.stdout.splitlines()

    def test_copies_only_the_game_list(self):
        rc, out = self.run_game(self.image(self.DISC), self.GAME)
        self.assertEqual(rc, 0, out)
        self.assertEqual(sorted(tree_files(self.dest)), self.COPIED)
        self.assertEqual(out[-1], "PROGRESS 100 Done")

    def test_a_folder_source_too(self):
        src = self.path("src")
        for rel, data in self.FOLDER:
            os.makedirs(os.path.dirname(os.path.join(src, rel)), exist_ok=True)
            with open(os.path.join(src, rel), "wb") as f:
                f.write(data)
        rc, out = self.run_game(src, self.GAME)
        self.assertEqual(rc, 0, out)
        self.assertEqual(sorted(tree_files(self.dest)), self.FOLDER_COPIED)

    def test_a_missing_listed_item_fails_and_writes_nothing(self):
        disc = dict(self.DISC)
        del disc[self.REQUIRED]
        rc, out = self.run_game(self.image(disc), self.GAME)
        self.assertEqual(rc, 1)
        self.assertTrue(out[-1].startswith("ERROR ") and self.REQUIRED in out[-1], out)
        self.assertFalse(os.path.exists(self.dest) or os.path.exists(self.dest + ".part"))

    def test_a_game_that_does_not_set_copy_rest_has_it_off(self):
        code = "import sys; sys.path.insert(0, sys.argv[1]); import copy_disc; print(copy_disc.game_copy_list(sys.argv[2])[1])"
        tool = self.tool()
        with open(os.path.join(os.path.dirname(tool), "..", "games", self.GAME, "game.json")) as f:
            rest = bool(json.load(f).get("copy_rest", False))       # a real game (a subclass) may set it
        p = subprocess.run(["/usr/bin/python3", "-I", "-c", code, os.path.dirname(tool), self.GAME],
                           capture_output=True, text=True, timeout=120)
        self.assertEqual(p.stdout, "%s\n" % rest, p.stderr)

    def test_an_unknown_game_fails(self):
        rc, out = self.run_game(self.image(self.DISC), "nope")
        self.assertEqual(rc, 1)
        self.assertTrue(out[-1].startswith("ERROR "), out)
        self.assertFalse(os.path.exists(self.dest))


class KnownFilesTests(Base):
    """games/<id>/files.json: the SHA-256 of every file of the disc."""
    DISC = {"default.xbe": b"XBEH" + b"\x07" * 5000, "Data.big": b"D" * 3000000, "saves": {"one": {"a.auto": b"A" * 100}, "b.auto": b"B"}, "other.txt": b"not copied"}

    def tool(self, known=True):
        repo = Path(self.path("repo"))
        if not repo.exists():
            (repo / "mac").mkdir(parents=True)
            for name in ("copy_disc.py", "xdvdfs.py"):
                shutil.copy2(os.path.join(ROOT, "mac", name), repo / "mac" / name)
            B.write_game(repo / "games", {"id": "g", "title": "Test Game", "copy": ["default.xbe", "data.big", "saves"]}, 1, [])
            if known:
                done = self.run_tool("--game", "g", "--list", self.image(self.DISC, "good.iso"))
                self.assertEqual(done.returncode, 0, done.stdout)
                (repo / "games" / "g" / "files.json").write_text(done.stdout)
        return str(repo / "mac" / "copy_disc.py")

    def run_tool(self, *args):
        return subprocess.run(["/usr/bin/python3", "-I", self.path("repo/mac/copy_disc.py"), *args], capture_output=True, text=True, timeout=120)

    def copy(self, disc):
        self.tool()
        done = self.run_tool("--game", "g", disc, self.dest)
        return done.returncode, done.stdout.splitlines()

    def check(self):
        done = self.run_tool("--game", "g", "--check", self.dest)
        return done.returncode, done.stdout.splitlines()

    def test_the_list_names_what_is_copied(self):
        self.tool()
        with open(self.path("repo/games/g/files.json")) as f:
            known = json.load(f)
        self.assertEqual(sorted(known), ["Data.big", "default.xbe", "saves/b.auto", "saves/one/a.auto"])
        self.assertEqual(known["saves/b.auto"], "df7e70e5021544f4834bbee64a9e3789febc4be81470df629cad6ddb03320a5c")

    def test_the_right_disc_is_copied_and_passes_the_check(self):
        rc, out = self.copy(self.image(self.DISC, "good.iso"))
        self.assertEqual((rc, out[-1]), (0, "PROGRESS 100 Done"), out)
        rc, out = self.check()
        self.assertEqual(rc, 0, out)
        self.assertTrue(all(line.startswith("PROGRESS ") for line in out) and out, out)

    def test_a_damaged_file_of_the_same_size_is_refused(self):
        bad = dict(self.DISC, **{"Data.big": b"D" * 2999999 + b"E"})
        rc, out = self.copy(self.image(bad, "bad.iso"))
        self.assertEqual(rc, 1)
        self.assertRegex(out[-1], "^ERROR .*Data.big")
        self.assertFalse(os.path.exists(self.dest) or os.path.exists(self.dest + ".part"))

    def test_a_missing_file_deep_in_a_folder_is_named_before_anything_is_copied(self):
        bad = dict(self.DISC, saves={"b.auto": b"B"})
        rc, out = self.copy(self.image(bad, "bad.iso"))
        self.assertEqual(rc, 1)
        self.assertEqual(len(out), 1, out)
        self.assertRegex(out[0], "^ERROR .*saves/one/a.auto")

    def test_the_check_of_an_installed_game(self):
        self.copy(self.image(self.DISC, "good.iso"))
        self.write("image.bin", b"ours")                    # what the installer adds is no fault
        os.rename(os.path.join(self.dest, "Data.big"), os.path.join(self.dest, "DATA.BIG"))
        self.assertEqual(self.check()[0], 0)
        self.write("saves/b.auto", b"C")
        rc, out = self.check()
        self.assertEqual(rc, 1)
        self.assertRegex(out[-1], "^ERROR .*saves/b.auto.*Remove")
        os.remove(os.path.join(self.dest, "saves", "one", "a.auto"))
        self.assertRegex(self.check()[1][-1], "^ERROR .*saves/one/a.auto")

    def test_a_game_without_the_list_is_copied_as_before(self):
        self.tool(known=False)
        done = self.run_tool("--game", "g", self.image(dict(self.DISC, **{"Data.big": b"other"})), self.dest)
        self.assertEqual(done.returncode, 0, done.stdout)
        self.assertEqual(self.check(), (0, []))


class CopyRestTests(unittest.TestCase):
    def test_copy_rest_keeps_the_root_but_the_xbox_update_files(self):
        # a game that keeps loose files at the disc root sets game.json "copy_rest": true
        sys.path.insert(0, os.path.dirname(COPY))
        import copy_disc
        dirs = ["cut", "$SystemUpdate", "Extra"]
        files = [("default.xbe", 1), ("loose.dat", 1), ("update.xbe", 1), ("DashUpdate.xbe", 1),
                 ("$SystemUpdate/u.bin", 1), ("Extra/e.bin", 1), ("cut/a.hog", 1)]
        d, f = copy_disc._only(dirs, files, ["default.xbe", "cut"], True)
        self.assertEqual(d, ["cut", "Extra"])
        self.assertEqual([n for n, _ in f], ["default.xbe", "loose.dat", "Extra/e.bin", "cut/a.hog"])
        d, f = copy_disc._only(dirs, files, ["default.xbe", "cut"])
        self.assertEqual((d, [n for n, _ in f]), (["cut"], ["default.xbe", "cut/a.hog"]))


class MergeTests(Base):
    def test_a_folder_with_a_name_of_our_record_is_not_ours(self):
        sys.path.insert(0, os.path.join(ROOT, "mac"))
        import copy_disc
        for name in (".merge-log", ".merge-done"):
            with self.subTest(name):
                theirs = self.dest + name
                os.makedirs(theirs)
                with open(os.path.join(theirs, "mine.txt"), "w") as f:
                    f.write("mine")
                os.makedirs(self.dest, exist_ok=True)
                copy_disc.recover(self.dest)
                self.assertTrue(os.path.isfile(os.path.join(theirs, "mine.txt")))
                part = self.dest + ".part"
                os.makedirs(part)
                with self.assertRaisesRegex(copy_disc.CopyError, "in the way"):
                    copy_disc.merge(part, self.dest)
                self.assertTrue(os.path.isfile(os.path.join(theirs, "mine.txt")))
                shutil.rmtree(theirs)
                shutil.rmtree(part)

    def test_merge_keeps_saves_and_other_files(self):
        self.write("UDATA/4541/save1.dat", b"SAVE")
        self.write("TDATA/4541/profile.dat", b"PROFILE")
        self.write("custom/mod.txt", b"mine")
        self.write("default.xbe", b"OLD")
        self.write("MOVIES/intro.xmv", b"OLD")
        self.write("MOVIES/extra.xmv", b"extra")
        code, out = self.run_copy(self.image())
        self.assertEqual(code, 0, out)
        got = tree_files(self.dest)
        self.assertEqual(got["UDATA/4541/save1.dat"], b"SAVE")
        self.assertEqual(got["TDATA/4541/profile.dat"], b"PROFILE")
        self.assertEqual(got["custom/mod.txt"], b"mine")
        self.assertEqual(got["MOVIES/extra.xmv"], b"extra")
        self.assertEqual(got["default.xbe"], FILES["default.xbe"])
        self.assertEqual(got["MOVIES/intro.xmv"], FILES["MOVIES/intro.xmv"])
        self.assertEqual(got["CARS/a/deep.bin"], b"deep")
        self.assertFalse(os.path.exists(self.dest + ".part"))

    def test_a_disc_never_overwrites_a_save(self):
        self.write("UDATA/save1.dat", b"SAVE")
        code, out = self.run_copy(self.image({"default.xbe": b"x", "UDATA": {"save1.dat": b"FROM DISC", "new.dat": b"n"}}))
        self.assertEqual(code, 0, out)
        got = tree_files(self.dest)
        self.assertEqual(got["UDATA/save1.dat"], b"SAVE")

    def merge_stopped(self, after):
        """A merge into the existing game folder stopped (a Stop: SIGTERM as KeyboardInterrupt) after `after` moves."""
        sys.path.insert(0, os.path.join(ROOT, "mac"))
        import copy_disc
        part = self.dest + ".part"
        copy_disc.copy_into(self.image(), part)
        real, calls = os.replace, [0]

        def replace(a, b):
            if calls[0] == after:
                calls[0] = -10 ** 9                   # once: the undo's own moves go through
                raise KeyboardInterrupt
            calls[0] += 1
            real(a, b)
        copy_disc.os.replace = replace
        try:
            with self.assertRaises(KeyboardInterrupt):
                copy_disc.merge(part, self.dest)
        finally:
            copy_disc.os.replace = real
            import shutil
            shutil.rmtree(part)                       # run() removes it; here only the merge is under test

    def test_a_stopped_merge_puts_the_game_folder_back_as_it_was(self):
        self.write("UDATA/4541/save1.dat", b"SAVE")
        self.write("default.xbe", b"OLD")
        self.write("MOVIES/intro.xmv", b"OLD")
        self.write("custom/mod.txt", b"mine")
        before = tree_files(self.dest)
        dirs = sorted(r for r, _d, _f in os.walk(self.dest))
        for after in (1, 2, 3, 4):
            self.merge_stopped(after)
            self.assertEqual(tree_files(self.dest), before, after)
            self.assertEqual(sorted(r for r, _d, _f in os.walk(self.dest)), dirs, after)
            self.assertFalse(os.path.exists(self.dest + ".merge-old"), after)

    def old_game(self):
        self.write("UDATA/4541/save1.dat", b"SAVE")
        self.write("default.xbe", b"OLD")
        self.write("MOVIES/intro.xmv", b"OLD")
        self.write("custom/mod.txt", b"mine")
        return tree_files(self.dest), sorted(r for r, _d, _f in os.walk(self.dest))

    def merge_killed(self, after):
        """A merge killed outright (SIGKILL: no cleanup runs) after `after` moves, in a child process."""
        part = self.dest + ".part"
        code = ("import os, signal, sys; sys.path.insert(0, %r); import copy_disc\n"
                "copy_disc.copy_into(%r, %r)\n"
                "real, n = os.replace, [0]\n"
                "def replace(a, b):\n"
                "    if n[0] == %d: os.kill(os.getpid(), signal.SIGKILL)\n"
                "    n[0] += 1; real(a, b)\n"
                "copy_disc.os.replace = replace\n"
                "copy_disc.merge(%r, %r)\n") % (os.path.join(ROOT, "mac"), self.image(), part, after, part, self.dest)
        p = subprocess.run(["/usr/bin/python3", "-I", "-c", code], capture_output=True, text=True, timeout=120)
        self.assertEqual(p.returncode, -9, p.stderr)
        self.assertTrue(os.path.exists(self.dest + ".merge-old"))

    def test_a_merge_killed_half_way_is_rolled_back_by_the_next_run(self):
        before, dirs = self.old_game()
        for after in (1, 2, 3, 4, 5):
            self.merge_killed(after)
            sys.path.insert(0, os.path.join(ROOT, "mac"))
            import copy_disc
            copy_disc.recover(self.dest)
            self.assertEqual(tree_files(self.dest), before, after)
            self.assertEqual(sorted(r for r, _d, _f in os.walk(self.dest)), dirs, after)
            self.assertFalse(os.path.exists(self.dest + ".merge-old"), after)
            import shutil
            shutil.rmtree(self.dest + ".part", ignore_errors=True)

    def test_recovery_works_when_the_game_folder_was_removed_since(self):
        """Killed half way, then Remove (which knows nothing of the merge's files): the next install still copies."""
        self.write("UDATA/s.sav", b"SAVE")
        old = self.dest + ".merge-old"
        os.makedirs(os.path.join(old, "MOVIES"))
        with open(os.path.join(old, "MOVIES", "intro.xmv"), "wb") as f:
            f.write(b"OLD")
        with open(self.dest + ".merge-log", "w") as f:
            f.write('["replaced", "MOVIES/intro.xmv"]\n')
        code, out = self.run_copy(self.image())
        self.assertEqual(code, 0, out)
        self.assertEqual(tree_files(self.dest), dict(FILES, **{"UDATA/s.sav": b"SAVE"}))
        self.assertFalse(os.path.exists(old))

    def recover(self):
        p = subprocess.run(["/usr/bin/python3", "-I", COPY, "--recover", self.dest], capture_output=True, text=True, timeout=60)
        return p.returncode, p.stdout.splitlines()

    def test_a_folder_that_only_has_the_name_of_a_backup_is_left_alone(self):
        self.write("default.xbe", b"G")
        mine = self.dest + ".merge-old"                 # no journal and no commit mark: not from a merge
        os.makedirs(mine)
        with open(os.path.join(mine, "my.txt"), "w") as f:
            f.write("mine")
        self.assertEqual(self.recover(), (0, []))
        code, out = self.run_copy(self.image())
        self.assertEqual(code, 1)                       # it is in the way of the merge's own backups
        self.assertTrue(out[-1].startswith("ERROR ") and "merge-old" in out[-1], out)
        self.assertEqual(tree_files(mine), {"my.txt": b"mine"})
        self.assertEqual(tree_files(self.dest), {"default.xbe": b"G"})

    def test_a_damaged_journal_changes_nothing_and_says_what_to_do(self):
        outside = self.path("outside")
        os.makedirs(outside)
        self.write("default.xbe", b"G")
        os.symlink(outside, os.path.join(self.dest, "link"))
        with open(os.path.join(outside, "f"), "w") as f:
            f.write("mine")
        old = self.dest + ".merge-old"
        os.makedirs(old)
        with open(os.path.join(old, "a.bin"), "w") as f:
            f.write("backup")
        for line in ('["created", "../../outside/f"]', '["created", "%s/f"]' % outside, '["created", "link/f"]',
                     'null', '{bad', '["moved", "a.bin"]', '["replaced"]', '["created", 5]'):
            with self.subTest(line=line):
                with open(self.dest + ".merge-log", "w") as f:
                    f.write('["created", "default.xbe"]\n' + line + "\n")
                code, out = self.recover()
                self.assertEqual((code, len(out)), (1, 1), out)
                self.assertTrue(out[0].startswith("ERROR ") and "merge-log" in out[0], out)
                self.assertEqual(tree_files(outside), {"f": b"mine"})
                self.assertTrue(os.path.exists(os.path.join(self.dest, "default.xbe")))
                self.assertEqual(tree_files(old), {"a.bin": b"backup"})

    def test_a_backup_whose_journal_line_was_cut_short_is_put_back(self):
        """After a power cut the last line can be lost while the file it is about was already moved."""
        old = self.dest + ".merge-old"
        for log in ('["replaced", "a.bin"]\n["replaced", "movies/m.x', ""):
            with self.subTest(log=log):
                self.write("a.bin", b"NEW")
                self.write("keep.txt", b"K")
                for rel in ("a.bin", "movies/m.xmv"):
                    os.makedirs(os.path.dirname(os.path.join(old, rel)), exist_ok=True)
                    with open(os.path.join(old, rel), "wb") as f:
                        f.write(b"OLD")
                with open(self.dest + ".merge-log", "w") as f:
                    f.write(log)
                self.assertEqual(self.recover(), (0, []))
                self.assertEqual(tree_files(self.dest), {"a.bin": b"OLD", "keep.txt": b"K", "movies/m.xmv": b"OLD"})
                self.assertFalse(os.path.exists(old))

    def test_check_names_what_is_missing_from_the_game_folder(self):
        sys.path.insert(0, os.path.join(ROOT, "mac"))
        import copy_disc
        self.write("Default.xbe", b"X")
        self.write("movies/a/m.xmv", b"M")
        copy_disc.check_installed(self.dest, ["default.xbe", "Movies"])      # letter case does not matter
        os.makedirs(os.path.join(self.dest, "resource", "sub"))              # a folder without any file is missing too
        self.write("resource/.DS_Store", b"finder")
        os.symlink("nowhere", os.path.join(self.dest, "resource", "gone.big"))  # nor does a dead link count as one
        with self.assertRaisesRegex(copy_disc.CopyError, "resource, cut"):
            copy_disc.check_installed(self.dest, ["default.xbe", "resource", "cut"])

    def test_backups_of_a_game_folder_that_is_gone_do_not_come_back(self):
        """Restoring them alone would look like a whole game to the next rebuild."""
        old = self.dest + ".merge-old"
        os.makedirs(old)
        with open(os.path.join(old, "default.xbe"), "w") as f:
            f.write("X")
        with open(self.dest + ".merge-log", "w") as f:
            f.write('["replaced", "default.xbe"]\n')
        self.assertEqual(self.recover(), (0, []))
        for p in (self.dest, old, self.dest + ".merge-log"):
            self.assertFalse(os.path.exists(p), p)

    def test_a_merge_killed_half_way_then_run_again_gives_the_new_game(self):
        before, _ = self.old_game()
        self.merge_killed(2)
        code, out = self.run_copy(self.image())
        self.assertEqual(code, 0, out)
        got = tree_files(self.dest)
        self.assertEqual(got["default.xbe"], FILES["default.xbe"])
        self.assertEqual(got["UDATA/4541/save1.dat"], b"SAVE")
        self.assertEqual(got["custom/mod.txt"], b"mine")
        self.assertFalse(os.path.exists(self.dest + ".merge-old"))

    def test_a_stop_while_the_old_files_are_deleted_finishes_the_merge(self):
        sys.path.insert(0, os.path.join(ROOT, "mac"))
        import copy_disc
        import shutil
        self.old_game()
        part = self.dest + ".part"
        copy_disc.copy_into(self.image(), part)
        real = shutil.rmtree

        def rmtree(path, *a, **k):
            if path == self.dest + ".merge-old":
                copy_disc.shutil.rmtree = real
                raise KeyboardInterrupt            # the Stop lands while the replaced files are deleted
            real(path, *a, **k)
        copy_disc.shutil.rmtree = rmtree
        try:
            try:
                copy_disc.merge(part, self.dest)
            except KeyboardInterrupt:
                pass
        finally:
            copy_disc.shutil.rmtree = real
            real(part, ignore_errors=True)
        got = tree_files(self.dest)
        self.assertEqual(got["default.xbe"], FILES["default.xbe"])      # the new game stays
        copy_disc.recover(self.dest)                                    # the next run only finishes the delete
        self.assertEqual(tree_files(self.dest), got)
        self.assertFalse(os.path.exists(self.dest + ".merge-old"))

    def test_a_stop_signal_during_the_copy_rolls_back(self):
        """copy_disc.py turns SIGTERM (the installer's Stop) into KeyboardInterrupt, so its cleanup runs."""
        sys.path.insert(0, os.path.join(ROOT, "mac"))
        import copy_disc
        import signal
        old = signal.getsignal(signal.SIGTERM)
        self.addCleanup(signal.signal, signal.SIGTERM, old)
        copy_disc.stop_on_term()
        with self.assertRaises(KeyboardInterrupt):
            os.kill(os.getpid(), signal.SIGTERM)
            for _ in range(1000000):                  # the handler runs between two bytecodes
                pass

    def test_dest_is_a_file(self):
        os.makedirs(os.path.dirname(self.dest))
        with open(self.dest, "wb") as f:
            f.write(b"x")
        code, out = self.run_copy(self.image())
        self.assertEqual(code, 1)
        self.assertTrue(any(l.startswith("ERROR ") for l in out))



class ControlCharacters(Base):
    def test_a_folder_with_a_crafted_file_name_is_refused_without_a_protocol_line_of_its_own(self):
        src = self.path("src")
        os.makedirs(src)
        with open(os.path.join(src, "a\nCREATED evil"), "wb") as f:
            f.write(b"x")
        rc, out = self.run_copy(src)
        self.assertEqual(rc, 1)
        self.assertEqual(len(out), 1)
        self.assertTrue(out[0].startswith("ERROR "))
        self.assertFalse(os.path.exists(self.dest))

    def test_protocol_text_has_no_control_characters(self):
        sys.path.insert(0, os.path.join(ROOT, "mac"))
        import copy_disc
        self.assertEqual(copy_disc.clean("a\nCREATED /x\r\t\x1b[0m\x7f"), "aCREATED /x[0m")


if __name__ == "__main__":
    unittest.main()
