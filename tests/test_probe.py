# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import zipfile

import xdvdfs_build as B

ROOT = Path(__file__).resolve().parents[1]
PROBE = ROOT / "installer/probe.py"
CHECK = ROOT / "mac/xbe_check.py"
PYTHON = ["/usr/bin/python3", "-IB"]
TITLE_ID = 0x12340001
SECTIONS = [(".text", b"code", None), (".data", b"data", None)]
COPY = ["default.xbe", "first.bin", "Data"]
NOT_READY = "The second test port is still in development."


class ProbeCase(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def run_probe(self, target=None, script=PROBE):
        args = [] if target is None else [target]
        process = subprocess.run([*PYTHON, script, *args], capture_output=True, text=True, timeout=60)
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertEqual(len(process.stdout.splitlines()), 1, process.stdout)
        result = json.loads(process.stdout)
        self.assertEqual(set(result), {
            "verdict", "game_id", "game", "platform", "region", "edition", "kind",
            "size_bytes", "hash", "message", "expected", "missing",
        })
        return result

    # the other top-level names of the test games' copy lists, so an image is complete unless a test says otherwise
    REST = {"first.bin": b"x", "Data": {"x.bin": b"x"}, "second.bin": b"x"}

    def image(self, xbe, name="game.iso", rest=None):
        path = self.root / name
        tree = {} if xbe is None else dict(self.REST if rest is None else rest, **{"default.xbe": xbe})
        B.write_image(path, B.build(tree)[0])
        return path


class KitTests(ProbeCase):
    def setUp(self):
        super().setUp()
        self.kit = self.root / "kit"
        self.probe = self.kit / "bin/probe"
        for source, target in ((PROBE, self.probe), (CHECK, self.kit / "mac/xbe_check.py"),
                               (ROOT / "mac/xdvdfs.py", self.kit / "mac/xdvdfs.py")):
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
        self.second = B.write_game(self.kit / "games", {
            "id": "second", "title": "Second Test Game", "disc": "Second Test Game (USA, Europe)",
            "copy": ["default.xbe", "second.bin"], "ready": False, "not_ready_message": NOT_READY,
        }, TITLE_ID + 1, SECTIONS)
        self.first = B.write_game(self.kit / "games", {
            "id": "first", "title": "First Test Game", "disc": "First Test Game (USA)",
            "copy": COPY, "ready": True, "not_ready_message": "",
        }, TITLE_ID, SECTIONS)

    def run_probe(self, target=None):
        return super().run_probe(target, self.probe)

    def folder(self, xbe, names=()):
        path = self.root / "folder"
        path.mkdir()
        if xbe is not None:
            (path / "DEFAULT.XBE").write_bytes(xbe)
        for name in names:
            (path / name).write_bytes(b"x")
        return path

    def test_ok_and_hash(self):
        xbe = B.fake_xbe(TITLE_ID, SECTIONS)
        image = self.image(xbe, "game.xiso")
        result = self.run_probe(image)
        self.assertEqual((result["verdict"], result["game_id"], result["game"]), ("ok", "first", self.first["title"]))
        self.assertEqual((result["platform"], result["region"], result["edition"]), ("Xbox", "USA", "title 12340001"))
        self.assertEqual((result["kind"], result["size_bytes"]), ("image", image.stat().st_size))
        self.assertEqual(result["hash"], {"file": "default.xbe", "algo": "sha1", "value": hashlib.sha1(xbe).hexdigest()})

    def test_an_image_without_a_listed_item_is_incomplete(self):
        rest = dict(self.REST)
        del rest["first.bin"]
        result = self.run_probe(self.image(B.fake_xbe(TITLE_ID, SECTIONS), rest=rest))
        self.assertEqual((result["verdict"], result["game_id"]), ("incomplete", "first"))
        self.assertEqual((result["expected"], result["missing"]), (COPY, ["first.bin"]))

    def test_second_title_id_is_not_ready(self):
        result = self.run_probe(self.image(B.fake_xbe(TITLE_ID + 1, SECTIONS)))
        self.assertEqual((result["verdict"], result["game_id"], result["game"]),
                         ("not_ready", "second", self.second["title"]))
        self.assertEqual(result["message"], NOT_READY)
        self.assertEqual((result["region"], result["edition"]), ("USA, Europe", "title 12340002"))

    def test_wrong_game_lists_titles(self):
        result = self.run_probe(self.image(B.fake_xbe(7, SECTIONS)))
        self.assertEqual((result["verdict"], result["game_id"], result["game"]), ("wrong_game", "", ""))
        self.assertEqual(result["message"], "This is an Xbox game, but not one this installer supports "
                         "(First Test Game, Second Test Game).")

    def test_wrong_section_header(self):
        for sections in (SECTIONS[:1], [(".wrong", b"code", None), SECTIONS[1]],
                         [(".text", b"code!", None), SECTIONS[1]],
                         [(".text", b"code", "00" * 20), SECTIONS[1]]):
            with self.subTest(sections=sections):
                result = self.run_probe(self.image(B.fake_xbe(TITLE_ID, sections)))
                self.assertEqual((result["verdict"], result["game_id"]), ("wrong_edition", "first"))
                self.assertIn(self.first["title"], result["message"])
                self.assertIn("another build or region", result["message"])

    def test_modified_non_text(self):
        digest = self.first["xbe"]["sections"][1][2]
        xbe = B.fake_xbe(TITLE_ID, [SECTIONS[0], (".data", b"fake", digest)])
        result = self.run_probe(self.image(xbe))
        self.assertEqual(result["verdict"], "wrong_edition")
        self.assertIn("a modified executable", result["message"])

    def test_media_patched_text_and_cli_game_filter(self):
        digest = self.first["xbe"]["sections"][0][2]
        xbe = B.fake_xbe(TITLE_ID, [(".text", b"fake", digest), SECTIONS[1]])
        self.assertEqual(self.run_probe(self.image(xbe))["verdict"], "ok")
        path = self.root / "default.xbe"
        path.write_bytes(xbe)
        for game, code, message in (("first", 0, "media-patched"), ("second", 4, "First Test Game")):
            with self.subTest(game=game):
                process = subprocess.run([*PYTHON, self.kit / "mac/xbe_check.py", "--game", game, path],
                                         capture_output=True, text=True, timeout=60)
                self.assertEqual(process.returncode, code, process.stderr)
                self.assertEqual(len(process.stdout.splitlines()), 1)
                self.assertIn(message, process.stdout)

    def test_complete_folder_is_case_insensitive(self):
        xbe = B.fake_xbe(TITLE_ID, SECTIONS)
        folder = self.folder(xbe, ["FIRST.BIN"])
        (folder / "data").mkdir()
        result = self.run_probe(folder)
        self.assertEqual((result["verdict"], result["kind"]), ("ok", "folder"))
        self.assertEqual((result["expected"], result["missing"]), (COPY, []))
        self.assertEqual(result["size_bytes"], len(xbe) + 1)

    def test_incomplete_folder_uses_identified_games_copy_list(self):
        result = self.run_probe(self.folder(B.fake_xbe(TITLE_ID + 1, SECTIONS), ["first.bin"]))
        self.assertEqual((result["verdict"], result["game_id"]), ("incomplete", "second"))
        self.assertEqual((result["expected"], result["missing"]), (self.second["copy"], ["second.bin"]))

    def test_missing_xbe_uses_copy_list_without_identifying_game(self):
        result = self.run_probe(self.folder(None, ["SECOND.BIN"]))
        self.assertEqual((result["verdict"], result["game_id"], result["game"]), ("incomplete", "", ""))
        self.assertEqual((result["expected"], result["missing"]), (self.second["copy"], ["default.xbe"]))

    def test_unrelated_folder(self):
        self.assertEqual(self.run_probe(self.folder(None, ["notes.txt"]))["verdict"], "not_platform")

    def test_symlink_refusal(self):
        folder = self.folder(B.fake_xbe(TITLE_ID, SECTIONS), ["first.bin"])
        (folder / "Data").mkdir()
        (folder / "Data/link").symlink_to(folder / "first.bin")
        self.assertEqual(self.run_probe(folder)["verdict"], "unreadable")

    def test_cue_bin(self):
        data, _ = B.build(dict(self.REST, **{"default.xbe": B.fake_xbe(TITLE_ID, SECTIONS)}))
        binary = self.root / "game.bin"
        binary.write_bytes(B.to_raw(data))
        cue = self.root / "game.cue"
        cue.write_text('FILE "game.bin" BINARY\n  TRACK 01 MODE1/2352\n')
        for path in (cue, binary):
            with self.subTest(path=path):
                self.assertEqual(self.run_probe(path)["verdict"], "ok")

    def test_writes_nothing(self):
        image = self.image(B.fake_xbe(TITLE_ID, SECTIONS))

        def snapshot():
            return {p.relative_to(self.root): (p.stat().st_mtime_ns, p.stat().st_size)
                    for p in self.root.rglob("*")}

        before = snapshot()
        self.assertEqual(self.run_probe(image)["verdict"], "ok")
        self.assertEqual(snapshot(), before)


class RealCatalogTests(ProbeCase):
    def manifests(self):
        """Every games/<id>/game.json of this repo, in id order."""
        games = [(path.parent.name, json.loads(path.read_text())) for path in ROOT.glob("games/*/game.json")]
        self.assertTrue(games)
        return sorted(games)

    def test_game_catalog(self):
        spec = importlib.util.spec_from_file_location("xbe_check", CHECK)
        check = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(check)
        games = check.load_games()
        self.assertEqual([game["id"] for game in games], [folder for folder, _ in self.manifests()])
        title_ids = [int(game["xbe"]["title_id"], 16) for game in games]
        self.assertEqual(title_ids, [int(game["xbe"]["title_id"], 16) for _, game in self.manifests()])
        self.assertEqual(len(set(title_ids)), len(title_ids))
        self.assertEqual(check.check(b"nope"), (2, "not an XBE"))

    def test_real_section_headers_with_fake_data_are_refused(self):
        for folder, game in self.manifests():
            with self.subTest(game=folder):
                sections = [(name, bytes(size), digest) for name, size, digest in game["xbe"]["sections"]]
                image = self.image(B.fake_xbe(int(game["xbe"]["title_id"], 16), sections), folder + ".iso")
                result = self.run_probe(image)
                self.assertEqual((result["verdict"], result["game_id"], result["game"]),
                                 ("wrong_edition", folder, game["title"]))
                self.assertIn("a modified executable", result["message"])

    def test_zip_refusal(self):
        archive = self.root / "game.zip"
        with zipfile.ZipFile(archive, "w") as zipped:
            zipped.writestr("a.txt", "hi")
        self.assertEqual(self.run_probe(archive)["verdict"], "not_platform")

    def test_truncated_image(self):
        path = self.image(B.fake_xbe(TITLE_ID, SECTIONS))
        with path.open("r+b") as image:
            image.truncate(33 * 2048 + 100)
        self.assertEqual(self.run_probe(path)["verdict"], "unreadable")

    def test_not_platform(self):
        for xbe in (None, b"hello", b"XBEH"):
            with self.subTest(xbe=xbe):
                self.assertEqual(self.run_probe(self.image(xbe))["verdict"], "not_platform")

    def test_missing_input(self):
        self.assertEqual(self.run_probe()["verdict"], "unreadable")
        self.assertEqual(self.run_probe(self.root / "missing.iso")["verdict"], "unreadable")


if __name__ == "__main__":
    unittest.main()
