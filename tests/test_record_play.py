# SPDX-License-Identifier: MIT
"""tools/record_play.sh with a stand-in game: which settings and which menu presses a replay starts with."""
import json
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Prints what it was started with, changes a setting in the menu, starts a level, and may change it again in play.
FAKE = r'''#!/bin/bash
echo "script=$RECOMP_PAD_SCRIPT"
echo "from=${FK_PAD_FROM-unset}"
find "$HOME" -path '*/player/settings.ini' -exec sed 's/^/kept: /' {} \;
P="$HOME/Library/Application Support/Fake/player"
if [ -n "$FK_PAD_RECORD" ]; then
    [ -n "$FAKE_MENU" ] && { mkdir -p "$P"; echo "$FAKE_MENU" > "$P/settings.ini"; }
    echo press > "$FK_PAD_RECORD"
fi
printf '0 a | x\n1 b | x\n' > "$FK_STEP_LOG"
if [ -n "$FK_PAD_RECORD" ]; then
    sleep 2.5
    [ -n "$FAKE_PLAY" ] && { mkdir -p "$P"; echo "$FAKE_PLAY" > "$P/settings.ini"; }
    exit 0
fi
exec sleep 8
'''


class RecordPlay(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir, True)
        (self.dir / "tools").mkdir()
        shutil.copy(ROOT / "tools/record_play.sh", self.dir / "tools")
        self.game = self.dir / "games/fake"
        self.game.mkdir(parents=True)
        (self.game / "game.json").write_text(json.dumps({"prefix": "FK"}))
        (self.dir / "game/fake").mkdir(parents=True)
        (self.dir / "game/fake/default.xbe").write_text("x")
        self.bin = self.dir / "fake_bin"
        self.bin.write_text(FAKE)
        self.bin.chmod(0o755)
        self.out = self.dir / "rec"

    def tool(self, *args, **env):
        return subprocess.run(["bash", str(self.dir / "tools/record_play.sh"), *args], text=True, capture_output=True,
                              env={**os.environ, **env}, timeout=60)

    def record(self, **env):
        r = self.tool("fake", str(self.out), str(self.bin), **env)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r

    def replay(self, *extra):
        r = self.tool("--replay", "fake", str(self.out), str(self.bin), *extra)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("IDENTICAL: 2 ticks", r.stdout)
        return r, (self.out / "replay.log.txt").read_text()

    def test_a_setting_changed_in_play_is_not_there_at_the_replays_start(self):
        r = self.record(FAKE_MENU="skip=0", FAKE_PLAY="skip=1")
        self.assertIn("skip=1", r.stdout)               # the recording says what changed in play
        r, log = self.replay()
        self.assertIn("kept: skip=0", log)
        self.assertNotIn("skip=1", log)

    def test_a_setting_first_made_in_play_leaves_the_start_at_the_defaults(self):
        self.record(FAKE_PLAY="skip=1")
        self.assertNotIn("kept:", self.replay()[1])

    def test_a_setting_made_in_the_menu_is_kept(self):
        r = self.record(FAKE_MENU="skip=0")
        self.assertNotIn("changed", r.stdout)
        self.assertIn("kept: skip=0", self.replay()[1])

    def test_an_old_recording_starts_with_its_end_settings_and_says_so(self):
        self.record(FAKE_MENU="skip=0", FAKE_PLAY="skip=1")
        (self.out / "settings-start.ini").unlink()
        r, log = self.replay()
        self.assertIn("kept: skip=1", log)
        self.assertIn("settings it ended with", r.stdout)

    def test_the_games_own_menu_route_replaces_the_start_presses(self):
        self.record()
        self.assertIn("script=2000:start:150,3500:start:150", self.replay()[1])
        (self.game / "replay_menu.txt").write_text("2500:start:150,36000:a:150\n")
        self.assertIn("script=2500:start:150,36000:a:150\n", self.replay()[1])
        self.assertIn("script=9:b:1\n", self.replay("RECOMP_PAD_SCRIPT=9:b:1")[1])

    def test_a_game_that_records_whole_sessions_gets_no_start_level_and_no_presses(self):
        self.record()
        self.assertIn("from=1\n", (self.out / "log.txt").read_text())
        self.assertIn("from=1\n", self.replay()[1])
        (self.game / "game.json").write_text(json.dumps({"prefix": "FK", "record_whole_session": True}))
        shutil.rmtree(self.out)
        self.record()
        self.assertIn("from=unset\n", (self.out / "log.txt").read_text())
        log = self.replay()[1]
        self.assertIn("from=unset\n", log)
        self.assertIn("script=\n", log)


if __name__ == "__main__":
    unittest.main()
