# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests of games/hp1/installer/migrate_settings.py: 0.1.x settings.ini to the 0.2 settings menu's keys, once, with a backup.

Run: /usr/bin/python3 -IB -m unittest discover -s games/hp1/tests -p 'test_*.py'
"""
import os
import re
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "installer"))
import migrate_settings as ms  # noqa: E402

TOOL = os.path.join(HERE, "..", "installer", "migrate_settings.py")
OPTIONS = os.path.join(HERE, "..", "options.cpp")
ENGINE_ROWS = os.path.join(HERE, "..", "..", "common", "engine_rows.inc")

# the keys and values of a real 0.1.5 run's "[overlay] settings:" line (the defaults of 0.1.x)
OLD_DEFAULTS = ("fullscreen=1\nscale=300\npicture=fit\nfxaa=1\naniso=16\neffects=bloom\ngamma=original\nvolume=100\n"
                "vibration=100\nkeyboard=1\nskip_logos=0\nskip_cutscenes=0\nfast_saves=0\nfps_counter=0\n")
# the same file after the player changed two settings (0.1.x wrote every key once any one changed)
OLD_CHANGED = OLD_DEFAULTS.replace("scale=300", "scale=400").replace("gamma=original", "gamma=warm")


def read(path):
    with open(path) as f:
        return f.read()


class Convert(unittest.TestCase):
    def test_values_left_at_the_0_1_default_take_the_0_2_default(self):
        """Owner's decision (2026-12-19): only what the player changed in 0.1 is carried over."""
        self.assertEqual(ms.convert(ms.read_ini(OLD_DEFAULTS)), ([], []))
        new, left = ms.convert(ms.read_ini(OLD_CHANGED))
        self.assertEqual(new, [("HP1_SCALE", "400"), ("RECOMP_GAMMA", "warm")])
        self.assertEqual(left, [])
        # the same value written another way is still the default
        self.assertEqual(ms.convert(ms.read_ini("picture=FIT\nfxaa=on\nvibration=100.0\n")), ([], []))

    def test_a_file_all_at_0_1_defaults_is_left_alone(self):
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "settings.ini"), "w") as f:
                f.write(OLD_DEFAULTS)
            self.assertEqual(ms.migrate(d), [])
            self.assertFalse(os.path.exists(os.path.join(d, "settings-0.1.ini")))

    def test_changed_values(self):
        old = ms.read_ini("fullscreen=0\nscale=150\npicture=fill\naniso=0\neffects=ssao\nvolume=44\nvibration=0\n"
                          "keyboard=2\nskip_logos=1\nfast_saves=1\nfps_counter=1\n")
        new = dict(ms.convert(old)[0])
        self.assertEqual(new["RECOMP_FULLSCREEN"], "0")
        self.assertEqual(new["HP1_SCALE"], "200")          # 1.5x: halves go up
        self.assertEqual(new["RECOMP_SCREEN"], "screen")
        self.assertEqual(new["HP1_ANISO"], "1")            # Off
        self.assertEqual(new["RECOMP_EFFECTS"], "bloom")   # no AO in 0.2
        self.assertEqual(new["RECOMP_VOLUME"], "40")
        self.assertEqual(new["RECOMP_VIBRATION"], "0")
        self.assertEqual(new["RECOMP_KEYBOARD"], "2")
        self.assertEqual(new["HP1_SKIP_SAVE_MESSAGES"], "1")

    def test_scale_steps(self):
        self.assertEqual([ms.scale(v) for v in ("100", "150", "200", "300", "400", "1000", "0", "x")],
                         ["100", "200", "200", "300", "400", "800", None, None])

    def test_unknown_keys_and_values_are_left_out(self):
        new, left = ms.convert(ms.read_ini("gamma=purple\nframe_rate=60\npicture=wide\nscale=400\n"))
        self.assertEqual(new, [("HP1_SCALE", "400")])
        self.assertEqual(left, ["frame_rate", "gamma", "picture"])

    def test_every_value_written_is_a_choice_of_the_0_2_row(self):
        """The overlay drops a value that is not one of its row's choices; each mapped value must be one."""
        src = read(OPTIONS) + read(ENGINE_ROWS)
        arrays = dict(re.findall(r'k_(\w+)\[[^\]]*\]\s*=\s*\{([^}]*)\}', src))
        rows = re.findall(r'"([A-Z0-9_]+)",\s*k_(\w+),\s*\w+', src)
        choices = {key: re.findall(r'"([^"]*)"', arrays[arr]) for key, arr in rows if arr in arrays}
        samples = ms.read_ini(OLD_DEFAULTS + "scale=150\npicture=fill\naniso=2\neffects=off\nvolume=7\nkeyboard=0\n")
        for old_key, (new_key, fn) in ms.MAP.items():
            self.assertIn(new_key, choices, new_key)
            for value in {samples[old_key], "0", "1", "100", "fit", "fill", "off", "on", "bloom", "warm", "2", "8"}:
                v = fn(value)
                if v is not None:
                    self.assertIn(v, choices[new_key], "%s=%s -> %s=%s" % (old_key, value, new_key, v))


