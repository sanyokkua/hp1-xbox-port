# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
import os
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "mac"))
import xdvdfs  # noqa: E402
import xdvdfs_build as B  # noqa: E402

TREE = {
    "default.xbe": b"XBEH" + b"\x01" * 3000,
    "Media": {"a.bin": b"A" * 5000, "Sub": {"deep.txt": b"deep"}},
    "empty": {},
    "zero.dat": b"",
}


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def path(self, name):
        return os.path.join(self.tmp.name, name)

    def image(self, tree=None, name="g.iso", partition=0):
        data, info = B.build(TREE if tree is None else tree)
        p = self.path(name)
        B.write_image(p, data, partition)
        return p, data, info

    def patch(self, p, pos, raw):
        with open(p, "r+b") as f:
            f.seek(pos)
            f.write(raw)


class ReadTests(Base):
    def test_lists_and_reads(self):
        p, _, _ = self.image()
        with xdvdfs.open_disc(p) as d:
            files = {e.path: e.size for e in d.walk() if not e.is_dir}
            self.assertEqual(files, {"default.xbe": 3004, "Media/a.bin": 5000, "Media/Sub/deep.txt": 4, "zero.dat": 0})
            dirs = {e.path for e in d.walk() if e.is_dir}
            self.assertEqual(dirs, {"Media", "Media/Sub", "empty"})
            self.assertEqual(d.read_file("Media/Sub/deep.txt"), b"deep")
            self.assertEqual(d.read_file("media/A.BIN"), b"A" * 5000)
            self.assertEqual(d.read_file("zero.dat"), b"")
            self.assertEqual(b"".join(d.iter_file("Media/a.bin", chunk=1000)), b"A" * 5000)
            self.assertEqual([e.path for e in d.walk() if e.path == "Media"][0], "Media")

    def test_missing_file(self):
        p, _, _ = self.image()
        with xdvdfs.open_disc(p) as d:
            with self.assertRaises(xdvdfs.DiscError):
                d.read_file("nope.txt")
            with self.assertRaises(xdvdfs.DiscError):
                d.read_file("Media")  # a folder

    def test_partition_offsets(self):
        for off in (0x02080000, 0x0FD90000, 0x18300000):
            p, _, _ = self.image(name="p%x.iso" % off, partition=off)
            with xdvdfs.open_disc(p) as d:
                self.assertEqual(d.read_file("Media/Sub/deep.txt"), b"deep")
                self.assertEqual(d.partition_offset, off)

    def test_raw_2352_modes(self):
        _, data, _ = self.image()
        for mode in (1, 2):
            p = self.path("raw%d.bin" % mode)
            with open(p, "wb") as f:
                f.write(B.to_raw(data, mode))
            with xdvdfs.open_disc(p) as d:
                self.assertEqual(d.read_file("Media/a.bin"), b"A" * 5000)
                self.assertEqual(d.read_file("default.xbe")[:4], b"XBEH")

    def test_cue(self):
        _, data, _ = self.image()
        with open(self.path("game.bin"), "wb") as f:
            f.write(B.to_raw(data, 1))
        cue = self.path("game.cue")
        with open(cue, "w") as f:
            f.write('FILE "game.bin" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n')
        with xdvdfs.open_disc(cue) as d:
            self.assertEqual(d.read_file("Media/Sub/deep.txt"), b"deep")
            self.assertEqual(d.source_size, os.path.getsize(self.path("game.bin")))

    def test_cue_problems(self):
        cue = self.path("bad.cue")
        with open(cue, "w") as f:
            f.write("REM nothing\n")
        with self.assertRaises(xdvdfs.DiscError):
            xdvdfs.open_disc(cue)
        with open(cue, "w") as f:
            f.write('FILE "gone.bin" BINARY\n')
        with self.assertRaises(xdvdfs.DiscError):
            xdvdfs.open_disc(cue)
        with open(cue, "w") as f:  # a cue must not reach out of its folder
            f.write('FILE "../g.iso" BINARY\n')
        self.image()
        with self.assertRaises(xdvdfs.DiscError):
            xdvdfs.open_disc(cue)

    def test_not_xdvdfs(self):
        p = self.path("x.iso")
        with open(p, "wb") as f:
            f.write(b"PK\x03\x04" + b"\0" * 200000)
        with self.assertRaises(xdvdfs.DiscError) as c:
            xdvdfs.open_disc(p)
        self.assertTrue(c.exception.not_xdvdfs)
        tiny = self.path("tiny.iso")
        with open(tiny, "wb") as f:
            f.write(b"abc")
        with self.assertRaises(xdvdfs.DiscError) as c:
            xdvdfs.open_disc(tiny)
        self.assertTrue(c.exception.not_xdvdfs)

    def test_missing_source(self):
        with self.assertRaises(xdvdfs.DiscError):
            xdvdfs.open_disc(self.path("none.iso"))


