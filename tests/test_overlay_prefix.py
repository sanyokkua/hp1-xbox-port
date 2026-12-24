# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""The overlay's files are the same in every port: none holds a per-port placeholder, the build gives OVERLAY_PREFIX.
Run: python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import os
import unittest

OVERLAY = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "overlay")


class Prefix(unittest.TestCase):
    def test_no_placeholder_in_the_overlay(self):
        found = []
        for root, dirs, names in os.walk(OVERLAY):
            dirs[:] = [d for d in dirs if d != "third_party"]
            for name in names:
                if name.endswith((".h", ".c", ".cpp", ".mm", ".sh", ".cmake")):
                    with open(os.path.join(root, name), encoding="utf-8") as f:
                        if "@PREFIX@" in f.read():
                            found.append(name)
        self.assertEqual(found, [])


if __name__ == "__main__":
    unittest.main()
