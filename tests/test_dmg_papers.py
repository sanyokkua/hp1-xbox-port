# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests of installer/dmg/papers.py: the read-me, the news and the credits of a DMG.
Run: python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import base64
import html
import json
import os
import re
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
PAPERS = os.path.join(HERE, "..", "installer", "dmg", "papers.py")
README = """# X

## Install

**You need:**

- a Mac, a line
  that goes on;
- 2 GB, see [the guide](docs/player-guide.md).

**Steps:**

1. Open it. It takes about 3 minutes on an M1 Pro. Play.

## Controls and settings

| | Keys |
|---|---|
| `Quit` | **Cmd+Q** |

## Known issues

- one <tag>

## Credits

| Project | License |
|---|---|
| [SDL](https://example.org) | Zlib |

[all](NOTICE)

## License

MIT.

## Legal notice

not this
"""
GUIDE = """# Player guide

## Saving and quitting

It saves in its menus. To quit, press **Cmd+Q**. In the menus
your progress is saved first.

More about saves.

## Files and folders

In `~/Library`. See [below](#update-and-remove).

## Update and remove

**Update:** open it, see [solutions](troubleshooting.md).

![A picture](screenshots/gx/a.png)
"""
CHANGELOG = """# Changelog

## Unreleased

- secret

## 0.2.0 (2026-12-27)

An update.

### Game

- Fixed: **one** thing
  on two lines.

## 0.1.0 (2026-12-01)

- First, see [notes](docs/a.md).
"""
PICTURE = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg=="      # one pixel


