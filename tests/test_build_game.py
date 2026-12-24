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


class LiftStamp(unittest.TestCase):
    """translate's .done holds the digest of the kit's lifter, the game's lift files and the XBE, then the lift's C
    files: a lift made by another kit or from another XBE, or one whose files are not all there, is made again (and the
    objects of the old one go); a whole lift of this kit is kept."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        self.kit = os.path.join(self.root, "kit")
        for rel, text in (("lift/templates/runtime/recomp_types.h", "types"), ("lift/templates/runtime/recomp_cpu.h", "cpu"),
                          ("lift/tools/recomp/translator.py", "lifter"), ("games/g1/lift/seed_functions.json", "[]"),
                          ("games/g1/lift/hooks.c", "hooks"), ("games/g1/lift/lift.env", 'GAME_NAME="G"\n')):
            self.write(rel, text)
        self.xbe = os.path.join(self.root, "default.xbe")
        with open(self.xbe, "w") as f:
            f.write("xbe")
        self.work = os.path.join(self.root, "work")
        self.calls = os.path.join(self.root, "calls")

    def write(self, rel, text):
        path = os.path.join(self.kit, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)

    def stamp(self):
        code, out = bash('lift_stamp "%s" g1 "%s"' % (self.kit, self.xbe))
        self.assertEqual(code, 0)
        return out[0]

    def translate(self, fail=""):
        # the lifter's tools are faked: each call is logged; tools.recomp writes two C files, or fails when asked to
        fake = ('lift_py() { echo "$2" >> "%s"; [ "$2" != "%s" ] || return 1; '
                '[ "$2" != tools.disasm ] || printf "%%s\\n" "$@" > "%s.disasm"; [ "$2" = tools.recomp ] || return 0; '
                'printf "%%s\\n" "$@" > "%s.args"; '
                'local g; while [ $# -gt 0 ]; do [ "$1" = --gen-dir ] && g="$2"; shift; done; '
                'echo a > "$g/recomp_0000.c"; echo d > "$g/recomp_dispatch.c"; }; ') % (self.calls, fail or "-", self.calls, self.calls)
        code, out = bash(fake + 'translate "%s" g1 "%s" "%s"' % (self.kit, self.xbe, self.work))
        calls = open(self.calls).read().split() if os.path.exists(self.calls) else []
        if os.path.exists(self.calls):
            os.remove(self.calls)
        self.recomp_args, self.disasm_args = self.taken(".args"), self.taken(".disasm")
        return code, out, calls

    def taken(self, suffix):
        path = self.calls + suffix
        if not os.path.exists(path):
            return []
        with open(path) as f:
            args = f.read().splitlines()
        os.remove(path)
        return args

    def done(self):
        path = os.path.join(self.work, "gen", ".done")
        if not os.path.exists(path):
            return None
        with open(path) as f:
            return f.read().splitlines()[0]

    def test_the_lift_gets_the_games_caller_pop_list_and_sse_fz_as_regen_does(self):
        self.translate()
        self.assertNotIn("--icall-caller-pop", self.recomp_args)
        self.assertNotIn("--sse-fz", self.recomp_args)
        self.write("games/g1/lift/icall_caller_pop.json", '{"xbe_sha1": "00", "sites": []}')
        self.write("games/g1/lift/lift.env", 'GAME_NAME="G"\nSSE_FZ=1\n')
        self.assertEqual(self.translate()[0], 0)
        i = self.recomp_args.index("--icall-caller-pop")
        self.assertEqual(os.path.realpath(self.recomp_args[i + 1]),
                         os.path.realpath(os.path.join(self.kit, "games/g1/lift/icall_caller_pop.json")))
        self.assertIn("--sse-fz", self.recomp_args)

    def test_the_disassembler_gets_the_own_body_setting_as_regen_does(self):
        self.translate()
        self.assertIn("--seed-functions", self.disasm_args)
        self.assertNotIn("--table-entry-own-body", self.disasm_args)
        self.write("games/g1/lift/lift.env", 'GAME_NAME="G"\nTABLE_ENTRY_OWN_BODY=1\n')
        self.assertEqual(self.translate()[0], 0)
        self.assertIn("--table-entry-own-body", self.disasm_args)

    def test_the_stamp_follows_every_lift_input(self):
        first = self.stamp()
        self.assertEqual(self.stamp(), first)
        seen = {first}
        for rel in ("lift/templates/runtime/recomp_cpu.h", "lift/tools/recomp/translator.py",
                    "games/g1/lift/seed_functions.json", "games/g1/lift/lift.env", "games/g1/lift/hooks.c"):
            self.write(rel, "changed " + rel)
            seen.add(self.stamp())
        with open(self.xbe, "w") as f:
            f.write("another program")
        seen.add(self.stamp())
        self.assertEqual(len(seen), 7)

    def test_a_lift_from_another_xbe_or_with_files_missing_or_extra_is_made_again(self):
        gen = os.path.join(self.work, "gen")
        for change in (lambda: open(self.xbe, "w").write("another program"),
                       lambda: os.remove(os.path.join(gen, "recomp_0000.c")),
                       lambda: open(os.path.join(gen, "recomp_0001.c"), "w").write("stale")):
            self.assertEqual(self.translate()[0], 0)
            self.assertEqual(self.translate()[2], [])
            change()
            code, out, calls = self.translate()
            self.assertEqual(code, 0, out)
            self.assertIn("tools.recomp", calls)
            self.assertEqual(sorted(n for n in os.listdir(gen) if n.endswith(".c")), ["recomp_0000.c", "recomp_dispatch.c"])

    def test_a_new_lift_clears_the_old_objects(self):
        self.translate()
        obj = os.path.join(self.work, "obj")
        os.makedirs(obj)
        open(os.path.join(obj, "recomp_0099.o"), "w").close()
        self.translate()
        self.assertTrue(os.path.exists(os.path.join(obj, "recomp_0099.o")))    # kept while the lift is kept
        self.write("games/g1/lift/seed_functions.json", "[2]")
        self.translate()
        self.assertFalse(os.path.exists(obj))

    def test_a_lift_of_this_kit_is_kept_and_one_of_another_kit_is_made_again(self):
        code, out, calls = self.translate()
        self.assertEqual(code, 0, out)
        self.assertIn("tools.recomp", calls)
        self.assertEqual(self.done(), self.stamp())
        code, out, calls = self.translate()                  # same kit: nothing runs
        self.assertEqual((code, calls, out[-1]), (0, [], "PROGRESS 100 Translated"))
        self.write("games/g1/lift/seed_functions.json", "[1]")   # a kit with other seeds
        code, out, calls = self.translate()
        self.assertEqual(code, 0, out)
        self.assertIn("tools.recomp", calls)
        self.assertEqual(self.done(), self.stamp())

    def test_an_old_done_file_without_a_digest_is_lifted_again(self):
        os.makedirs(os.path.join(self.work, "gen"))
        open(os.path.join(self.work, "gen", ".done"), "w").close()
        code, out, calls = self.translate()
        self.assertEqual(code, 0, out)
        self.assertIn("tools.recomp", calls)

    def test_a_failed_lift_leaves_no_done_file(self):
        code, out, calls = self.translate(fail="tools.recomp")
        self.assertEqual(code, 1)
        self.assertIsNone(self.done())
        code, out, calls = self.translate()                  # and the retry lifts
        self.assertEqual(code, 0, out)
        self.assertEqual(self.done(), self.stamp())


class Usage(unittest.TestCase):
    def test_the_old_argument_lists_are_refused(self):
        for args in (["translate", "kit", "x.xbe", "work"], ["compile", "kit", "libs", "work", "out"]):
            r = subprocess.run(["/bin/bash", SCRIPT] + args, capture_output=True, text=True)
            self.assertEqual(r.returncode, 2)


if __name__ == "__main__":
    unittest.main()
