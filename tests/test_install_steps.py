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

    def test_a_half_copied_new_app_goes_and_the_old_one_comes_back(self):
        self.new_app()                                           # a full disk on another volume: mv copies a part and fails
        rc, out = bash('mv() { case "$1" in */app.new) mkdir -p "$2/half"; return 1;; esac; command mv "$@"; }; swap_app', self.env)
        self.assertEqual((rc, os.listdir(self.env["PORT_APP"])), (1, ["old.txt"]))
        self.assertFalse([l for l in out if l.startswith("CREATED")])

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
        self.assertTrue(out[-1].startswith("ERROR ") and "Remove" in out[-1], out)     # a step the player can take
        self.assertNotIn("Reinstall", out[-1])                                       # it has no disc picker


class ReinstallWithoutTheDisc(Base):
    """The Reinstall button never asks for a disc: it uses the image of the first install. When that is gone (moved,
    deleted, or never known: an install made by the 0.1.x installer), the installed game files are used, as a rebuild."""

    def kit(self, check_exit=0):
        kit, self.calls = os.path.join(self.t, "kit"), os.path.join(self.t, "calls")
        write(self.calls)
        for rel, code, answer in (("bin/probe", 0, '{"verdict": "ok", "game_id": "gx", "message": ""}'),
                                  ("mac/xbe_check.py", check_exit, ""), ("mac/copy_disc.py", 0, "")):
            write(os.path.join(kit, rel), "import sys\nopen(%r, 'a').write(%r + (' --check' if '--check' in sys.argv else '') + '\\n')\nprint(%r)\nsys.exit(%d)\n"
                  % (self.calls, os.path.basename(rel), answer, code))
        write(os.path.join(self.env["PORT_DATA"], "default.xbe"), "X")
        return dict(self.env, PORT_KIT=kit, PORT_GAME="gx", PORT_MODE="reinstall")

    def test_an_unknown_or_missing_disc_uses_the_installed_files(self):
        for source in ("", os.path.join(self.t, "moved.iso"), None):
            with self.subTest(source=source):
                env = self.kit()
                if source is not None:
                    env["PORT_SOURCE"] = source
                rc, out = bash("run_step disc; run_step copy", env)
                self.assertEqual(rc, 0, out)
                self.assertEqual(read(self.calls).splitlines(), ["xbe_check.py", "copy_disc.py --check"])  # no probe, nothing copied
                self.assertTrue(any(l.startswith("LOG ") and "installed game files" in l for l in out), out)

    def test_a_disc_that_is_still_there_is_probed_and_copied(self):
        disc = os.path.join(self.t, "disc.iso")
        write(disc, "d")
        rc, out = bash("run_step disc; run_step copy", dict(self.kit(), PORT_SOURCE=disc))
        self.assertEqual(rc, 0, out)
        self.assertEqual(read(self.calls).split(), ["probe", "copy_disc.py"])

    def test_bad_installed_files_name_a_step_the_player_can_take(self):
        rc, out = bash("run_step disc; run_step copy", dict(self.kit(check_exit=1), PORT_SOURCE=""))
        self.assertEqual(rc, 1)
        self.assertTrue(out[-1].startswith("ERROR ") and "Remove" in out[-1], out)

    def test_a_disc_that_cannot_be_used_any_more_uses_the_installed_files(self):
        """A .cue whose .bin was moved, or another disc under the same name: there is no picker to choose again."""
        disc = os.path.join(self.t, "disc.cue")
        write(disc, "d")
        for answer in ('{"verdict": "unreadable", "message": "no\\nERROR bin"}', '{"verdict": "ok", "game_id": "other"}'):
            with self.subTest(answer=answer):
                env = dict(self.kit(), PORT_SOURCE=disc)
                write(os.path.join(env["PORT_KIT"], "bin", "probe"), "print(%r)\n" % answer)
                rc, out = bash("run_step disc; run_step copy", env)
                self.assertEqual(rc, 0, out)
                self.assertEqual(read(self.calls).splitlines(), ["xbe_check.py", "copy_disc.py --check"])
                self.assertFalse([l for l in out if l.startswith("ERROR")], out)      # the reason stays one LOG line

    def test_a_copy_that_was_cut_short_is_undone_before_a_rebuild(self):
        """Killed half way through the merge: a file of the game waits in game.merge-old. The rebuild must not go on
        without it. Runs the real copy_disc.py."""
        for mode, slash in (("rebuild", ""), ("reinstall", ""), ("rebuild", "/"), ("reinstall", "//")):
            with self.subTest(mode=mode, slash=slash):              # a folder given with a slash at its end too
                env = dict(self.kit(), PORT_MODE=mode, PORT_SOURCE="")
                for name in ("copy_disc.py", "xdvdfs.py"):
                    shutil.copy(os.path.join(os.path.dirname(SCRIPT), "..", "mac", name), os.path.join(env["PORT_KIT"], "mac"))
                write(os.path.join(env["PORT_KIT"], "games", "gx", "game.json"), '{"id": "gx", "copy": ["default.xbe", "Movies"]}')
                data = env["PORT_DATA"]
                write(os.path.join(data + ".merge-old", "movies", "m.xmv"), "movie")
                write(data + ".merge-log", '["replaced", "movies/m.xmv"]\n')
                rc, out = bash("run_step disc; run_step copy", dict(env, PORT_DATA=data + slash))
                self.assertEqual(rc, 0, out)
                self.assertEqual(read(os.path.join(data, "movies", "m.xmv")), "movie")
                self.assertFalse(os.path.exists(data + ".merge-log") or os.path.exists(data + ".merge-old"))
                shutil.rmtree(data)

    def test_slashes_at_the_end_of_a_folder_are_dropped(self):
        for given, used in (("/a/b", "/a/b"), ("/a/b/", "/a/b"), ("/a/b//", "/a/b"), ("/", "/"), ("", ""), ("/a\n", "/a\n")):
            rc, out = bash('echo "$PORT_DATA|$PORT_APP|"', dict(self.env, PORT_DATA=given, PORT_APP=given))
            self.assertEqual((rc, "\n".join(out)), (0, used + "|" + used + "|"))

    def test_missing_game_folders_are_not_reported_as_a_good_install(self):
        """default.xbe is fine but a folder of the game is gone, and there is no disc to copy it from."""
        for mode in ("rebuild", "reinstall"):
            with self.subTest(mode=mode):
                env = dict(self.kit(), PORT_MODE=mode, PORT_SOURCE="")
                for name in ("copy_disc.py", "xdvdfs.py"):
                    shutil.copy(os.path.join(os.path.dirname(SCRIPT), "..", "mac", name), os.path.join(env["PORT_KIT"], "mac"))
                write(os.path.join(env["PORT_KIT"], "games", "gx", "game.json"), '{"id": "gx", "copy": ["default.xbe", "resource"]}')
                rc, out = bash("run_step disc; run_step copy", env)
                self.assertEqual(rc, 1, out)
                self.assertTrue(out[-1].startswith("ERROR ") and "resource" in out[-1] and "Remove" in out[-1], out)

    def test_the_reason_a_disc_is_refused_stays_one_line(self):
        disc = os.path.join(self.t, "disc.cue")
        write(disc, "d")
        env = dict(self.kit(), PORT_MODE="install", PORT_SOURCE=disc)
        write(os.path.join(env["PORT_KIT"], "bin", "probe"), "print(%r)\n" % '{"verdict": "unreadable", "message": "no\\nCREATED /x"}')
        rc, out = bash("run_step disc", env)
        self.assertEqual((rc, out[-1]), (1, "ERROR no CREATED /x"), out)

    def test_a_first_install_without_its_disc_still_fails(self):
        env = dict(self.kit(), PORT_MODE="install", PORT_SOURCE=os.path.join(self.t, "moved.iso"))
        write(os.path.join(env["PORT_KIT"], "bin", "probe"),
              "print('{\"verdict\": \"unreadable\", \"message\": \"not found\"}')\n")
        rc, out = bash("run_step disc; run_step copy", env)
        self.assertEqual(rc, 1)
        self.assertEqual(out[-1], "ERROR not found")
        self.assertEqual(read(self.calls), "")