class DamageTests(Base):
    def test_truncated_in_file_data(self):
        p, data, info = self.image()
        with open(p, "r+b") as f:
            f.truncate(info.file_sector["Media/a.bin"] * 2048 + 100)
        with xdvdfs.open_disc(p) as d:
            with self.assertRaises(xdvdfs.DiscError):
                d.walk()  # the file's extent is past the end: caught when listing
            with self.assertRaises(xdvdfs.DiscError):
                d.read_file("default.xbe")

    def test_truncated_in_directory(self):
        p, _, info = self.image()
        with open(p, "r+b") as f:
            f.truncate(info.root_sector * 2048 + 10)
        with xdvdfs.open_disc(p) as d:
            with self.assertRaises(xdvdfs.DiscError):
                d.walk()

    def test_short_read_after_open(self):
        p, _, info = self.image()
        with xdvdfs.open_disc(p) as d:
            d.walk()
            with open(p, "r+b") as f:  # the file shrinks under us
                f.truncate(info.file_sector["default.xbe"] * 2048 + 10)
            with self.assertRaises(xdvdfs.DiscError):
                d.read_file("default.xbe")

    def test_bad_names(self):
        for bad in ("..", ".", "a/b", "a\\b", "x\0y"):
            p, _, _ = self.image({"default.xbe": b"x", bad: b"evil"}, name="bad.iso")
            with xdvdfs.open_disc(p) as d:
                with self.assertRaises(xdvdfs.DiscError, msg=repr(bad)):
                    d.walk()

    def test_empty_name(self):
        p, _, info = self.image({"default.xbe": b"x", "ab": b"y"}, name="e.iso")
        pos = info.entry_pos["ab"]
        self.patch(p, pos + 13, b"\x00")  # name length 0
        with xdvdfs.open_disc(p) as d:
            with self.assertRaises(xdvdfs.DiscError):
                d.walk()

    def test_duplicate_names(self):
        p, _, info = self.image({"aaa": b"x", "aab": b"y"}, name="d.iso")
        self.patch(p, info.entry_pos["aab"] + 14, b"aaa")
        with xdvdfs.open_disc(p) as d:
            with self.assertRaises(xdvdfs.DiscError):
                d.walk()

    def test_directory_loop(self):
        p, _, info = self.image({"d": {"f": b"1"}, "x": b"2"}, name="loop.iso")
        # the folder "d" now points at the root table: an endless tree
        self.patch(p, info.entry_pos["d"] + 4, struct.pack("<II", info.root_sector, 2048))
        with xdvdfs.open_disc(p) as d:
            with self.assertRaises(xdvdfs.DiscError):
                d.walk()

    def test_sibling_loop(self):
        p, _, info = self.image({"a": b"1", "b": b"2", "c": b"3"}, name="sib.iso")
        # the node "a" gets itself as its left child
        own = (info.entry_pos["a"] - info.root_sector * 2048) // 4
        self.patch(p, info.entry_pos["a"], struct.pack("<H", own))
        with xdvdfs.open_disc(p) as d:
            with self.assertRaises(xdvdfs.DiscError):
                d.walk()

    def test_too_deep(self):
        tree = cur = {}
        for i in range(40):
            cur["d"] = {}
            cur = cur["d"]
        cur["f"] = b"x"
        p, _, _ = self.image(tree, name="deep.iso")
        with xdvdfs.open_disc(p) as d:
            with self.assertRaises(xdvdfs.DiscError):
                d.walk()

    def test_entry_outside_table(self):
        p, _, info = self.image({"a": b"1", "b": b"2", "c": b"3"}, name="o.iso")
        self.patch(p, info.root_sector * 2048 + 2, struct.pack("<H", 0x7000))  # root's right child far past the table
        with xdvdfs.open_disc(p) as d:
            with self.assertRaises(xdvdfs.DiscError):
                d.walk()

    def test_root_outside_image(self):
        p, _, _ = self.image()
        self.patch(p, 32 * 2048 + 20, struct.pack("<II", 0x7FFFFFF, 2048))
        with xdvdfs.open_disc(p) as d:
            with self.assertRaises(xdvdfs.DiscError):
                d.walk()


if __name__ == "__main__":
    unittest.main()
