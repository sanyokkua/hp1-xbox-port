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
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("dmg_scan", os.path.join(HERE, "dmg_scan.py"))
scan = importlib.util.module_from_spec(spec)
spec.loader.exec_module(scan)

APP = "Game Installer.app/Contents/Resources/kit"
SHARED = ["bin/probe", "bin/install_steps.sh", "mac/xdvdfs.py", "mac/xbe_check.py", "mac/copy_disc.py", "mac/migrate_settings.py",
          "mac/build_game.sh", "mac/assemble_app.sh", "lift/tools/x.py", "lift/templates/x.h",
          "py/capstone/__init__.py", "libs/libSDL2-2.0.0.dylib", "libs/libSDL3.0.dylib", "VERSION"]
READY = ["lift/seed_functions.json", "lift/hooks.c", "lift/lift.env", "lib/link.txt", "lib/cflags.txt"]


class Scan(unittest.TestCase):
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

    def test_a_complete_kit_passes(self):
        self.kit()
        self.assertEqual(self.run_check(scan.check_kit_layout), (False, ""))

    def test_a_ready_game_without_its_libraries_fails(self):
        self.kit()
        os.remove(os.path.join(self.top, APP, "games/g/lib/link.txt"))
        failed, out = self.run_check(scan.check_kit_layout)
        self.assertTrue(failed)
        self.assertIn("games/g/lib/link.txt", out)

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

    def test_a_clean_kit_has_no_bad_names(self):
        self.kit()
        self.assertEqual(self.run_check(scan.check_names, [self.empty_disc]), (False, ""))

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
