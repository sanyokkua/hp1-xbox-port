# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests of installer/install_steps.sh: the app swap, the game choice, the rebuild disc check.

The script only defines functions when it is sourced, so each test sources it in bash with PORT_* pointing at a
temporary folder. Run: /usr/bin/python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import os
import shutil
import subprocess
import tempfile
import unittest

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "installer", "install_steps.sh")


def bash(code, env):
    """Source the script, run `code`; (exit code, stdout lines)."""
    full = dict(os.environ, **env)
    r = subprocess.run(["/bin/bash", "-c", 'source "$1"; ' + code, "_", SCRIPT], env=full, capture_output=True,
                       text=True)
    return r.returncode, r.stdout.splitlines()


def write(path, text=""):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def read(path):
    with open(path) as f:
        return f.read()


class Base(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.t = os.path.realpath(self._tmp.name)
        self.env = {
            "HOME": os.path.join(self.t, "home"),
            "PORT_DATA": os.path.join(self.t, "game"),
            "PORT_SAVES": os.path.join(self.t, "saves"),
            "PORT_WORK": os.path.join(self.t, "game", "work"),
            "PORT_APP": os.path.join(self.t, "apps", "Some Game.app"),
            "PORT_MODE": "rebuild",
        }


class SwapApp(Base):
    def test_first_install_puts_the_new_app_in_place_and_announces_it_first(self):
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        os.makedirs(os.path.dirname(self.env["PORT_APP"]))   # the installer makes the app's folder
        rc, out = bash("swap_app", self.env)
        self.assertEqual(rc, 0)
        self.assertEqual(read(os.path.join(self.env["PORT_APP"], "new.txt")), "n")
        self.assertEqual(out, ["CREATED " + self.env["PORT_APP"]])

    def test_rebuild_replaces_the_old_app_and_leaves_no_old_copy(self):
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        write(os.path.join(self.env["PORT_APP"], "old.txt"), "o")
        rc, _ = bash("swap_app", self.env)
        self.assertEqual(rc, 0)
        self.assertEqual(sorted(os.listdir(self.env["PORT_APP"])), ["new.txt"])
        self.assertFalse(os.path.exists(os.path.join(self.env["PORT_WORK"], "app.old")))

    def test_finish_without_a_new_app_keeps_the_old_one(self):
        write(os.path.join(self.env["PORT_APP"], "old.txt"), "o")
        os.makedirs(self.env["PORT_WORK"])
        rc, out = bash("step_finish", self.env)
        self.assertEqual(rc, 1)
        self.assertTrue(any(l.startswith("ERROR ") for l in out))
        self.assertTrue(os.path.exists(os.path.join(self.env["PORT_APP"], "old.txt")))


class SwapSafety(Base):
    def new_app(self):
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        write(os.path.join(self.env["PORT_APP"], "old.txt"), "o")

    def test_a_stop_signal_during_the_swap_is_ignored_and_the_new_app_lands(self):
        self.new_app()
        code = 'mv() { command mv "$@"; [ "$1" = "$PORT_APP" ] && kill -TERM $$; return 0; }; swap_app'
        rc, out = bash(code, self.env)
        self.assertEqual(rc, 0)
        self.assertEqual(os.listdir(self.env["PORT_APP"]), ["new.txt"])
        self.assertEqual(out, ["CREATED " + self.env["PORT_APP"]])

    def test_a_failed_rename_puts_the_old_app_back_and_announces_nothing(self):
        write(os.path.join(self.env["PORT_APP"], "old.txt"), "o")
        os.makedirs(self.env["PORT_WORK"])                       # no app.new: the second move fails
        rc, out = bash("swap_app", self.env)
        self.assertEqual(rc, 1)
        self.assertEqual(os.listdir(self.env["PORT_APP"]), ["old.txt"])
        self.assertFalse([l for l in out if l.startswith("CREATED")])
        self.assertTrue(any(l.startswith("ERROR ") for l in out))

    def test_the_old_app_is_never_announced(self):
        self.new_app()
        _, out = bash("swap_app", self.env)
        self.assertFalse([l for l in out if "app.old" in l])


class StepApp(Base):
    def test_a_leftover_app_new_does_not_block_the_step(self):
        kit = os.path.join(self.t, "kit")
        write(os.path.join(kit, "VERSION"), "1.0\n")
        write(os.path.join(kit, "mac", "make_icon.sh"), "#!/bin/bash\nexit 0\n")
        write(os.path.join(kit, "mac", "assemble_app.sh"), '#!/bin/bash\ntouch "$5/built"\n')
        write(os.path.join(self.env["PORT_WORK"], "app.new", "stale.txt"), "s")
        env = dict(self.env, PORT_KIT=kit, PORT_GAME="gx")
        rc, out = bash("step_app", env)
        self.assertEqual(rc, 0, out)
        self.assertEqual(os.listdir(os.path.join(self.env["PORT_WORK"], "app.new")), ["built"])


class DiscStepOnRebuild(Base):
    def test_missing_program_is_a_plain_error(self):
        os.makedirs(self.env["PORT_DATA"])
        env = dict(self.env, PORT_KIT=os.path.join(self.t, "kit"))
        rc, out = bash("step_disc", env)
        self.assertEqual(rc, 1)
        self.assertTrue(out[0].startswith("ERROR ") and "Reinstall" in out[0])


class GameChoice(Base):
    """PORT_GAME (multi-game installers): the disc check and the copy are about that game only."""

    def kit(self, probe_answer):
        kit = os.path.join(self.t, "kit")
        args = os.path.join(self.t, "args")
        write(os.path.join(kit, "bin", "probe"), "print(%r)\n" % probe_answer)
        for name in ("xbe_check.py", "copy_disc.py"):
            write(os.path.join(kit, "mac", name),
                  "import sys\nopen(%r, 'a').write('|'.join([%r] + sys.argv[1:]) + '\\n')\n" % (args, name))
        return dict(self.env, PORT_KIT=kit, PORT_SOURCE=os.path.join(self.t, "disc.iso"), PORT_GAME="flat out"), args

    def test_the_probe_must_name_the_same_game(self):
        env, _ = self.kit('{"verdict": "ok", "game_id": "flatout2", "message": ""}')
        rc, out = bash("step_disc", dict(env, PORT_MODE="install"))
        self.assertEqual(rc, 1)
        self.assertTrue(out[-1].startswith("ERROR ") and "another game" in out[-1], out)

    def test_the_same_game_passes(self):
        env, _ = self.kit('{"verdict": "ok", "game_id": "flat out", "message": ""}')
        self.assertEqual(bash("step_disc", dict(env, PORT_MODE="install"))[0], 0)

    def test_rebuild_and_copy_pass_the_game(self):
        env, args = self.kit("{}")
        write(os.path.join(env["PORT_DATA"], "default.xbe"), "X")
        self.assertEqual(bash("step_disc", dict(env, PORT_MODE="rebuild"))[0], 0)
        self.assertEqual(bash("step_copy", dict(env, PORT_MODE="install"))[0], 0)
        lines = read(args).splitlines()
        self.assertEqual(lines[0], "xbe_check.py|--game|flat out|" + os.path.join(env["PORT_DATA"], "default.xbe"))
        self.assertEqual(lines[1], "copy_disc.py|--game|flat out|%s|%s" % (env["PORT_SOURCE"], env["PORT_DATA"]))

    def test_without_a_game_nothing_is_added(self):
        env, args = self.kit("{}")
        del env["PORT_GAME"]
        write(os.path.join(env["PORT_DATA"], "default.xbe"), "X")
        bash("step_disc", dict(env, PORT_MODE="rebuild"))
        self.assertEqual(read(args).splitlines()[0], "xbe_check.py|" + os.path.join(env["PORT_DATA"], "default.xbe"))


class ResolveGame(Base):
    def kit(self, *games):
        kit = os.path.join(self.t, "kit")
        os.makedirs(os.path.join(kit, "games"))
        for name, ready in games:
            os.makedirs(os.path.join(kit, "games", name, "lift" if ready else ""))
        return dict(self.env, PORT_KIT=kit)

    def test_the_named_game_is_used(self):
        env = dict(self.kit(("a", True), ("b", True)), PORT_GAME="b")
        self.assertEqual(bash('resolve_game; echo "$GAME"', env), (0, ["b"]))

    def test_the_only_ready_game_is_used_and_passed_to_the_tools(self):
        env = self.kit(("a", True), ("b", False))
        self.assertEqual(bash('resolve_game; echo "$GAME ${GAME_ARGS[*]}"', env), (0, ["a --game a"]))

    def test_no_ready_game_or_several_is_a_plain_error(self):
        for games in ((("a", False),), (("a", True), ("b", True))):
            rc, out = bash("resolve_game", self.kit(*games))
            self.assertEqual(rc, 1)
            self.assertTrue(out[0].startswith("ERROR ") and "exactly one" in out[0], out)
            os.rename(os.path.join(self.t, "kit"), os.path.join(self.t, "kit%d" % len(games)))


class BuildSteps(Base):
    """translate and compile hand the game, the kit and the work folder to mac/build_game.sh."""

    def test_arguments_and_job_count(self):
        kit = os.path.join(self.t, "kit")
        log = os.path.join(self.t, "args")
        write(os.path.join(kit, "mac", "build_game.sh"), 'echo "$RECOMP_BUILD_JOBS $*" >> "%s"\n' % log)
        env = dict(self.env, PORT_KIT=kit, PORT_GAME="gx", PORT_JOBS="3")
        self.assertEqual(bash("step_translate; step_compile", env)[0], 0)
        work, data = self.env["PORT_WORK"], self.env["PORT_DATA"]
        self.assertEqual(read(log).splitlines(), [
            " translate %s gx %s/default.xbe %s" % (kit, data, work),
            "3 compile %s gx %s/libs %s %s/gx" % (kit, kit, work, work)])


class OldLayout(Base):
    """0.1.x's saves in the data folder, its settings.ini and its build/ folder, moved once after the swap."""

    def setUp(self):
        super().setUp()
        kit = os.path.join(self.t, "kit")
        write(os.path.join(kit, "games", "hp1", "game.json"), '{"title": "Harry Potter Sorcerer\'s Stone"}')
        os.makedirs(os.path.join(kit, "mac"))
        shutil.copy2(os.path.join(os.path.dirname(SCRIPT), "..", "mac", "migrate_settings.py"), os.path.join(kit, "mac"))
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

    def test_a_target_inside_the_old_build_folder_keeps_it(self):
        build = os.path.join(self.root, "build")
        write(os.path.join(build, "saves", "s.sav"), "s")
        rc, _ = bash("migrate_old_layout", dict(self.env, PORT_SAVES=os.path.join(build, "saves")))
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


class GameRunning(Base):
    """The settings and saves move only while the game is not running (it writes them on quit): the install refuses
    at its start and before the swap, and waits (Stop still works) at the end of the app step."""

    def setUp(self):
        super().setUp()
        kit = os.path.join(self.t, "kit")
        write(os.path.join(kit, "games", "hp1", "game.json"), '{"title": "Some Game"}')
        self.env = dict(self.env, PORT_KIT=kit, PORT_GAME="hp1")
        self.procs = []
        self.addCleanup(self.stop_all)

    def stop_all(self):
        for p in self.procs:
            if p.poll() is None:
                p.kill()
                p.wait()

    def start_game(self, seconds=30):
        """A process run from inside the installed app, as the game is."""
        exe = os.path.join(self.env["PORT_APP"], "Contents", "MacOS", "game")
        if not os.path.exists(exe):                # a small program of our own (a copied system one is not run)
            os.makedirs(os.path.dirname(exe), exist_ok=True)
            src = os.path.join(self.t, "game.c")
            write(src, "#include <stdlib.h>\n#include <unistd.h>\nint main(int c, char **v) { sleep(atoi(v[1])); return 0; }\n")
            subprocess.run(["/usr/bin/clang", "-o", exe, src], check=True)
        p = subprocess.Popen([exe, str(seconds)])
        self.procs.append(p)
        return p

    def test_game_running_sees_only_this_app(self):
        self.assertEqual(bash("game_running", self.env)[0], 1)
        p = self.start_game()
        self.assertEqual(bash("game_running", self.env)[0], 0)
        other = dict(self.env, PORT_APP=os.path.join(self.t, "apps", "Some Game 2.app"))
        self.assertEqual(bash("game_running", other)[0], 1)    # another app whose name starts the same
        p.kill(); p.wait()
        self.assertEqual(bash("game_running", self.env)[0], 1)

    def test_the_disc_step_refuses_while_the_game_runs(self):
        self.start_game()
        for mode in ("rebuild", "install"):
            rc, out = bash("step_disc", dict(self.env, PORT_MODE=mode))
            self.assertEqual(rc, 1)
            self.assertTrue(out[0].startswith("ERROR ") and "Quit Some Game" in out[0], out)

    def test_finish_refuses_before_the_swap_and_moves_nothing(self):
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        write(os.path.join(self.env["PORT_DATA"], "UDATA", "s.sav"), "s")
        self.start_game()
        rc, out = bash("step_finish", self.env)
        self.assertEqual(rc, 1)
        self.assertTrue(any(l.startswith("ERROR ") and "Quit Some Game" in l for l in out), out)
        self.assertFalse([l for l in out if l.startswith("CREATED")])
        self.assertTrue(os.path.exists(os.path.join(self.env["PORT_APP"], "Contents", "MacOS", "game")))   # the old app
        self.assertTrue(os.path.exists(os.path.join(self.env["PORT_DATA"], "UDATA", "s.sav")))            # not moved
        self.assertTrue(os.path.exists(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt")))

    def test_the_wait_ends_when_the_game_quits(self):
        self.start_game(2)
        rc, out = bash("wait_for_game", dict(self.env, PORT_GAME_WAIT="20"))
        self.assertEqual(rc, 0, out)
        self.assertTrue(out and out[0].startswith("PROGRESS ") and "Quit Some Game" in out[0], out)

    def test_the_wait_gives_up_with_a_plain_error(self):
        self.start_game()
        rc, out = bash("wait_for_game", dict(self.env, PORT_GAME_WAIT="2"))
        self.assertEqual(rc, 1)
        self.assertTrue(out[-1].startswith("ERROR ") and "Quit Some Game" in out[-1], out)

    def test_no_game_no_wait(self):
        self.assertEqual(bash("wait_for_game", self.env), (0, []))


class FinishIsWhole(Base):
    """Finish is the commit: a Stop signal anywhere in it is ignored (the app does not send one there, but one sent
    just before can arrive), so it never ends between the swap and the settings move."""

    def test_a_stop_signal_at_the_start_of_finish_is_ignored(self):
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        write(os.path.join(self.env["PORT_APP"], "old.txt"), "o")
        code = 'find() { kill -TERM $$; command find "$@"; }; migrate_old_layout() { echo "LOG moved"; }; step_finish'
        rc, out = bash(code, self.env)
        self.assertEqual(rc, 0, out)
        self.assertEqual(os.listdir(self.env["PORT_APP"]), ["new.txt"])
        self.assertEqual(out, ["CREATED " + self.env["PORT_APP"], "LOG moved"])

    def test_a_stop_signal_after_finish_is_ignored_to_the_end(self):
        """Finish is the last step: a Stop signal that arrives after it (one sent just before it began) must not end
        the script between the swap and its DONE line."""
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        os.makedirs(os.path.dirname(self.env["PORT_APP"]))   # the installer makes the app's folder
        code = 'migrate_old_layout() { :; }; run_step finish; kill -TERM $$; echo "still here"'
        rc, out = bash(code, self.env)
        self.assertEqual(rc, 0, out)
        self.assertEqual(out[-2:], ["DONE finish", "still here"])

    def test_a_stop_signal_right_after_the_swap_is_ignored(self):
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        write(os.path.join(self.env["PORT_APP"], "old.txt"), "o")
        code = 'migrate_old_layout() { kill -TERM $$; echo "LOG moved"; }; step_finish'
        rc, out = bash(code, self.env)
        self.assertEqual(rc, 0, out)
        self.assertEqual(out[-1], "LOG moved")


if __name__ == "__main__":
    unittest.main()
