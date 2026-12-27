# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests of the name and kit-layout checks of tests/dmg_scan.py (the content check needs a real disc: tests/dmg_selftest.sh).
Run: python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import contextlib
import importlib.util
import io
import json
import os
import shutil
import subprocess
import tempfile
import unittest

from disc_sample import sample

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("dmg_scan", os.path.join(HERE, "dmg_scan.py"))
scan = importlib.util.module_from_spec(spec)
spec.loader.exec_module(scan)

APP = "Game Installer.app/Contents/Resources/kit"
SHARED = ["bin/probe", "bin/install_steps.sh", "mac/xdvdfs.py", "mac/xbe_check.py", "mac/copy_disc.py",
          "mac/build_game.sh", "mac/assemble_app.sh", "lift/tools/x.py", "lift/templates/x.h",
          "py/capstone/__init__.py", "libs/libSDL2-2.0.0.dylib", "libs/libSDL3.0.dylib", "VERSION"]
READY = ["lift/seed_functions.json", "lift/hooks.c", "lift/lift.env", "lib/link.txt", "lib/cflags.txt"]


class ScanCase(unittest.TestCase):
    """A temporary DMG folder with a made-up kit."""

    def setUp(self):
        scan.failed = False
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.top = os.path.join(self._tmp.name, "dmg")
        os.makedirs(os.path.join(self._tmp.name, "disc"))
        self.empty_disc = scan.Disc(os.path.join(self._tmp.name, "disc"))

    def put(self, rel, text="x"):
        path = os.path.join(self.top, APP, rel) if not rel.startswith("/") else os.path.join(self.top, rel[1:])
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)

    def kit(self, ready=True, files=SHARED):
        for rel in files:
            self.put(rel)
        self.put("games/g/game.json", json.dumps({"id": "g", "ready": ready, "xbe": {"title_id": "0x454D0009"}}))
        if ready:
            for rel in READY:
                self.put("games/g/" + rel)

    def run_check(self, fn, *args):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            fn(list(scan.dmg_files(self.top)), *args)
        return scan.failed, out.getvalue()


