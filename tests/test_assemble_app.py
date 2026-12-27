# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests of mac/assemble_app.sh: the app's name, bundle id, executable and icon come from game.json.
codesign is replaced by a stub on PATH. Run: python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import json
import os
import plistlib
import subprocess
import tempfile
import unittest

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "mac", "assemble_app.sh")


class Assemble(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.t = self._tmp.name
        stubs = os.path.join(self.t, "stubs")
        os.makedirs(stubs)
        with open(os.path.join(stubs, "codesign"), "w") as f:
            f.write("#!/bin/bash\nexit 0\n")
        os.chmod(os.path.join(stubs, "codesign"), 0o755)
        self.env = dict(os.environ, PATH=stubs + ":" + os.environ["PATH"])
        libs = os.path.join(self.t, "libs")
        os.makedirs(libs)
        for name in ("libSDL2-2.0.0.dylib", "libSDL3.0.dylib"):
            open(os.path.join(libs, name), "w").close()
        self.libs = libs
        self.binary = os.path.join(self.t, "bin")
        open(self.binary, "w").close()
        self.game = os.path.join(self.t, "game.json")
        with open(self.game, "w") as f:
            json.dump({"id": "gx", "title": "Game X", "bundle_id": "org.example.gx"}, f)
        self.app = os.path.join(self.t, "Game X.app")

    def run_script(self, icon):
        return subprocess.run(["/bin/bash", SCRIPT, self.game, self.binary, self.libs, icon, self.app, "1.2"],
                              env=self.env, capture_output=True, text=True)

    def test_names_come_from_game_json(self):
        r = self.run_script("-")
        self.assertEqual(r.returncode, 0, r.stderr)
        with open(os.path.join(self.app, "Contents", "Info.plist"), "rb") as f:
            info = plistlib.load(f)
        self.assertEqual((info["CFBundleName"], info["CFBundleDisplayName"], info["CFBundleIdentifier"]),
                         ("Game X", "Game X", "org.example.gx"))
        self.assertEqual((info["CFBundleExecutable"], info["CFBundleIconFile"], info["CFBundleShortVersionString"]),
                         ("gx", "gx", "1.2"))
        self.assertEqual(info["LSApplicationCategoryType"], "public.app-category.games")   # game.json names none
        self.assertTrue(os.path.isfile(os.path.join(self.app, "Contents", "MacOS", "gx")))

    def plist(self, title):
        with open(self.game, "w") as f:
            json.dump({"id": "gx", "title": title, "bundle_id": "org.example.gx"}, f)
        r = self.run_script("-")
        self.assertEqual(r.returncode, 0, r.stderr)
        with open(os.path.join(self.app, "Contents", "Info.plist"), "rb") as f:
            return plistlib.load(f)

    def test_the_whole_plist(self):
        self.assertEqual(self.plist("Game X"), {
            "CFBundleName": "Game X", "CFBundleDisplayName": "Game X", "CFBundleIdentifier": "org.example.gx",
            "CFBundleExecutable": "gx", "CFBundleIconFile": "gx", "CFBundlePackageType": "APPL",
            "CFBundleShortVersionString": "1.2", "CFBundleVersion": "1.2", "LSMinimumSystemVersion": "15.0",
            "LSApplicationCategoryType": "public.app-category.games", "NSHighResolutionCapable": True,
            "GCSupportsControllerUserInteraction": True})

    def test_a_title_with_xml_characters(self):
        title = "Someone's Game & <More>"
        info = self.plist(title)
        self.assertEqual((info["CFBundleName"], info["CFBundleDisplayName"]), (title, title))

    def test_the_category_comes_from_game_json(self):
        with open(self.game, "w") as f:
            json.dump({"id": "gx", "title": "Game X", "bundle_id": "org.example.gx",
                       "category": "public.app-category.puzzle-games"}, f)
        r = self.run_script("-")
        self.assertEqual(r.returncode, 0, r.stderr)
        with open(os.path.join(self.app, "Contents", "Info.plist"), "rb") as f:
            self.assertEqual(plistlib.load(f)["LSApplicationCategoryType"], "public.app-category.puzzle-games")

    def test_the_icon_gets_the_games_id(self):
        icon = os.path.join(self.t, "any.icns")
        open(icon, "w").close()
        self.assertEqual(self.run_script(icon).returncode, 0)
        self.assertTrue(os.path.isfile(os.path.join(self.app, "Contents", "Resources", "gx.icns")))

    def frameworks(self):
        return sorted(os.listdir(os.path.join(self.app, "Contents", "Frameworks")))

    def test_the_default_libraries(self):
        self.assertEqual(self.run_script("-").returncode, 0)
        self.assertEqual(self.frameworks(), ["libSDL2-2.0.0.dylib", "libSDL3.dylib"])

    def with_frameworks(self, names):
        with open(self.game, "w") as f:
            json.dump({"id": "gx", "title": "Game X", "bundle_id": "org.example.gx", "frameworks": names}, f)
        return self.run_script("-")

    def test_the_libraries_a_game_lists(self):
        open(os.path.join(self.libs, "libMoltenVK.dylib"), "w").close()
        r = self.with_frameworks(["libSDL3.0.dylib", "libMoltenVK.dylib"])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(self.frameworks(), ["libMoltenVK.dylib", "libSDL3.0.dylib"])   # their own names, no SDL2

    def test_a_listed_library_that_is_missing_or_a_path_is_refused(self):
        for names in (["libNone.dylib"], ["../bin"], ["libSDL3.0.dylib", ""], [], "libSDL3.0.dylib"):
            with self.subTest(names=names):
                self.assertNotEqual(self.with_frameworks(names).returncode, 0)
                self.assertFalse(os.path.exists(self.app))

    def test_a_game_json_without_a_title_is_refused(self):
        with open(self.game, "w") as f:
            json.dump({"id": "gx", "bundle_id": "b"}, f)
        self.assertNotEqual(self.run_script("-").returncode, 0)


if __name__ == "__main__":
    unittest.main()