class Migrate(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.player = self._tmp.name
        self.ini = os.path.join(self.player, "settings.ini")
        self.backup = os.path.join(self.player, "settings-0.1.ini")

    def run_tool(self, code=0):
        r = subprocess.run(["/usr/bin/python3", "-IB", TOOL, self.player], capture_output=True, text=True)
        self.assertEqual(r.returncode, code, r.stderr)   # 1: an I/O error, the install keeps its pending mark
        return r.stdout.splitlines()

    def write(self, text):
        with open(self.ini, "w") as f:
            f.write(text)

    def test_the_copy_before_the_swap_is_taken_once_read_by_the_move_and_then_deleted(self):
        copy = self.ini + ".v01"
        self.write(OLD_CHANGED)
        snap = ["/usr/bin/python3", "-IB", TOOL, "--snapshot", self.player]
        self.assertEqual(subprocess.run(snap).returncode, 0)
        self.write("; Harry Potter Sorcerer's Stone\nHP1_SCALE=800\n")       # the new app's file
        self.assertEqual(subprocess.run(snap).returncode, 0)                  # an earlier copy is kept
        self.assertEqual(read(copy), OLD_CHANGED)
        self.run_tool()
        self.assertNotIn("HP1_SCALE=800", read(self.ini))
        self.assertEqual(read(self.backup), OLD_CHANGED)
        self.assertFalse(os.path.exists(copy))
        self.assertEqual(subprocess.run(snap).returncode, 0)                  # a later install: copy of the 0.2 file
        self.assertEqual(self.run_tool(), [])                                 # nothing to move; the copy goes
        self.assertFalse(os.path.exists(copy))

    def test_moves_once_and_keeps_a_backup(self):
        self.write(OLD_CHANGED + "frame_rate=60\n")
        out = self.run_tool()
        self.assertEqual(len(out), 1)
        self.assertTrue(out[0].startswith("LOG Settings of the earlier version moved"), out)
        self.assertIn("left out: frame_rate", out[0])
        self.assertEqual(read(self.backup), OLD_CHANGED + "frame_rate=60\n")
        new = read(self.ini)
        self.assertTrue(new.startswith("; Harry Potter Sorcerer's Stone\n"))
        self.assertIn("HP1_SCALE=400\n", new)
        self.assertNotIn("RECOMP_SCREEN", new)                 # Fit was the 0.1 default: 0.2's Screen applies
        self.assertNotIn("frame_rate", new)
        # once: a second run (the player changed a setting since) changes nothing
        self.write(new + "HP1_SCALE=800\n")
        self.assertEqual(self.run_tool(), [])
        self.assertIn("HP1_SCALE=800", read(self.ini))

    def test_a_0_2_file_is_left_alone(self):
        self.write("; Harry Potter Sorcerer's Stone\nHP1_SCALE=400\nscale=100\n")
        self.assertEqual(self.run_tool(), [])
        self.assertFalse(os.path.exists(self.backup))

    def test_no_file_or_no_known_key(self):
        self.assertEqual(self.run_tool(), [])
        self.write("something=1\n")
        self.assertEqual(self.run_tool(), [])
        self.assertFalse(os.path.exists(self.backup))

    def test_an_existing_backup_is_never_overwritten_and_a_stopped_run_is_finished(self):
        with open(self.backup, "w") as f:      # a run that stopped after the backup: the file is still 0.1
            f.write(OLD_CHANGED)
        self.write(OLD_CHANGED)
        self.assertEqual(len(self.run_tool()), 1)
        self.assertEqual(read(self.backup), OLD_CHANGED)
        self.assertIn("HP1_SCALE=400", read(self.ini))

    def test_a_folder_that_cannot_be_written_logs_and_exits_1(self):
        self.write(OLD_CHANGED)
        os.chmod(self.player, 0o555)
        self.addCleanup(os.chmod, self.player, 0o755)
        out = self.run_tool(1)
        self.assertEqual(len(out), 1)
        self.assertTrue(out[0].startswith("LOG The settings of the earlier version could not be moved"), out)
        self.assertEqual(read(self.ini), OLD_CHANGED)
        self.assertFalse(os.path.exists(self.backup))
        os.chmod(self.player, 0o755)                # the next run tries again
        self.assertEqual(len(self.run_tool()), 1)
        self.assertIn("HP1_SCALE=400", read(self.ini))


    def test_a_failed_write_after_the_backup_is_retried_next_time(self):
        """The marker is the result: settings.ini in 0.2 form, put in place whole (a rename) as the last act, so a
        failure at any point before leaves the 0.1 file, and the next install moves it."""
        self.write(OLD_CHANGED)
        os.mkdir(self.ini + ".migrate.tmp")         # the new file cannot be written
        out = self.run_tool(1)
        self.assertTrue(out[0].startswith("LOG The settings of the earlier version could not be moved"), out)
        self.assertEqual(read(self.ini), OLD_CHANGED)
        self.assertEqual(read(self.backup), OLD_CHANGED)
        os.rmdir(self.ini + ".migrate.tmp")
        self.assertEqual(len(self.run_tool()), 1)
        self.assertIn("HP1_SCALE=400", read(self.ini))
        self.assertEqual(read(self.backup), OLD_CHANGED)
        self.assertEqual(self.run_tool(), [])        # and then once only


if __name__ == "__main__":
    unittest.main()