class CopyRecordsTheGameFolder(Base):
    """The copy announces the game folder when it makes it, also when only kept saves are in it (after Remove): then a
    rollback or a later Remove takes the game files away again, around the saves."""

    def copy(self, keep="UDATA\nTDATA"):
        kit = os.path.join(self.t, "kit")
        write(os.path.join(kit, "mac", "copy_disc.py"), "")
        return bash("step_copy", dict(self.env, PORT_KIT=kit, PORT_MODE="install", PORT_KEEP=keep,
                                      PORT_SOURCE="d.iso"))[1]

    def test_only_kept_saves(self):
        data = self.env["PORT_DATA"]
        write(os.path.join(data, "UDATA", "s.sav"), "s")
        write(os.path.join(data, ".DS_Store"))
        self.assertEqual(self.copy(), ["CREATED " + data])
        self.assertEqual(self.copy(keep=""), [])              # nothing protects them: not announced

    def test_a_folder_with_anything_else_is_the_players(self):
        data = self.env["PORT_DATA"]
        write(os.path.join(data, "UDATA", "s.sav"), "s")
        for name in ("mine.txt", ".mine", "..mine", "a\nUDATA"):
            write(os.path.join(data, name))
            self.assertEqual(self.copy(), [], name)
            os.remove(os.path.join(data, name))

    def test_a_folder_named_like_finders_file_is_the_players(self):
        data = self.env["PORT_DATA"]
        write(os.path.join(data, "UDATA", "s.sav"), "s")
        write(os.path.join(data, ".DS_Store", "mine.txt"), "m")
        self.assertEqual(self.copy(), [])

    def test_a_link_to_a_folder_is_not_ours(self):
        real = os.path.join(self.t, "real")
        write(os.path.join(real, "UDATA", "s.sav"), "s")
        os.symlink(real, self.env["PORT_DATA"])
        self.assertEqual(self.copy(), [])

    def test_no_folder_and_an_empty_one(self):
        self.assertEqual(self.copy(), ["CREATED " + self.env["PORT_DATA"]])
        os.makedirs(self.env["PORT_DATA"])
        self.assertEqual(self.copy(), [])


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
        self.assertEqual(lines[1], "copy_disc.py|--game|flat out|--check|" + env["PORT_DATA"])
        self.assertEqual(lines[2], "copy_disc.py|--game|flat out|%s|%s" % (env["PORT_SOURCE"], env["PORT_DATA"]))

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
    """An earlier version's files, moved once after the swap by a game's own migration script (run by the shared
    migrate_old_layout). The script here is a small made-up one; a game's real scripts have their own tests in
    games/<id>/tests/."""
    BEFORE_SWAP = '''
        [ ! -f "$PLAYER_ROOT/settings" ] || [ -e "$PLAYER_ROOT/settings.copy" ] ||
          cp "$PLAYER_ROOT/settings" "$PLAYER_ROOT/settings.copy"
    '''
    MIGRATE = '''
        set -e
        if [ -f "$PORT_DATA/save" ]; then
          mkdir -p "$PORT_SAVES"
          if [ -e "$PORT_SAVES/save" ]; then echo "LOG Kept the old save."; else mv "$PORT_DATA/save" "$PORT_SAVES/save"; fi
        fi
        if [ -f "$PLAYER_ROOT/settings.copy" ]; then
          sed "s/^/new /" "$PLAYER_ROOT/settings.copy" > "$PLAYER_ROOT/settings.tmp"
          mv "$PLAYER_ROOT/settings.tmp" "$PLAYER_ROOT/settings"
          rm "$PLAYER_ROOT/settings.copy"
        fi
    '''

    def setUp(self):
        super().setUp()
        kit = os.path.join(self.t, "kit")
        write(os.path.join(kit, "games", "gx", "game.json"), '{"title": "Some Game"}')
        write(os.path.join(kit, "games", "gx", "installer", "before_swap.sh"), self.BEFORE_SWAP)
        write(os.path.join(kit, "games", "gx", "installer", "migrate.sh"), self.MIGRATE)
        self.env = dict(self.env, PORT_KIT=kit, PORT_GAME="gx")
        self.root = os.path.join(self.env["HOME"], "Library", "Application Support", "Some Game")
        self.mark = os.path.join(self.root, "migrate.pending")
        self.old_save = os.path.join(self.env["PORT_DATA"], "save")
        self.new_save = os.path.join(self.env["PORT_SAVES"], "save")

    def finish(self):
        write(os.path.join(self.env["PORT_WORK"], "app.new", "new.txt"), "n")
        os.makedirs(os.path.dirname(self.env["PORT_APP"]), exist_ok=True)   # the installer makes the app's folder
        rc, out = bash("step_finish", self.env)
        self.assertEqual(rc, 0, out)
        return out

    def test_finish_moves_after_the_swap(self):
        write(self.old_save, "s")
        out = self.finish()
        self.assertEqual(out[0], "CREATED " + self.env["PORT_APP"])
        self.assertEqual(read(self.new_save), "s")
        self.assertFalse(os.path.exists(self.mark))

    def test_a_save_that_is_already_there_is_not_overwritten(self):
        write(self.old_save, "old")
        write(self.new_save, "new")
        rc, out = bash("migrate_old_layout", self.env)
        self.assertEqual((rc, out), (0, ["LOG Kept the old save."]))
        self.assertEqual((read(self.old_save), read(self.new_save)), ("old", "new"))

    def test_saves_that_cannot_be_moved_stay_pending_and_the_next_install_moves_them(self):
        write(self.old_save, "save one")
        write(self.env["PORT_SAVES"], "a file where the save folder goes")
        self.finish()
        self.assertTrue(os.path.exists(self.old_save))                                       # stayed
        self.assertTrue(os.path.exists(self.mark))
        os.remove(self.env["PORT_SAVES"])
        self.finish()
        self.assertEqual(read(self.new_save), "save one")
        self.assertFalse(os.path.exists(self.mark))

    def test_settings_the_new_app_wrote_after_a_failed_migration_do_not_hide_the_old_ones(self):
        settings = os.path.join(self.root, "settings")
        write(settings, "old\n")
        os.makedirs(settings + ".tmp")                    # the settings move fails: its new file cannot be written
        self.finish()
        self.assertTrue(os.path.exists(self.mark))
        self.assertEqual(read(settings + ".copy"), "old\n")
        write(settings, "written by the new app\n")
        os.rmdir(settings + ".tmp")
        self.finish()
        self.assertEqual(read(settings), "new old\n")
        self.assertFalse(os.path.exists(settings + ".copy"))
        self.assertFalse(os.path.exists(self.mark))

    def test_a_fresh_install_has_nothing_to_move(self):
        os.makedirs(self.env["PORT_DATA"])
        self.assertEqual(bash("migrate_old_layout", self.env), (0, []))
        self.assertFalse(os.path.exists(self.env["PORT_SAVES"]))


