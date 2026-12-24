# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests of tools/game_patterns.py: each game's disc layout (games/<id>/game.json "copy" and "data_files"), read
fail-closed for tools/publish_check.sh and tests/dmg_scan.py.
Run: /usr/bin/python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import importlib.util
import json
import os
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "tools", "game_patterns.py")
spec = importlib.util.spec_from_file_location("game_patterns", TOOL)
gp = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gp)


class GamePatterns(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.repo = tmp.name
        self.game("gx", {"copy": ["default.xbe", "art"], "data_files": ["*.pak"]})
        os.makedirs(os.path.join(self.repo, "games", "common", "tests"))    # no game: no game.cmake, no game.json

    def game(self, gid, info, cmake=True, raw=None):
        d = os.path.join(self.repo, "games", gid)
        os.makedirs(d, exist_ok=True)
        if cmake:
            open(os.path.join(d, "game.cmake"), "w").close()
        if info is not None or raw is not None:
            with open(os.path.join(d, "game.json"), "w") as f:
                f.write(raw if raw is not None else json.dumps(info))

    def cli(self):
        r = subprocess.run(["/usr/bin/python3", "-IB", TOOL, self.repo], capture_output=True, text=True)
        return r.returncode, r.stdout.splitlines(), r.stderr

    def test_the_layout_of_every_game(self):
        self.game("gy", {"copy": ["cut"], "data_files": []})
        self.assertEqual(gp.load(self.repo), (["art", "cut", "default.xbe"], ["*.pak"]))
        self.assertEqual(self.cli(), (0, ["top art", "top cut", "top default.xbe", "data *.pak"], ""))

    def assert_refused(self, why):
        with self.assertRaises(gp.PatternError) as e:
            gp.load(self.repo)
        self.assertIn(why, str(e.exception))
        code, out, err = self.cli()
        self.assertEqual((code, out), (1, []))
        self.assertIn(why, err)

    def test_a_game_with_a_build_target_and_no_game_json(self):
        self.game("gz", None)
        self.assert_refused("games/gz/game.json")

    def test_a_game_json_that_does_not_parse(self):
        self.game("gx", None, raw="{ not json")
        self.assert_refused("games/gx/game.json")

    def test_a_missing_or_wrong_pattern_key(self):
        for info in ({"copy": ["a"]}, {"data_files": ["*.x"]}, {"copy": "a", "data_files": []},
                     {"copy": [""], "data_files": []}, {"copy": ["a"], "data_files": [3]}):
            self.game("gx", info)
            self.assert_refused("games/gx/game.json")

    def test_an_unreadable_game_json(self):
        path = os.path.join(self.repo, "games", "gx", "game.json")
        os.chmod(path, 0)
        self.addCleanup(os.chmod, path, 0o644)
        if os.access(path, os.R_OK):
            self.skipTest("running as root")
        self.assert_refused("games/gx/game.json")

    def test_a_game_folder_that_cannot_be_listed_or_searched(self):
        self.game("gy", {"copy": ["x"], "data_files": []})
        folder = os.path.join(self.repo, "games", "gy")
        self.addCleanup(os.chmod, folder, 0o755)
        for mode in (0, 0o644, 0o311):           # nothing, list but not enter, enter but not list
            os.chmod(folder, mode)
            self.assert_refused("games/gy")

    def test_no_games_folder_or_no_game(self):
        games = os.path.join(self.repo, "games")
        os.chmod(games, 0)
        self.addCleanup(os.chmod, games, 0o755)
        if not os.access(games, os.R_OK):
            self.assert_refused("games")
        os.chmod(games, 0o755)
        os.remove(os.path.join(games, "gx", "game.json"))
        os.remove(os.path.join(games, "gx", "game.cmake"))
        self.assert_refused("no game")


if __name__ == "__main__":
    unittest.main()
