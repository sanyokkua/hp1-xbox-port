# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests of tools/kit.py: the game's ninja target, the compile flags and the link line read from ninja's commands.
Run: python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import importlib.util
import os
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("kit", os.path.join(HERE, "..", "tools", "kit.py"))
kit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(kit)

COMMANDS = [
    "/usr/bin/cc -DX=1 -I/src/inc -isystem /sdk -O2 -MD -MT a.o -MF a.d -o CMakeFiles/foo_recomp.dir/gen/recomp_0000.c.o"
    " -c /b/gen/foo/recomp_0000.c",
    "cd /b && /usr/bin/c++ -O2 -arch arm64 CMakeFiles/foo_recomp.dir/src/boot.c.o "
    "CMakeFiles/foo_recomp.dir/b/gen/foo/recomp_0000.c.o -o foo_recomp libx.a -Wl,-force_load,liby.a "
    "/deps/libSDL3.dylib -framework Metal -Wl,-rpath,/x",
]


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


class Target(unittest.TestCase):
    def repo(self, cmake):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        write(os.path.join(tmp.name, "games", "foo", "game.cmake"), cmake)
        return tmp.name

    def test_the_target_is_read_from_game_cmake(self):
        self.assertEqual(kit.game_target("foo", self.repo("set(GAME_TARGET foo_recomp)\n")), "foo_recomp")

    def test_another_target_name_is_refused(self):
        with self.assertRaises(SystemExit) as e:
            kit.game_target("foo", self.repo("set(GAME_TARGET bar_recomp)\n"))
        self.assertIn("expected foo_recomp", str(e.exception))

    def test_a_missing_game_is_refused(self):
        with self.assertRaises(SystemExit):
            kit.game_target("nope", self.repo(""))

    def test_the_real_games_name_their_targets_by_id(self):
        games = os.path.join(HERE, "..", "games")
        for gid in os.listdir(games):
            if os.path.isfile(os.path.join(games, gid, "game.cmake")):
                self.assertEqual(kit.game_target(gid), gid + "_recomp")


class Commands(unittest.TestCase):
    def test_chunk_flags_drop_includes_and_dependency_output(self):
        self.assertEqual(kit.chunk_flags(COMMANDS), ["-DX=1", "-O2"])

    def test_link_words_cut_the_output(self):
        words = kit.link_words(COMMANDS)
        self.assertNotIn("-o", words)
        self.assertNotIn("foo_recomp", words)
        self.assertIn("libx.a", words)

    def test_link_inputs_are_rewritten_into_the_games_kit_folder(self):
        build = tempfile.TemporaryDirectory()
        lib = tempfile.TemporaryDirectory()
        self.addCleanup(build.cleanup)
        self.addCleanup(lib.cleanup)
        for rel in ("CMakeFiles/foo_recomp.dir/src/boot.c.o", "libx.a", "liby.a"):
            write(os.path.join(build.name, rel), "x")
        objects, rest, archives = kit.copy_link_inputs(build.name, lib.name, kit.link_words(COMMANDS),
                                                       "foo_recomp", "foo")
        self.assertEqual(objects, ["@KIT@/games/foo/lib/src_boot.c.o"])      # the lifted chunk is left out
        self.assertEqual(rest, ["@KIT@/games/foo/lib/libx.a", "-Wl,-force_load,@KIT@/games/foo/lib/liby.a",
                                "@FW@/libSDL3.dylib", "-framework", "Metal"])
        self.assertEqual(sorted(os.listdir(lib.name)), ["libx.a", "liby.a", "src_boot.c.o"])



class GameFiles(unittest.TestCase):
    def test_game_files_go_into_the_folder_main_made_fresh(self):
        games = os.path.join(HERE, "..", "games")
        ids = [g for g in os.listdir(games) if os.path.isfile(os.path.join(games, g, "game.cmake"))]
        self.assertTrue(ids)
        for gid in ids:
            own = [n for n in kit.GAME_FILES_OPTIONAL if os.path.exists(os.path.join(games, gid, n))]
            with self.subTest(game=gid), tempfile.TemporaryDirectory() as k:
                kit.fresh_dir(os.path.join(k, "games", gid, "lift"))   # as main() does first
                kit.copy_game_files(gid, k)
                self.assertEqual(sorted(os.listdir(os.path.join(k, "games", gid, "lift"))),
                                 sorted(list(kit.GAME_FILES) + own))

    def test_the_optional_lift_files_go_in_when_the_game_has_them(self):
        with tempfile.TemporaryDirectory() as repo, tempfile.TemporaryDirectory() as k:
            src = os.path.join(repo, "games", "g")
            os.makedirs(src)
            for name in kit.GAME_FILES + ("icall_caller_pop.json",):
                open(os.path.join(src, name), "w").close()
            kit.copy_game_files("g", k, repo=repo)
            self.assertIn("icall_caller_pop.json", os.listdir(os.path.join(k, "games", "g", "lift")))

    def test_a_builder_folder_called_gen_keeps_the_games_objects(self):
        cmds = ["cc -o x.o -c /b/gen/foo/recomp_0000.c",
                'cd "/Volumes/gen/A&&B" && c++ CMakeFiles/foo_recomp.dir/Volumes/gen/r/games/foo/hooks.c.o '
                'CMakeFiles/foo_recomp.dir/Volumes/gen/b/gen/foo/recomp_0000.c.o '
                'CMakeFiles/foo_recomp.dir/src/recomp_trace.c.o -o foo_recomp "/x/A&&B/libSDL3.dylib" && :']
        words = kit.link_words(cmds)
        self.assertEqual(words[-1], "/x/A&&B/libSDL3.dylib")
        kept = [w for w in words if w.endswith(".o") and not kit.LIFTED_OBJECT.match(os.path.basename(w))]
        self.assertEqual(kept, ["CMakeFiles/foo_recomp.dir/Volumes/gen/r/games/foo/hooks.c.o",
                                "CMakeFiles/foo_recomp.dir/src/recomp_trace.c.o"])

    def test_object_names_hold_no_builder_folder(self):
        # sources outside engine/ (games/<id>/) are built under their absolute path
        rel = "CMakeFiles/foo_recomp.dir/Users/someone/repo/games/foo/hooks.c.o"
        self.assertEqual(kit.object_name(rel, "foo_recomp"), "games_foo_hooks.c.o")
        self.assertEqual(kit.object_name("CMakeFiles/foo_recomp.dir/src/boot.c.o", "foo_recomp"), "src_boot.c.o")

if __name__ == "__main__":
    unittest.main()