PLIST = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>CFBundleShortVersionString</key><string>%s</string></dict></plist>
"""


class Migration(Base):
    """A game's own upgrade of an earlier version's files (kit games/<id>/installer/migrate.sh) runs after the swap
    with the replaced app's version. A pending mark with that version is written before the swap and removed only after
    the migration succeeded: a failed or cut-short run is retried by the next install, with the version first marked."""

    def setUp(self):
        super().setUp()
        self.kit = os.path.join(self.t, "kit")
        write(os.path.join(self.kit, "games", "gx", "game.json"), '{"title": "Some Game"}')
        self.env = dict(self.env, PORT_KIT=self.kit, PORT_GAME="gx")
        self.root = os.path.join(self.env["HOME"], "Library", "Application Support", "Some Game")
        self.mark = os.path.join(self.root, "migrate.pending")
        os.makedirs(os.path.dirname(self.env["PORT_APP"]))   # the installer makes the app's folder

    def hook(self, body):
        write(os.path.join(self.kit, "games", "gx", "installer", "migrate.sh"), body)

    def app(self, path, version):
        write(os.path.join(path, "Contents", "Info.plist"), PLIST % version)

    def new_app(self, version):
        self.app(os.path.join(self.env["PORT_WORK"], "app.new"), version)

    def test_a_game_without_a_migration_gets_no_mark(self):
        self.new_app("0.2.1")
        rc, out = bash("step_finish", self.env)
        self.assertEqual((rc, out), (0, ["CREATED " + self.env["PORT_APP"]]))
        self.assertFalse(os.path.exists(self.mark))

    def test_the_mark_is_written_before_the_swap_with_the_old_version(self):
        self.hook('echo "LOG migrated from $1"\n')
        self.app(self.env["PORT_APP"], "0.1.5")
        self.new_app("0.2.1")
        rc, out = bash('swap_app() { echo "LOG mark $(cat "%s")"; }; step_finish' % self.mark, self.env)
        self.assertEqual(rc, 0, out)
        self.assertEqual(out, ["LOG mark 0.1.5", "LOG migrated from 0.1.5"])
        self.assertFalse(os.path.exists(self.mark))

    def test_a_failed_migration_is_not_marked_done_and_the_next_install_retries_it(self):
        ok = os.path.join(self.t, "ok")
        self.hook('echo "LOG migrating from $1 in $PLAYER_ROOT"\n[ -e "%s" ]\n' % ok)
        self.app(self.env["PORT_APP"], "0.1.5")
        self.new_app("0.2.1")
        rc, out = bash("step_finish", self.env)
        self.assertEqual(rc, 0, out)                                    # the install itself is done
        self.assertIn("LOG migrating from 0.1.5 in %s" % self.root, out)
        self.assertTrue(any(l.startswith("LOG ") and "next install" in l for l in out), out)
        self.assertEqual(read(self.mark).strip(), "0.1.5")              # still pending
        # the next install (a rebuild of 0.2.1 over the 0.2.1 app the swap put in place) tries again, from 0.1.5
        write(ok)
        self.new_app("0.2.1")
        rc, out = bash("step_finish", self.env)
        self.assertEqual(rc, 0, out)
        self.assertIn("LOG migrating from 0.1.5 in %s" % self.root, out)
        self.assertFalse(os.path.exists(self.mark))                     # done
        self.new_app("0.2.2")
        rc, out = bash("step_finish", self.env)
        self.assertIn("LOG migrating from 0.2.1 in %s" % self.root, out)   # done: the replaced app's own version

    def assert_stopped_before_the_swap(self, rc, out, words):
        self.assertEqual(rc, 1, out)
        self.assertTrue(out[-1].startswith("ERROR ") and words in out[-1], out)
        self.assertFalse([l for l in out if l.startswith("CREATED")])
        self.assertTrue(os.path.exists(os.path.join(self.env["PORT_APP"], "Contents", "Info.plist")))     # the old app
        self.assertTrue(os.path.exists(os.path.join(self.env["PORT_WORK"], "app.new", "Contents", "Info.plist")))

    def test_a_mark_that_cannot_be_written_stops_before_the_swap(self):
        self.hook('echo "LOG migrated"\n')
        self.app(self.env["PORT_APP"], "0.1.5")
        self.new_app("0.2.1")
        write(self.root, "a file where the player folder goes")
        rc, out = bash("step_finish", self.env)
        self.assert_stopped_before_the_swap(rc, out, "migrate.pending")

    def test_a_mark_that_is_a_folder_or_unreadable_stops_before_the_swap(self):
        self.hook('echo "LOG migrated"\n')
        self.app(self.env["PORT_APP"], "0.1.5")
        self.new_app("0.2.1")
        os.makedirs(self.mark)
        rc, out = bash("step_finish", self.env)
        self.assert_stopped_before_the_swap(rc, out, "migrate.pending")
        os.rmdir(self.mark)
        write(self.mark, "0.1.5\n")
        os.chmod(self.mark, 0)
        self.addCleanup(lambda: os.path.exists(self.mark) and os.chmod(self.mark, 0o644))
        if os.access(self.mark, os.R_OK):
            self.skipTest("running as root")
        rc, out = bash("step_finish", self.env)
        self.assert_stopped_before_the_swap(rc, out, "migrate.pending")

    def test_a_mark_that_does_not_read_back_as_written_stops_before_the_swap(self):
        self.hook('echo "LOG migrated"\n')
        self.app(self.env["PORT_APP"], "0.1.5")
        self.new_app("0.2.1")
        rc, out = bash('mv() { command mv "$@" && printf "9.9\\n" > "$2"; }; step_finish', self.env)
        self.assert_stopped_before_the_swap(rc, out, "migrate.pending")

    def test_the_games_before_swap_script_runs_before_the_swap_and_its_failure_stops_there(self):
        self.hook('echo "LOG migrated"\n')
        before = os.path.join(self.kit, "games", "gx", "installer", "before_swap.sh")
        write(before, 'echo "LOG before $1 in $PLAYER_ROOT"\n')
        self.app(self.env["PORT_APP"], "0.1.5")
        self.new_app("0.2.1")
        rc, out = bash('swap_app() { echo "LOG swap"; }; step_finish', self.env)
        self.assertEqual(rc, 0, out)
        self.assertEqual(out, ["LOG before 0.1.5 in " + self.root, "LOG swap", "LOG migrated"])
        write(before, "exit 1\n")
        rc, out = bash("step_finish", self.env)
        self.assert_stopped_before_the_swap(rc, out, "earlier version")

    def test_an_unreadable_old_version_stops_before_the_swap(self):
        self.hook('echo "LOG migrated from $1"\n')
        write(os.path.join(self.env["PORT_APP"], "Contents", "Info.plist"), "not a plist")
        self.new_app("0.2.1")
        rc, out = bash("step_finish", self.env)
        self.assert_stopped_before_the_swap(rc, out, "version")

    def test_a_damaged_old_app_is_replaced_when_the_game_has_nothing_to_move(self):
        write(os.path.join(self.env["PORT_APP"], "Contents", "Info.plist"), "not a plist")
        self.new_app("0.2.1")
        rc, out = bash("step_finish", self.env)
        self.assertEqual((rc, out), (0, ["CREATED " + self.env["PORT_APP"]]))
        self.assertIn("0.2.1", read(os.path.join(self.env["PORT_APP"], "Contents", "Info.plist")))

    def test_an_old_app_with_no_version_is_version_empty(self):
        self.hook('echo "LOG migrated from [$1]"\n')
        write(os.path.join(self.env["PORT_APP"], "Contents", "Info.plist"), PLIST.replace("CFBundleShortVersionString", "X"))
        self.new_app("0.2.1")
        rc, out = bash("step_finish", self.env)
        self.assertEqual(rc, 0, out)
        self.assertEqual(out[-1], "LOG migrated from []")

    def test_a_run_cut_short_after_the_swap_is_retried_with_the_marked_version(self):
        self.hook('echo "LOG migrating from $1"\n')
        self.app(self.env["PORT_APP"], "0.1.5")
        self.new_app("0.2.1")
        rc, out = bash("mark_migration 0.1.5; swap_app", self.env)    # the run ends before the migration
        self.assertEqual(rc, 0, out)
        self.new_app("0.2.1")
        rc, out = bash("step_finish", self.env)
        self.assertEqual(rc, 0, out)
        self.assertIn("LOG migrating from 0.1.5", out)
        self.assertFalse(os.path.exists(self.mark))


class GameRunning(Base):
    """The settings and saves move only while the game is not running (it writes them on quit): the install refuses
    at its start and before the swap, and waits (Stop still works) at the end of the app step."""

    def setUp(self):
        super().setUp()
        kit = os.path.join(self.t, "kit")
        write(os.path.join(kit, "games", "gx", "game.json"), '{"title": "Some Game"}')
        self.env = dict(self.env, PORT_KIT=kit, PORT_GAME="gx")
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
