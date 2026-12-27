# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The porting kit authors
"""installer/dmg/own_icon.py accepts the installer's own icon and nothing else."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.realpath(__file__))
DMG = os.path.join(HERE, "..", "installer", "dmg")
sys.path.insert(0, DMG)
import own_icon  # noqa: E402

SVG = '<svg xmlns="http://www.w3.org/2000/svg" width="1024" height="1024"><rect width="1024" height="1024" fill="%s"/></svg>'
ICON = os.path.join("One - Installer 1.0.app", "Contents", "Resources", "icon.icns")


class OwnIcon(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.made = tempfile.mkdtemp()
        cls.addClassCleanup(shutil.rmtree, cls.made)
        for name, color in (("own", "#1565c0"), ("foreign", "#c01515")):
            with open(os.path.join(cls.made, name + ".svg"), "w") as f:
                f.write(SVG % color)
            subprocess.run(["/bin/bash", os.path.join(DMG, "make_icon.sh"), os.path.join(cls.made, name + ".svg"), os.path.join(cls.made, name + ".icns")], check=True)

    def setUp(self):
        self.t = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.t)
        self.top, self.port = os.path.join(self.t, "dmg"), os.path.join(self.t, "port")
        self.put("own.svg", self.port, "installer/icon.svg")

    def put(self, name, *to):
        path = os.path.join(*to)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        shutil.copy(os.path.join(self.made, name), path)

    def test_the_own_icon(self):
        self.put("own.icns", self.top, ICON)
        self.assertEqual(own_icon.find(self.top, self.port), ICON)

    def test_a_foreign_icon_at_the_same_path(self):
        self.put("foreign.icns", self.top, ICON)
        self.assertIsNone(own_icon.find(self.top, self.port))

    def test_no_drawing(self):
        self.put("own.icns", self.top, ICON)
        os.remove(os.path.join(self.port, "installer/icon.svg"))
        self.assertIsNone(own_icon.find(self.top, self.port))

    def test_two_apps(self):
        self.put("own.icns", self.top, ICON)
        self.put("own.icns", self.top, ICON.replace("One", "Two"))
        self.assertIsNone(own_icon.find(self.top, self.port))

    def test_another_place(self):
        self.put("own.icns", self.top, ICON.replace("icon.icns", "kit/icon.icns"))
        self.assertIsNone(own_icon.find(self.top, self.port))


if __name__ == "__main__":
    unittest.main()
