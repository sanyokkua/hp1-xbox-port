# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""tools/switchaudit.py: where it looks for the generated code, what it says when there is none, and which missing arms
of a switch count as lost. The XBE reader is a stand-in; capstone is one too except in ShortSwitch, which needs the real
one (run with .venv/bin/python3; skipped without it)."""
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
STUBS = {"sigmatch.py": "def load(path):\n    return []\n\n\ndef read(secs, va, n):\n    return None\n",
         "capstone/__init__.py": "CS_ARCH_X86 = CS_MODE_32 = 0\n\n\nclass Cs:\n    def __init__(self, *args):\n"
                                 "        pass\n",
         "capstone/x86.py": "X86_OP_IMM = X86_OP_MEM = X86_OP_REG = 0\n"}
LIFTED = "void sub_00011000(void)\n{\n    MEM32(eax * 4 + 0x12000); /* switch: 3 entries */\n}\n"


class SwitchAudit(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir, True)
        for name, text in STUBS.items():
            self.write("tools/" + name, text)
        shutil.copy(ROOT / "tools/switchaudit.py", self.dir / "tools")
        self.write("engine/xboxrecomp/tools/disasm/output/functions.json", "[]")

    def write(self, rel, text):
        path = self.dir / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def audit(self):
        env = {k: v for k, v in os.environ.items() if k not in ("RECOMP_GEN_DIR", "GAME_XBE", "PYTHONPATH")}
        return subprocess.run(["/usr/bin/python3", "-B", str(self.dir / "tools/switchaudit.py"), "gx"], env=env,
                              capture_output=True, text=True, timeout=60)

    def test_reads_the_release_builds_gen_folder(self):
        self.write("build/gen/gx/recomp_0000.c", LIFTED)
        r = self.audit()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("switchaudit: 1 switches", r.stdout)

    def test_no_switch_found_fails_with_a_message(self):
        r = self.audit()
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("no switches found in", r.stderr)


# cmp eax, 3; ja; a jump through the table at 0x12000: the bound is 4 arms
CODE = "8bc8" "83f803" "7709" "90" "90" "ff248500200100"
ARMS = (0x11100, 0x11110, 0x11120, 0x11130)
XBE = """import struct

SECS = [(".text", 0x11000, bytes.fromhex("%s")), (".rdata", 0x12000, struct.pack("<4I", %s))]


def load(path):
    return [(name, va, len(raw), raw) for name, va, raw in SECS]


def read(secs, va, n):
    for _name, base, _size, raw in secs:
        if base <= va < base + len(raw):
            return raw[va - base:va - base + n]
""" % (CODE, ", ".join(map(str, ARMS)))


@unittest.skipIf(importlib.util.find_spec("capstone") is None, "needs capstone")
class ShortSwitch(unittest.TestCase):
    """A switch lifted with 3 of its 4 arms: the first one goes through the indirect tail call."""

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir, True)
        SwitchAudit.write(self, "tools/sigmatch.py", XBE)
        shutil.copy(ROOT / "tools/switchaudit.py", self.dir / "tools")
        SwitchAudit.write(self, "engine/xboxrecomp/tools/disasm/output/functions.json",
                          '[{"start": "0x11000", "end": "0x11200"}]')
        gotos = "".join("    if (_jt == 0x%08Xu) goto loc_%08X;\n" % (a, a) for a in ARMS[1:])
        SwitchAudit.write(self, "build/gen/gx/recomp_0000.c",
                          "void sub_00011000(void)\n{\n    { uint32_t _jt = MEM32(eax * 4 + 0x12000); "
                          "/* switch: 3 entries, 3 targets */\n%s    RECOMP_ITAIL(_jt); }\n}\n" % gotos)

    def audit(self, *entries):
        rows = "".join("    { 0x%08Xu, (recomp_func_t)sub_%08X },\n" % (a, a) for a in entries)
        SwitchAudit.write(self, "build/gen/gx/recomp_dispatch.c",
                          "static const recomp_entry_t g_recomp_table[] = {\n%s};\n" % rows)
        env = {k: v for k, v in os.environ.items() if k not in ("RECOMP_GEN_DIR", "GAME_XBE")}
        return subprocess.run([sys.executable, "-B", str(self.dir / "tools/switchaudit.py"), "gx"], env=env,
                              capture_output=True, text=True, timeout=60)

    def test_an_arm_in_the_dispatch_table_is_not_lost(self):
        r = self.audit(0x11000, ARMS[0])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("0 short (0 outside alias copies), 1 whole through the dispatch table", r.stdout)

    def test_an_arm_whose_lift_failed_is_still_short(self):
        SwitchAudit.write(self, "build/gen/gx/recomp_0001.c",
                          "/* FAILED: sub_%08X at 0x%08X */\nvoid sub_%08X(void) { }\n" % ((ARMS[0],) * 3))
        r = self.audit(0x11000, ARMS[0])
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("SHORT sub_00011000", r.stdout)

    def test_an_arm_that_is_nowhere_is_still_short(self):
        r = self.audit(0x11000, ARMS[1])
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("1 short (1 outside alias copies), 0 whole through the dispatch table", r.stdout)
        self.assertIn("SHORT sub_00011000", r.stdout)


if __name__ == "__main__":
    unittest.main()
