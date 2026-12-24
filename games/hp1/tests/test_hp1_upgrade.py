# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""HP1's own upgrade from 0.1.x (games/hp1/installer/), run by the shared installer/install_steps.sh.

Run: /usr/bin/python3 -IB -m unittest discover -s games/hp1/tests -p 'test_*.py'
"""
import os
import shutil
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tests"))
from test_install_steps import SCRIPT, Base, bash, read, write  # noqa: E402


class OldLayout(Base):
    """HP1 0.1.x's saves in the data folder, its settings.ini and its build/ folder, moved once after the swap
    (games/hp1/installer/migrate.sh, run by the shared migrate_old_layout)."""

    def setUp(self):
        super().setUp()
        kit = os.path.join(self.t, "kit")
        write(os.path.join(kit, "games", "hp1", "game.json"), '{"title": "Harry Potter Sorcerer\'s Stone"}')
        shutil.copytree(os.path.join(os.path.dirname(SCRIPT), "..", "games", "hp1", "installer"),
                        os.path.join(kit, "games", "hp1", "installer"))   # HP1's own migration (make_dmg.sh ships it)
        self.env = dict(self.env, PORT_KIT=kit, PORT_GAME="hp1")
        self.root = os.path.join(self.env["HOME"], "Library", "Application Support", "Harry Potter Sorcerer's Stone")

    def test_saves_settings_and_build_folder(self):
        data, saves = self.env["PORT_DATA"], self.env["PORT_SAVES"]
        write(os.path.join(data, "UDATA", "45410037", "TitleMeta.xbx"), "old meta")
        write(os.path.join(data, "UDATA", "45410037", "SAVE1", "SaveMeta.xbx"), "save one")
        write(os.path.join(data, "TDATA", "45410037", "t.bin"), "t")
        write(os.path.join(saves, "xboxrecomp", "UDATA", "45410037", "TitleMeta.xbx"), "new meta")
        write(os.path.join(saves, "xboxrecomp", "UserData", "u.sav"), "u")
        write(os.path.join(self.root, "player", "settings.ini"), "scale=150\npicture=fill\n")
        write(os.path.join(self.root, "build", "progress.txt"), "100")
        rc, out = bash("migrate_old_layout", self.env)
        self.assertEqual(rc, 0, out)
        self.assertTrue(all(l.startswith("LOG ") for l in out), out)
        u = os.path.join(saves, "xboxrecomp", "UDATA", "45410037")
        self.assertEqual(read(os.path.join(u, "SAVE1", "SaveMeta.xbx")), "save one")
        self.assertEqual(read(os.path.join(u, "TitleMeta.xbx")), "new meta")                 # never overwritten
        self.assertEqual(read(os.path.join(data, "UDATA", "45410037", "TitleMeta.xbx")), "old meta")   # kept there
        self.assertEqual(read(os.path.join(saves, "xboxrecomp", "TDATA", "45410037", "t.bin")), "t")
        self.assertFalse(os.path.exists(os.path.join(data, "TDATA")))                          # emptied, removed
        self.assertEqual(read(os.path.join(saves, "xboxrecomp", "UserData", "u.sav")), "u")
        self.assertIn("HP1_SCALE=200", read(os.path.join(self.root, "player", "settings.ini")))
        self.assertTrue(os.path.exists(os.path.join(self.root, "player", "settings-0.1.ini")))
        self.assertFalse(os.path.exists(os.path.join(self.root, "build")))
        # once: a second run finds nothing to do
        rc, out = bash("migrate_old_layout", self.env)
        self.assertEqual(rc, 0)
        self.assertTrue(all("Kept" in l for l in out), out)

    def test_saves_that_cannot_be_moved_stay_pending_and_the_next_install_moves_them(self):
        data, saves = self.env["PORT_DATA"], self.env["PORT_SAVES"]
        write(os.path.join(data, "UDATA", "45410037", "SAVE1", "SaveMeta.xbx"), "save one")
        write(os.path.join(saves, "xboxrecomp"), "a file where the save folder goes")
        write(os.path.join(self.root, "player", "keep.txt"))
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        os.makedirs(os.path.dirname(self.env["PORT_APP"]))
        rc, out = bash("step_finish", self.env)
        self.assertEqual(rc, 0, out)
        self.assertTrue(os.path.exists(os.path.join(data, "UDATA", "45410037", "SAVE1", "SaveMeta.xbx")))   # stayed
        self.assertTrue(os.path.exists(os.path.join(self.root, "migrate.pending")))
        os.remove(os.path.join(saves, "xboxrecomp"))
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        rc, out = bash("step_finish", self.env)
        self.assertEqual(rc, 0, out)
        self.assertEqual(read(os.path.join(saves, "xboxrecomp", "UDATA", "45410037", "SAVE1", "SaveMeta.xbx")), "save one")
        self.assertFalse(os.path.exists(os.path.join(self.root, "migrate.pending")))

    def hook(self):
        """HP1's own migration script, run as install_steps.sh runs it; its exit code."""
        env = dict(os.environ, **self.env, PLAYER_ROOT=self.root)
        script = os.path.join(self.env["PORT_KIT"], "games", "hp1", "installer", "migrate.sh")
        r = subprocess.run(["/bin/bash", script, "0.1.5"], env=env, capture_output=True, text=True)
        return r.returncode, r.stdout.splitlines()

    def test_settings_the_new_app_wrote_after_a_failed_migration_do_not_hide_the_old_ones(self):
        """The swapped app may write settings.ini on quit before the retry: the retry reads the copy taken before the
        swap (player/settings.ini.v01), which goes only after the settings moved."""
        player = os.path.join(self.root, "player")
        ini = os.path.join(player, "settings.ini")
        write(ini, "scale=150\npicture=fill\n")
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        os.makedirs(os.path.dirname(self.env["PORT_APP"]))
        blocker = ini + ".migrate.tmp"
        os.makedirs(blocker)                              # the settings move fails: its new file cannot be written
        rc, out = bash("step_finish", self.env)
        self.assertEqual(rc, 0, out)
        self.assertTrue(os.path.exists(os.path.join(self.root, "migrate.pending")))
        self.assertEqual(read(ini + ".v01"), "scale=150\npicture=fill\n")
        write(ini, "; Harry Potter Sorcerer's Stone\nHP1_SCALE=800\n")   # the new app quits and writes its settings
        os.rmdir(blocker)
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        rc, out = bash("step_finish", self.env)
        self.assertEqual(rc, 0, out)
        self.assertIn("HP1_SCALE=200", read(ini))         # 0.1.x scale=150, not the new app's 800
        self.assertIn("RECOMP_SCREEN=screen", read(ini))
        self.assertFalse(os.path.exists(ini + ".v01"))
        self.assertFalse(os.path.exists(os.path.join(self.root, "migrate.pending")))

    def test_an_unreadable_save_folder_is_a_failure(self):
        udata = os.path.join(self.env["PORT_DATA"], "UDATA")
        write(os.path.join(udata, "45410037", "s.sav"), "s")
        os.chmod(udata, 0)
        self.addCleanup(lambda: os.path.exists(udata) and os.chmod(udata, 0o755))
        if os.access(udata, os.R_OK):
            self.skipTest("running as root")
        self.assertEqual(self.hook()[0], 1)
        os.chmod(udata, 0o755)
        self.assertEqual(self.hook()[0], 0)
        self.assertTrue(os.path.exists(os.path.join(self.env["PORT_SAVES"], "xboxrecomp", "UDATA", "45410037", "s.sav")))

    def test_an_old_build_folder_that_cannot_be_removed_is_a_failure(self):
        locked = os.path.join(self.root, "build", "sub")
        write(os.path.join(locked, "f.o"), "o")
        os.chmod(locked, 0o555)
        self.addCleanup(lambda: os.path.exists(locked) and os.chmod(locked, 0o755))
        code, out = self.hook()
        self.assertEqual(code, 1, out)
        os.chmod(locked, 0o755)
        self.assertEqual(self.hook()[0], 0)
        self.assertFalse(os.path.exists(os.path.join(self.root, "build")))

    def test_a_target_inside_the_old_build_folder_keeps_it(self):
        build = os.path.join(self.root, "build")
        write(os.path.join(build, "saves", "s.sav"), "s")
        rc, _ = bash("migrate_old_layout", dict(self.env, PORT_SAVES=os.path.join(build, "saves")))
        self.assertEqual(rc, 0)
        self.assertTrue(os.path.exists(os.path.join(build, "saves", "s.sav")))

    def test_a_target_inside_the_old_build_folder_written_in_another_case_keeps_it(self):
        """The Mac's volume ignores case: <player folder>/Build/saves is inside build/."""
        build = os.path.join(self.root, "build")
        write(os.path.join(build, "saves", "s.sav"), "s")
        if not os.path.exists(os.path.join(self.root, "Build")):
            self.skipTest("a case-sensitive volume")
        rc, _ = bash("migrate_old_layout", dict(self.env, PORT_SAVES=os.path.join(self.root, "Build", "saves")))
        self.assertEqual(rc, 0)
        self.assertTrue(os.path.exists(os.path.join(build, "saves", "s.sav")))

    def test_a_fresh_install_has_nothing_to_move(self):
        os.makedirs(self.env["PORT_DATA"])
        self.assertEqual(bash("migrate_old_layout", self.env), (0, []))
        self.assertFalse(os.path.exists(self.env["PORT_SAVES"]))

    def test_finish_moves_after_the_swap(self):
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        write(os.path.join(self.env["PORT_DATA"], "UDATA", "s.sav"), "s")
        os.makedirs(os.path.dirname(self.env["PORT_APP"]))   # the installer makes the app's folder
        rc, out = bash("step_finish", self.env)
        self.assertEqual(rc, 0, out)
        self.assertEqual(out[0], "CREATED " + self.env["PORT_APP"])
        self.assertTrue(os.path.exists(os.path.join(self.env["PORT_SAVES"], "xboxrecomp", "UDATA", "s.sav")))


if __name__ == "__main__":
    unittest.main()
