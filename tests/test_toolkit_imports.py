# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Every Python module of the vendored toolkit (engine/xboxrecomp/tools) imports: none is left pointing at a removed one.
Ghidra's scripts run inside Ghidra only. Needs capstone, as the lifter does.
Run: python3 -IB -m unittest discover -s tests -p 'test_*.py'
"""
import os
import subprocess
import sys
import unittest

TOOLKIT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "engine", "xboxrecomp")
# one process imports one module; a __main__ without a guard runs its main and exits, which is an import that worked
IMPORT = """
import importlib, sys
sys.path.insert(0, sys.argv[1]); name = sys.argv[2]; sys.argv = [name, "--help"]
try:
    importlib.import_module(name)
except SystemExit:
    pass
"""


def modules():
    for root, dirs, names in os.walk(os.path.join(TOOLKIT, "tools")):
        dirs[:] = sorted(d for d in dirs if d not in ("ghidra_scripts", "output", "__pycache__"))
        for n in sorted(names):
            if n.endswith(".py"):
                yield os.path.relpath(os.path.join(root, n[:-3]), TOOLKIT).replace(os.sep, ".")


class Imports(unittest.TestCase):
    def test_every_module_imports(self):
        names = list(modules())
        self.assertGreater(len(names), 50)
        failed = []
        for name in names:
            r = subprocess.run([sys.executable, "-B", "-c", IMPORT, TOOLKIT, name], capture_output=True, text=True,
                               cwd=TOOLKIT, timeout=60)
            if r.returncode:
                failed.append("%s: %s" % (name, (r.stderr.strip().splitlines() or ["?"])[-1]))
        self.assertEqual(failed, [], "%d modules" % len(names))


if __name__ == "__main__":
    unittest.main()
