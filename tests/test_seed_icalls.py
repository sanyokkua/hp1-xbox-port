# SPDX-License-Identifier: MIT
"""Tests of tools/seed_icalls.sh: every "[ICALL] Failed to resolve VA" target of the given run logs goes into the
seeds file once, marked "observed" (tools.disasm then keeps it even inside an instruction the sweep decoded); an
existing seed the log confirms is marked observed. tools/seedcheck.py must pass every target first: one it reports a
PROBLEM for stops the script (seeds unchanged) unless it is given with --force; a seedcheck failure exits non-zero.
seedcheck needs the game's XBE, so a fake one stands in here (SEEDCHECK=<script>).
Run: python3 -IB -m unittest discover -s tests -p 'test_seed_icalls.py'
"""
import json
import os
import subprocess
import sys
import tempfile
import unittest

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "seed_icalls.sh")


class SeedIcalls(unittest.TestCase):
    def _run(self, seeds, *logs, check="exit 0", args=(), extra_logs=()):
        with tempfile.TemporaryDirectory() as d:
            seeds_path, paths = os.path.join(d, "seed_functions.json"), []
            with open(seeds_path, "w") as f:
                json.dump(seeds, f)
            for i, text in enumerate(logs):
                paths.append(os.path.join(d, f"run{i}.log"))
                with open(paths[-1], "w") as f:
                    f.write(text)
            fake = os.path.join(d, "seedcheck.sh")
            with open(fake, "w") as f:
                f.write(f"#!/bin/bash\n{check}\n")
            os.chmod(fake, 0o755)
            env = dict(os.environ, SEEDS=seeds_path, SEEDCHECK=fake, PYTHON=sys.executable)
            r = subprocess.run(["bash", SCRIPT, *args, "gx", *paths, *extra_logs], capture_output=True, text=True,
                               env=env)
            with open(seeds_path) as f:
                return r, json.load(f)

    def test_unresolved_targets_become_observed_seeds_once(self):
        log1 = ("x\n[ICALL] Failed to resolve VA 0x001EE939 (total calls: 5, hit 1 of this site)\n"
                "[ICALL] Failed to resolve VA 0x00023BD0 (total calls: 6, hit 1 of this site)\n")
        log2 = "[ICALL] Failed to resolve VA 0x001EE939 (total calls: 9)\n"
        r, seeds = self._run([{"start": "0x00023BD0", "note": "by hand"}], log1, log2)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(seeds, [{"start": "0x00023BD0", "note": "by hand", "observed": True},
                                 {"start": "0x001EE939", "observed": True,
                                  "note": "observed at runtime: unresolved ICALL"}])

    def test_no_misses_leaves_the_file(self):
        r, seeds = self._run([{"start": "0x00010000"}], "nothing here\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("no unresolved ICALL targets", r.stdout)
        self.assertEqual(seeds, [{"start": "0x00010000"}])

    LOG = ("[ICALL] Failed to resolve VA 0x001EE939 (total calls: 5)\n"
           "[ICALL] Failed to resolve VA 0x001D4DE0 (total calls: 6)\n")
    BAD = ('echo "0x1d4de0: prev=b8 inside 0x1d4d95-0x1d4e10 | ..."; '
           'echo "PROBLEM 0x001D4DE0: inside the instruction at 0x001D4DDF (mov eax, 1)"; exit 1')

    def test_a_seedcheck_problem_stops_the_script(self):
        r, seeds = self._run([{"start": "0x00010000"}], self.LOG, check=self.BAD)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("0x001D4DE0", r.stderr)
        self.assertIn("--force", r.stderr)
        self.assertEqual(seeds, [{"start": "0x00010000"}])

    def test_force_seeds_a_listed_problem_target(self):
        r, seeds = self._run([], self.LOG, check=self.BAD, args=("--force", "0x1d4de0"))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual([e["start"] for e in seeds], ["0x001D4DE0", "0x001EE939"])

    def test_force_of_another_address_does_not_help(self):
        r, seeds = self._run([], self.LOG, check=self.BAD, args=("--force", "0x1EE939"))
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(seeds, [])

    def test_seedcheck_failure_without_problem_lines_exits_non_zero(self):
        r, seeds = self._run([], self.LOG, check='echo "Traceback: no XBE" >&2; exit 2')
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(seeds, [])

    def test_already_observed_seed_is_left_alone(self):
        entry = {"start": "0x001EE939", "observed": True, "note": "observed at runtime: unresolved ICALL"}
        r, seeds = self._run([dict(entry)], "[ICALL] Failed to resolve VA 0x001EE939\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(seeds, [entry])

    def test_unreadable_log_fails_the_whole_run(self):
        good = "[ICALL] Failed to resolve VA 0x001EE939\n"
        r, seeds = self._run([], good, args=(), extra_logs=("/nonexistent/run9.log",))
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("run9.log", r.stderr)
        self.assertEqual(seeds, [])

    def test_the_checker_is_told_the_targets_were_observed(self):
        r, seeds = self._run([], self.LOG, check='[ "$1" = "--observed" ] || exit 9; exit 0')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(len(seeds), 2)


if __name__ == "__main__":
    unittest.main()
