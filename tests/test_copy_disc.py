# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
import os
import re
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
    """--game <id>: only the game's `copy` list from games/<id>/game.json, matched without case."""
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

    def run_game(self, src, game):
        p = subprocess.run(["/usr/bin/python3", "-I", COPY, "--game", game, src, self.dest], capture_output=True,
                           text=True, timeout=120)
        return p.returncode, p.stdout.splitlines()

    def test_copies_only_the_game_list(self):
        rc, out = self.run_game(self.image(self.DISC), "hp1")
        self.assertEqual(rc, 0, out)
        self.assertEqual(sorted(tree_files(self.dest)),
                         ["cut/hpm04a.hog", "default.xbe", "disk.txt", "movies/splashwb.xmv", "resource/sub/y.hog",
                          "resource/x.hog"])
        self.assertEqual(out[-1], "PROGRESS 100 Done")

    def test_a_folder_source_too(self):
        src = self.path("src")
        for rel, data in (("default.xbe", b"X"), ("DISK.TXT", b"1"), ("Cut/a.hog", b"c"), ("movies/m.xmv", b"m"),
                          ("resource/r.hog", b"r"), ("update.xbe", b"U")):
            os.makedirs(os.path.dirname(os.path.join(src, rel)), exist_ok=True)
            with open(os.path.join(src, rel), "wb") as f:
                f.write(data)
        rc, out = self.run_game(src, "hp1")
        self.assertEqual(rc, 0, out)
        self.assertEqual(sorted(tree_files(self.dest)),
                         ["Cut/a.hog", "DISK.TXT", "default.xbe", "movies/m.xmv", "resource/r.hog"])

    def test_a_missing_listed_item_fails_and_writes_nothing(self):
        disc = dict(self.DISC)
        del disc["disk.txt"]
        rc, out = self.run_game(self.image(disc), "hp1")
        self.assertEqual(rc, 1)
        self.assertTrue(out[-1].startswith("ERROR ") and "disk.txt" in out[-1], out)
        self.assertFalse(os.path.exists(self.dest) or os.path.exists(self.dest + ".part"))

    def test_copy_rest_keeps_the_root_but_the_xbox_update_files(self):
        # HP1 does not set copy_rest; a game that keeps loose files at the disc root does (game.json "copy_rest": true)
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
        self.assertEqual(copy_disc.game_copy_list("hp1")[1], False)

    def test_an_unknown_game_fails(self):
        rc, out = self.run_game(self.image(self.DISC), "nope")
        self.assertEqual(rc, 1)
        self.assertTrue(out[-1].startswith("ERROR "), out)
        self.assertFalse(os.path.exists(self.dest))


class MergeTests(Base):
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