class Scan(ScanCase):
    def test_a_folder_that_cannot_be_read_fails_the_scan_of_the_dmg_or_the_disc(self):
        self.kit()
        for top in (os.path.join(self.top, APP, "games"), os.path.join(self._tmp.name, "disc", "sub")):
            os.makedirs(top, exist_ok=True)
            os.chmod(top, 0)
            try:
                if os.access(top, os.R_OK):
                    self.skipTest("running as root")
                with self.assertRaises(OSError):
                    list(scan.dmg_files(self.top))
                    scan.Disc(os.path.join(self._tmp.name, "disc"))
            finally:
                os.chmod(top, 0o755)

    def test_main_reports_a_folder_it_cannot_read(self):
        self.kit()
        sub = os.path.join(self.top, APP, "games")
        os.chmod(sub, 0)
        self.addCleanup(os.chmod, sub, 0o755)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = scan.main(["dmg_scan.py", self.top, os.path.join(self._tmp.name, "disc")])
        self.assertEqual(code, 1)
        self.assertIn("FAIL: cannot read", out.getvalue())

    def test_a_complete_kit_passes(self):
        self.kit()
        self.assertEqual(self.run_check(scan.check_kit_layout), (False, ""))

    def test_a_ready_game_without_its_libraries_fails(self):
        self.kit()
        os.remove(os.path.join(self.top, APP, "games/g/lib/link.txt"))
        failed, out = self.run_check(scan.check_kit_layout)
        self.assertTrue(failed)
        self.assertIn("games/g/lib/link.txt", out)

    def test_a_ready_games_own_install_files_must_be_in_the_kit(self):
        repo = os.path.join(self._tmp.name, "repo")
        for rel in ("games/g/installer/migrate.sh", "games/g/installer/sub/tool.py"):
            os.makedirs(os.path.dirname(os.path.join(repo, rel)), exist_ok=True)
            open(os.path.join(repo, rel), "w").close()
        self.kit()
        self.put("games/g/installer/migrate.sh")
        failed, out = self.run_check(scan.check_kit_layout, repo)
        self.assertTrue(failed)
        self.assertIn("games/g/installer/sub/tool.py", out)
        scan.failed = False
        self.put("games/g/installer/sub/tool.py")
        self.assertEqual(self.run_check(scan.check_kit_layout, repo), (False, ""))

    def test_a_games_list_of_checksums_must_be_in_the_kit(self):
        self.kit()
        repo = os.path.join(self._tmp.name, "repo")
        os.makedirs(os.path.join(repo, "games", "g"))
        self.assertEqual(self.run_check(scan.check_kit_layout, repo), (False, ""))
        with open(os.path.join(repo, "games", "g", "files.json"), "w") as f:
            f.write("{}")
        failed, out = self.run_check(scan.check_kit_layout, repo)
        self.assertTrue(failed)
        self.assertIn("games/g/files.json", out)
        scan.failed = False
        self.put("games/g/files.json")
        self.assertEqual(self.run_check(scan.check_kit_layout, repo), (False, ""))

    def test_a_game_that_is_not_ready_needs_only_its_game_json_but_a_kit_needs_one_ready_game(self):
        self.kit(ready=False)
        failed, out = self.run_check(scan.check_kit_layout)
        self.assertTrue(failed)
        self.assertIn("no ready game", out)

    def test_game_data_and_programs_are_refused_by_name(self):
        self.kit()
        for name in ("default.xbe", "x.bfs", "music.fsb", "intro.xmv"):
            scan.failed = False
            self.put("extra/" + name)
            failed, out = self.run_check(scan.check_names, [self.empty_disc])
            self.assertTrue(failed, name)
            self.assertIn(name, out)
            os.remove(os.path.join(self.top, APP, "extra", name))

    def test_each_games_own_disc_layout_is_refused_by_name_and_folder(self):
        layout = (["art", "notes.txt"], ["*.pak"])
        self.kit()
        for rel in ("extra/level1.PAK", "extra/notes.txt", "extra/art/a.tex", "games/g/Art/sub/b.tex"):
            scan.failed = False
            self.put(rel)
            failed, out = self.run_check(scan.check_names, [self.empty_disc], layout)
            self.assertTrue(failed, rel)
            self.assertIn(rel, out)
            os.remove(os.path.join(self.top, APP, rel))
        scan.failed = False
        self.put("extra/artwork/c.txt")                      # a folder name that only starts like one
        self.assertEqual(self.run_check(scan.check_names, [self.empty_disc], layout), (False, ""))

    def test_only_the_repos_own_tool_file_may_lie_in_a_folder_named_like_one_on_the_disc(self):
        """A disc with a folder `data`, and the lifter's own recomp/data/ in the kit: that file passes only while it is
        the tracked file it was staged from, byte for byte."""
        repo = os.path.join(self._tmp.name, "repo")
        own = os.path.join(repo, "engine/xboxrecomp/tools/recomp/data")
        os.makedirs(own)
        for name in ("names.txt", "untracked.txt", "level.pak"):
            with open(os.path.join(own, name), "w") as f:
                f.write("own")
        for cmd in (["init", "-q"], ["add", "engine/xboxrecomp/tools/recomp/data/names.txt",
                                     "engine/xboxrecomp/tools/recomp/data/level.pak"]):
            subprocess.run(["git", "-C", repo] + cmd, check=True)
        subprocess.run(["git", "-C", repo, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "t"], check=True)
        layout = (["data"], ["*.pak"])
        tool = "lift/tools/recomp/data/"
        for rel, text, refused in ((tool + "names.txt", "own", False),
                                   (tool + "names.txt", "owN", True),              # one byte changed
                                   (tool + "untracked.txt", "own", True),
                                   (tool + "extra.txt", "own", True),              # no such file in the repo
                                   (tool + "level.pak", "own", True),              # the other name checks still hold
                                   ("data/names.txt", "own", True),                # a disc folder copied into the kit
                                   ("extra/" + tool + "names.txt", "own", True)):  # not where the kit has its tools
            with self.subTest(rel=rel, text=text):
                scan.failed = False
                self.put(rel, text)
                failed, out = self.run_check(scan.check_names, [self.empty_disc], layout, repo)
                self.assertEqual(failed, refused, out)
                os.remove(os.path.join(self.top, APP, rel))
        with open(os.path.join(own, "names.txt"), "w") as f:                       # the source itself was overwritten
            f.write("disc")
        for staged in (False, True):
            if staged:
                subprocess.run(["git", "-C", repo, "add", "-A"], check=True)
            scan.failed = False
            self.put(tool + "names.txt", "disc")
            self.assertTrue(self.run_check(scan.check_names, [self.empty_disc], layout, repo)[0])
        shutil.rmtree(os.path.join(repo, ".git"))                                  # not a repository: nothing is excused
        scan.failed = False
        self.put(tool + "names.txt", "own")
        self.assertTrue(self.run_check(scan.check_names, [self.empty_disc], layout, repo)[0])

    def test_the_repos_games_disc_layouts_are_refused_through_their_game_json(self):
        self.kit()
        layout = scan.game_patterns.load(os.path.join(HERE, ".."))   # fails when the repo has no game
        top, data = layout
        rels = ["extra/" + name for name in (sample(p, path_ok=False) for p in data) if name]
        rels += ["extra/%s/a.bin" % name for name in top if name != "default.xbe"]
        for rel in rels:
            scan.failed = False
            self.put(rel)
            failed, out = self.run_check(scan.check_names, [self.empty_disc], layout)
            self.assertTrue(failed, rel)
            os.remove(os.path.join(self.top, APP, rel))

    def test_a_clean_kit_has_no_bad_names(self):
        self.kit()
        self.assertEqual(self.run_check(scan.check_names, [self.empty_disc]), (False, ""))

    def test_only_the_installers_own_icon_may_be_there(self):
        self.kit()
        app = APP.split("/")[0] + "/Contents/Resources/"
        repo = os.path.join(self._tmp.name, "repo")
        os.makedirs(os.path.join(repo, "installer"))
        for name, color in (("own", "blue"), ("foreign", "red")):
            with open(os.path.join(repo, "installer", "icon.svg"), "w") as f:
                f.write('<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024"><rect width="1024" height="1024" fill="%s"/></svg>' % color)
            if name == "own":
                icon = os.path.join(self.top, app + "icon.icns")
                subprocess.run(["/bin/bash", os.path.join(HERE, "..", "installer", "dmg", "make_icon.sh"),
                                os.path.join(repo, "installer", "icon.svg"), icon], check=True)
                check = lambda: self.run_check(scan.check_names, [self.empty_disc], ((), ()), repo, scan.own_icon.find(self.top, repo))
                self.assertEqual(check(), (False, ""))
                self.put("/" + app + "game.icns")
                failed, out = check()
                self.assertTrue(failed)
                self.assertNotIn("/icon.icns", out)
                os.remove(os.path.join(self.top, app + "game.icns"))
                scan.failed = False
        failed, out = check()               # the drawing is another one now
        self.assertTrue(failed)
        self.assertIn("/icon.icns", out)

    def disc_with_title(self, title_id):
        folder = tempfile.mkdtemp(dir=self._tmp.name)
        xbe = bytearray(0x200)
        xbe[0:4] = b"XBEH"
        xbe[0x104:0x108] = (0x10000).to_bytes(4, "little")      # base
        xbe[0x118:0x11C] = (0x10100).to_bytes(4, "little")      # certificate at file offset 0x100
        xbe[0x108:0x10C] = (0x200).to_bytes(4, "little")
        xbe[0x100 + 8:0x100 + 12] = title_id.to_bytes(4, "little")
        with open(os.path.join(folder, "default.xbe"), "wb") as f:
            f.write(bytes(xbe))
        return scan.Disc(folder)

    def test_every_kit_file_the_install_runs_is_required(self):
        for missing in ("mac/build_game.sh", "mac/assemble_app.sh", "lift/templates/x.h", "libs/libSDL3.0.dylib",
                        "VERSION"):
            scan.failed = False
            self.kit(files=[f for f in SHARED if f != missing])
            failed, out = self.run_check(scan.check_kit_layout)
            self.assertTrue(failed, missing)
            shutil.rmtree(self.top)

    def test_every_ready_game_needs_its_own_disc(self):
        self.kit()
        self.assertEqual(self.run_check(scan.check_discs, [self.disc_with_title(0x454D0009)]), (False, ""))
        scan.failed = False
        failed, out = self.run_check(scan.check_discs, [self.disc_with_title(0x454D0020)])
        self.assertTrue(failed)
        self.assertIn("454D0009", out)


if __name__ == "__main__":
    unittest.main()


class CodeWindows(unittest.TestCase):
    """Which 64-byte slices of a disc's code count as the game's own: not padding, not counting tables."""

    def test_counting_tables_are_not_code(self):
        # FlatOut's WMA decoder section holds 16-bit counting tables (0x64, 0x65, ...) that other binaries hold too
        words = b"".join((0x64 + i).to_bytes(2, "little") for i in range(32))
        bytes_up = bytes(range(0x20, 0x60))
        dwords = b"".join((7 + 3 * i).to_bytes(4, "little") for i in range(16))
        for table in (words, bytes_up, dwords):
            self.assertEqual(scan.code_windows(table + b"\0" * 8), [], table[:8].hex())

    def test_real_code_is_kept(self):
        code = bytes.fromhex("558bec83ec18535657894dfc8b45088b4d0c8955f48b5510c745f800000000eb098b45f883c001"
                             "8945f88b4df83b4d147d2a8b55088b45f88d0c828b55fc8b02")
        self.assertEqual(len(scan.code_windows(code + b"\0" * 8)), 1)
