# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests of the progress reporting in mac/build_game.sh: a long phase must print PROGRESS lines that advance and LOG
lines while its tool runs. The script only defines functions when it is sourced.
Run: /usr/bin/python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import os
import subprocess
import tempfile
import unittest

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "mac", "build_game.sh")


def bash(code):
    r = subprocess.run(["/bin/bash", "-c", 'source "$1"; ' + code, "_", SCRIPT], capture_output=True, text=True)
    return r.returncode, r.stdout.splitlines()


class LiftProgress(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.log = os.path.join(self._tmp.name, "lift.log")

    def status(self, mode, text, secs=7):
        with open(self.log, "w") as f:
            f.write(text)
        code, out = bash(f'LIFT_LOG="{self.log}"; lift_status {mode} "Label" {secs}')
        self.assertEqual(code, 0)
        share, _, label = out[0].partition(" ")
        return int(share), label

    def test_recomp_status_follows_the_tool_output(self):
        self.assertEqual(self.status("recomp", "Loading data files...\n"), (0, "Loading the game's data (7 s)"))
        self.assertEqual(self.status("recomp", "Loaded 13019 functions, 5 labels\nTranslating 13016 functions...\n")[1],
                         "Preparing the translation (13016 functions)")
        head = "Translating 13016 functions...\n"
        self.assertEqual(self.status("recomp", head + "  [1/13016] Translating a...\n  [6501/13016] Translating b...\n"),
                         (42, "Translating the game's functions: 6501 of 13016"))
        self.assertEqual(self.status("recomp", head + "  [13016/13016] Translating z...\n")[0], 85)
        wrote = head + "  [13016/13016] z\n" + "".join(f"  Wrote /w/gen/recomp_{k:04d}.c (250 functions)\n" for k in range(10))
        self.assertEqual(self.status("recomp", wrote), (87, "Writing the C files: 10 of 53"))
        self.assertEqual(self.status("recomp", wrote + "\n=== Split Translation Complete (50.0s) ===\n"), (100, "Translated"))

    def test_disasm_status_follows_the_phase_number(self):
        self.assertEqual(self.status("disasm", "Phase 1: Loading binary image...\n")[0], 0)
        share, text = self.status("disasm", "Phase 3: Linear sweep disassembly...\n  .text... 40%\r  .text... 80%\nPhase 4: Building cross-references...\n")
        self.assertEqual((share, text), (42, "Building cross-references (step 4 of 7)"))
        self.assertEqual(self.status("disasm", "Phase 7: Writing output\n")[0], 85)

    def test_a_tool_that_says_nothing_shows_its_label_and_seconds(self):
        self.assertEqual(self.status("other", "", 12), (0, "Label (12 s)"))

    def test_a_running_tool_reports_progress_and_log_lines_that_advance(self):
        fake = ('fake() { echo "Loading"; sleep 2.5; echo "  [1/100] Translating a"; sleep 2.5;'
                ' echo "  [60/100] Translating b"; sleep 2.5; echo done; }')
        code, out = bash(f'LIFT_LOG="{self.log}"; : >"$LIFT_LOG"; {fake}; phase "Translating the functions" recomp 30 99 fake; echo "rc=$?"')
        self.assertEqual(out[-1], "rc=0")
        progress = [l for l in out if l.startswith("PROGRESS ")]
        self.assertGreaterEqual(len(progress), 3)           # a line every 2 s while the tool runs
        pct = [int(l.split()[1]) for l in progress]
        self.assertEqual(pct, sorted(pct))
        self.assertGreater(pct[-2], pct[0])                 # it moved inside the phase
        self.assertEqual(pct[-1], 99)
        self.assertTrue(any("60 of 100" in l or "1 of 100" in l for l in progress))
        self.assertTrue(any("Translating the game's functions: " in l for l in progress))
        logs = [l for l in out if l.startswith("LOG ")]
        self.assertIn("LOG [1/100] Translating a", logs)    # the tool's own lines come through
        self.assertEqual(len(logs), len(set(logs)))         # each line once

    def test_a_failing_tool_returns_its_exit_code(self):
        code, out = bash(f'LIFT_LOG="{self.log}"; : >"$LIFT_LOG"; bad() {{ echo oops; exit 3; }}; phase x other 1 3 bad; echo "rc=$?"')
        self.assertEqual(out[-1], "rc=3")


class LiftEnv(unittest.TestCase):
    def kit(self, text):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        if text is not None:
            os.makedirs(os.path.join(tmp.name, "games", "g1", "lift"))
            with open(os.path.join(tmp.name, "games", "g1", "lift", "lift.env"), "w") as f:
                f.write(text)
        return tmp.name

    def test_the_game_name_and_mmio_sections_come_from_the_kit(self):
        code, out = bash('load_lift_env "%s" g1; echo "$GAME_NAME|$MMIO_SECTIONS"' %
                         self.kit('GAME_NAME="Some Game"\nMMIO_SECTIONS="A,B"\n'))
        self.assertEqual((code, out), (0, ["Some Game|A,B"]))

    def test_a_missing_or_nameless_lift_env_is_an_error_line(self):
        for text in (None, "MMIO_SECTIONS=A\n"):
            code, out = bash('load_lift_env "%s" g1' % self.kit(text))
            self.assertEqual(code, 1)
            self.assertTrue(out[0].startswith("ERROR "), out)


class Usage(unittest.TestCase):
    def test_the_old_argument_lists_are_refused(self):
        for args in (["translate", "kit", "x.xbe", "work"], ["compile", "kit", "libs", "work", "out"]):
            r = subprocess.run(["/bin/bash", SCRIPT] + args, capture_output=True, text=True)
            self.assertEqual(r.returncode, 2)


if __name__ == "__main__":
    unittest.main()
