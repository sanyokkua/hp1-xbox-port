# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests of mac/migrate_settings.py: 0.1.x settings.ini to the 0.2 settings menu's keys, once, with a backup.

Run: /usr/bin/python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import os
import re
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "mac"))
import migrate_settings as ms  # noqa: E402

TOOL = os.path.join(HERE, "..", "mac", "migrate_settings.py")
OPTIONS = os.path.join(HERE, "..", "games", "hp1", "options.cpp")
ENGINE_ROWS = os.path.join(HERE, "..", "games", "common", "engine_rows.inc")

# the keys and values of a real 0.1.5 run's "[overlay] settings:" line (the defaults of 0.1.x)
OLD_DEFAULTS = ("fullscreen=1\nscale=300\npicture=fit\nfxaa=1\naniso=16\neffects=bloom\ngamma=original\nvolume=100\n"
                "vibration=100\nkeyboard=1\nskip_logos=0\nskip_cutscenes=0\nfast_saves=0\nfps_counter=0\n")


def read(path):
    with open(path) as f:
        return f.read()


class Convert(unittest.TestCase):
    def test_defaults_of_0_1(self):
        new, left = ms.convert(ms.read_ini(OLD_DEFAULTS))
        self.assertEqual(dict(new), {
            "RECOMP_FULLSCREEN": "1", "HP1_SCALE": "300", "RECOMP_SCREEN": "4:3", "HP1_FXAA": "1", "HP1_ANISO": "16",
            "RECOMP_EFFECTS": "bloom", "RECOMP_GAMMA": "original", "RECOMP_VOLUME": "100", "RECOMP_VIBRATION": "1",
            "RECOMP_KEYBOARD": "1", "HP1_SKIP_LOGOS": "0", "HP1_SKIP_CUTSCENES": "0", "HP1_SKIP_SAVE_MESSAGES": "0",
            "RECOMP_FPS_COUNTER": "0"})
        self.assertEqual(left, [])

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
        new, left = ms.convert(ms.read_ini("gamma=purple\nframe_rate=60\npicture=wide\nscale=300\n"))
        self.assertEqual(new, [("HP1_SCALE", "300")])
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

    def run_tool(self):
        r = subprocess.run(["/usr/bin/python3", "-IB", TOOL, self.player], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.splitlines()

    def write(self, text):
        with open(self.ini, "w") as f:
            f.write(text)

    def test_moves_once_and_keeps_a_backup(self):
        self.write(OLD_DEFAULTS + "frame_rate=60\n")
        out = self.run_tool()
        self.assertEqual(len(out), 1)
        self.assertTrue(out[0].startswith("LOG Settings of the earlier version moved"), out)
        self.assertIn("left out: frame_rate", out[0])
        self.assertEqual(read(self.backup), OLD_DEFAULTS + "frame_rate=60\n")
        new = read(self.ini)
        self.assertTrue(new.startswith("; Harry Potter Sorcerer's Stone\n"))
        self.assertIn("HP1_SCALE=300\n", new)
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
            f.write(OLD_DEFAULTS)
        self.write(OLD_DEFAULTS)
        self.assertEqual(len(self.run_tool()), 1)
        self.assertEqual(read(self.backup), OLD_DEFAULTS)
        self.assertIn("HP1_SCALE=300", read(self.ini))

    def test_a_folder_that_cannot_be_written_logs_and_exits_0(self):
        self.write(OLD_DEFAULTS)
        os.chmod(self.player, 0o555)
        self.addCleanup(os.chmod, self.player, 0o755)
        out = self.run_tool()
        self.assertEqual(len(out), 1)
        self.assertTrue(out[0].startswith("LOG The settings of the earlier version could not be moved"), out)
        self.assertEqual(read(self.ini), OLD_DEFAULTS)
        self.assertFalse(os.path.exists(self.backup))
        os.chmod(self.player, 0o755)                # the next run tries again
        self.assertEqual(len(self.run_tool()), 1)
        self.assertIn("HP1_SCALE=300", read(self.ini))


if __name__ == "__main__":
    unittest.main()