class Papers(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        os.mkdir(os.path.join(self.root, "out"))
        self.write("installer/installer.json", json.dumps(
            {"title": "Game X", "installer_name": "Series 4 Game X", "version": "0.2.0", "source": "https://github.com/a/b"}))
        self.write("docs/player-guide.md", GUIDE)
        self.write("docs/screenshots/macos/2-open-anyway.png", "png")
        self.write("CHANGELOG.md", CHANGELOG)
        self.write("README.md", README)

    def write(self, rel, text):
        path = os.path.join(self.root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(text)

    def make(self, code=0):
        r = subprocess.run(["/usr/bin/python3", "-IB", PAPERS, self.root, os.path.join(self.root, "out")], capture_output=True, text=True)
        self.assertEqual(r.returncode, code, r.stderr)

    def out(self, name):
        with open(os.path.join(self.root, "out", name), encoding="utf-8-sig") as f:
            return f.read()

    def test_the_read_me(self):
        self.make()
        page = self.out("Read me first.html")
        blob = "https://github.com/a/b/blob/v0.2.0/"
        for text in ("<li>Open <b>Series 4 Game X - Installer 0.2.0</b> in this window.", "<li>a Mac, a line that goes on;</li>",
                     '<li>2 GB, see <a href="%sdocs/player-guide.md">the guide</a>.</li>' % blob, "It takes about 3 minutes on an M1 Pro.</li>",
                     "<pre>xattr -dr com.apple.quarantine</pre>", '<ol start="3"><li>Type a space.',
                     "<tr><th></th><th>Keys</th></tr>", "<td><code>Quit</code></td><td><b>Cmd+Q</b></td>", '<div class="keep page"><h2>Install the game</h2>',
                     "data:image/png;base64,cG5n", "<li>one &lt;tag&gt;</li>", '<a href="%sdocs/troubleshooting.md">solutions</a>' % blob,
                     '<a href="%sdocs/player-guide.md#update-and-remove">below</a>' % blob):
            self.assertIn(text, page)
        self.assertEqual(page.count("<img"), 1)          # the pictures a port has no file for are left out
        self.assertNotRegex(page, r"\{\w+\}")

    def test_the_picture_is_an_example(self):
        self.make()
        page = self.out("Read me first.html")
        self.assertIn("The picture is an example: your installer has another name.", page)
        self.assertNotIn("older installer", page)

    def test_quitting_is_told_as_the_player_guide_does(self):
        self.make()
        self.assertIn("<p>To quit, press <b>Cmd+Q</b>. In the menus your progress is saved first.</p>", self.out("Read me first.html"))
        self.write("docs/player-guide.md", GUIDE.replace("To quit, press", "Press"))
        self.make(code=1)

    def test_a_folder_is_named_only_where_the_installer_takes_one(self):
        self.make()
        self.assertNotIn("folder with the game", self.out("Read me first.html"))
        self.write("installer/installer.json", json.dumps({"title": "Game X", "version": "0.2.0", "source": "https://github.com/a/b",
                                                           "accepts": {"extensions": ["iso"], "folders": True}}))
        self.make()
        self.assertEqual(self.out("Read me first.html").count("disc image or the folder with the game's files on the window"), 2)

    def test_the_first_start_of_an_xbox_360_game(self):
        """The README says what the first start does and how long it takes; the read-me repeats it at the step "Play"."""
        config = {"title": "Game X", "version": "0.2.0", "source": "https://github.com/a/b", "platform": "Xbox 360"}
        self.write("installer/installer.json", json.dumps(config))
        self.make(code=1)
        self.write("README.md", README.replace("## Controls and", "**First start:** the game prepares its graphics\n(shaders) once. "
                                               "It takes 2 minutes.\n\n## Controls and"))
        self.make()
        page = self.out("Read me first.html")
        self.assertIn("The game runs without the installer. <b>First start:</b> the game prepares its graphics (shaders) once. It takes 2 minutes.</li>", page)
        self.assertIn("It takes about 3 minutes on an M1 Pro.</li>", page)      # the time of the installation stays its own
        config["platform"] = "Xbox"
        self.write("installer/installer.json", json.dumps(config))
        self.write("README.md", README)
        self.make()
        self.assertNotIn("First start", self.out("Read me first.html"))

    def test_no_command_is_broken_in_the_pdf(self):
        """A command that wraps is copied with a line break inside: read the PDF's text with the longest name a port has."""
        self.write("installer/installer.json", json.dumps({"title": "Harry Potter and the Deathly Hallows - Part 1", "version": "0.2.0",
                   "installer_name": "Harry Potter 7 Part 1 Deathly Hallows", "source": "https://github.com/a/b"}))
        self.make()
        out = os.path.join(self.root, "out")
        self.write("out/text.swift", "import PDFKit\nprint(PDFDocument(url: URL(fileURLWithPath: CommandLine.arguments[1]))!.string!)\n")
        for source, tool in ((os.path.join(os.path.dirname(PAPERS), "html_to_pdf.swift"), "pdf"), (os.path.join(out, "text.swift"), "text")):
            subprocess.run(["swiftc", "-o", os.path.join(out, tool), source], check=True)
        pdf = os.path.join(out, "a.pdf")
        # the maker waits for the pictures: one that cannot be shown stops it, instead of leaving an empty space
        broken = subprocess.run([os.path.join(out, "pdf"), os.path.join(out, "Read me first.html"), pdf], stderr=subprocess.DEVNULL)
        self.assertEqual(broken.returncode, 4)
        with open(os.path.join(self.root, "docs/screenshots/macos/2-open-anyway.png"), "wb") as f:
            f.write(base64.b64decode(PICTURE))
        self.make()
        subprocess.run([os.path.join(out, "pdf"), os.path.join(out, "Read me first.html"), pdf], check=True, stderr=subprocess.DEVNULL)
        text = subprocess.run([os.path.join(out, "text"), pdf], check=True, capture_output=True, text=True).stdout
        lines = [line.strip() for line in text.splitlines()]
        page = self.out("Read me first.html")
        commands = [html.unescape(c) for block in re.findall(r"<pre>(.*?)</pre>", page, re.S) for c in block.splitlines()]
        self.assertEqual(commands, ["xattr -dr com.apple.quarantine", "sudo xattr -dr com.apple.quarantine"])
        for command in commands:
            self.assertIn(command, lines)
        self.assertTrue(any("xcode-select --install" in line for line in lines))

    def test_the_news(self):
        self.make()
        self.assertEqual(self.out("What's new.txt"), "What's new in Game X for Mac\n\n\n0.2.0 (2026-12-27)\n==================\n\nAn update.\n\n"
                         "GAME\n- Fixed: one thing on two lines.\n\n\n0.1.0 (2026-12-01)\n==================\n\n- First, see notes.\n")

    def test_the_credits(self):
        self.make()
        page = self.out("Credits and licenses.html")
        self.assertIn('<a href="https://github.com/a/b/blob/v0.2.0/NOTICE">all</a>', page)
        self.assertIn("MIT.", page)
        self.assertNotIn("not this", page)

    def test_a_missing_section_stops_it(self):
        self.write("README.md", README.replace("## Known issues", "## Issues"))
        self.make(code=1)


if __name__ == "__main__":
    unittest.main()
