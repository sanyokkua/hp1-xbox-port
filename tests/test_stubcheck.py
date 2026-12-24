# SPDX-License-Identifier: MIT
"""Tests of tools/stubcheck.py's reference scan: a stub is "unref" only when no lifted body jumps to it (`sub_X();`)
and none calls it -- the lifter emits a direct call as RECOMP_ABI_CALL(0x<target>u, sub_X).
Run: python3 -IB -m unittest discover -s tests -p 'test_stubcheck.py'   (needs capstone)
"""
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import stubcheck  # noqa: E402

GEN = """\
void sub_0001B3C0(void)
{
    PUSH32(esp, 0x0001B466u); RECOMP_ABI_CALL(0x0001B2F0u, sub_0001B2F0); /* call 0x0001B2F0 */
    sub_0001B360(); return; /* jmp 0x0001B360 */
}

void sub_0001C270_gen(void)
{
    PUSH32(esp, 0x0001C367u); RECOMP_ABI_CALL(0x0001B2F0u, sub_0001B2F0); /* call 0x0001B2F0 */
    PUSH32(esp, 0x0001C36Cu); RECOMP_ABI_CALL(0x00099F00u, cseries__sub_00099F00); /* call 0x00099F00 */
    PUSH32(esp, 0x0001C371u); RECOMP_ABI_CALL(0x000A1000u, xapi_Fn); /* call 0x000A1000 */
}
"""


class LiftedRefs(unittest.TestCase):
    def test_calls_and_jumps_are_references(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "recomp_0001.c")
            with open(path, "w") as f:
                f.write(GEN)
            refs = stubcheck.lifted_refs([path])
        self.assertEqual(refs.get("sub_0001B2F0"), {"sub_0001B3C0", "sub_0001C270"})
        self.assertEqual(refs.get("sub_0001B360"), {"sub_0001B3C0"})
        self.assertNotIn("sub_0001C270", refs)       # a definition is not a reference

    def test_a_call_names_its_target_by_address_whatever_the_identifier(self):
        # the lifter names a call target by its function or label name (a naming pass may rename it): the address
        # in RECOMP_ABI_CALL is what the stub list holds
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "recomp_0001.c")
            with open(path, "w") as f:
                f.write(GEN)
            refs = stubcheck.lifted_refs([path])
        self.assertEqual(refs.get("sub_00099F00"), {"sub_0001C270"})
        self.assertEqual(refs.get("sub_000A1000"), {"sub_0001C270"})


if __name__ == "__main__":
    unittest.main()
