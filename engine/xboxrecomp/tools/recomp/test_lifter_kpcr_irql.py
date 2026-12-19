"""fs:[0x24] (KPCR.Irql) and fs:[0x58] (DpcRoutineActive) are per-thread state, not memory.

FlatOut 2's DirectSound lock (0x24EF10) reads it to decide whether to raise to
DISPATCH_LEVEL. Read as memory it was always 0, so inside an interrupt routine
the lock dropped the routine's IRQL to 2 and later "lowered" it back to 16.
fs:[0x58] is KPRCB.DpcRoutineActive, which XAPI's waits branch on.
"""
import os
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, ROOT)

from tools.recomp import config  # noqa: E402
from tools.recomp.translator import FunctionTranslator  # noqa: E402

BASE = 0x00010000


def _lift(code):
    config._install([config.Section(".text", BASE, len(code), 0, len(code), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin="kpcr-irql")
    db = {BASE: {"start": hex(BASE), "end": BASE + len(code), "name": "f",
                 "_addr": BASE, "size": len(code)}}
    return FunctionTranslator(code, db).translate_function(BASE, db[BASE])


class KpcrIrqlTest(unittest.TestCase):
    def test_movzx_byte_fs_24_reads_the_thread_irql(self):
        # movzx eax, byte ptr fs:[0x24]; ret
        out = _lift(bytes.fromhex("640fb60524000000c3"))
        self.assertIn("xbox_CurrentIrql()", out)
        self.assertNotIn("XBOX_FS_BASE + 0x24", out)

    def test_mov_al_fs_24_reads_the_thread_irql(self):
        # mov al, byte ptr fs:[0x24]; ret
        out = _lift(bytes.fromhex("64a024000000c3"))
        self.assertIn("xbox_CurrentIrql()", out)

    def test_other_fs_fields_stay_memory(self):
        # mov eax, dword ptr fs:[0x28]; movzx ecx, byte ptr fs:[0x25]; ret
        out = _lift(bytes.fromhex("64a128000000640fb60d25000000c3"))
        self.assertIn("XBOX_FS_BASE + 0x28", out)
        self.assertIn("XBOX_FS_BASE + 0x25", out)
        self.assertNotIn("xbox_CurrentIrql", out)

    def test_dword_fs_58_reads_the_thread_dpc_state(self):
        # mov eax, dword ptr fs:[0x58]; ret  (KPRCB.DpcRoutineActive)
        out = _lift(bytes.fromhex("64a158000000c3"))
        self.assertIn("xbox_DpcRoutineActive()", out)
        self.assertNotIn("XBOX_FS_BASE + 0x58", out)


if __name__ == "__main__":
    unittest.main()
