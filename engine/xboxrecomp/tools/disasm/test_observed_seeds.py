# SPDX-License-Identifier: MIT
"""Seeds a run actually reached survive the mid-instruction guard; so does a seed an earlier pass already decoded.

The guard rejects a seed that lands inside an instruction the linear sweep decoded, unless the seed decodes as a
prologue. It was written for RTTI vtable slots, which are inferences (HL2 had two bad ones in 12,288). A seed from
tools.seed_from_log is where the CPU went, so it is kept without a prologue (Halo's XPP init at 0x001CF6AC opens
`cmp [flag], 0` right after a pointer table the sweep walked as code). And decode_at answers 0 when an earlier pass
(the call-target realign) already decoded that exact address: still a good seed (HP4 GoF 0x1B2F0, a function right
after its neighbour's switch byte table). From the HP4 GoF port (31112d9 and the observed-seed change before it).
"""
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.disasm.__main__ import _load_observed_seeds, _load_seed_functions  # noqa: E402
from tools.disasm.disasm import Disassembler  # noqa: E402
from tools.seed_from_log.__main__ import _seed_entry  # noqa: E402


class _Engine:
    def __init__(self, prologues=(), covered=(), decoded=(), decodes_new=()):
        self._prologues, self._covered = set(prologues), set(covered)
        self.instructions = {a: object() for a in decoded}
        self._decodes_new = set(decodes_new)
        self.asked = []

    def probes_as_prologue(self, addr):
        return addr in self._prologues

    def instruction_covering(self, addr):
        return object() if addr in self._covered else None

    def decode_at(self, addr):
        self.asked.append(addr)
        if addr in self._decodes_new and addr not in self.instructions:
            self.instructions[addr] = object()
            return 3
        return 0


class _Detector:
    def __init__(self):
        self.candidates = []

    def _add_candidate(self, addr, confidence, method):
        self.candidates.append(addr)


def _disasm(observed=(), forced=(), **engine):
    d = Disassembler.__new__(Disassembler)
    d.forced_seeds, d.observed_seeds = set(forced), set(observed)
    d.seed_functions = []
    d.engine = _Engine(**engine)
    d.func_detector = _Detector()
    return d


class ObservedSeedTest(unittest.TestCase):
    def test_unobserved_non_prologue_seed_is_still_refused(self):
        # The HL2 RTTI case: six bytes into a mov, decodes as nothing.
        d = _disasm(covered={0x00202C2E}, decodes_new={0x00202C2E})
        self.assertEqual(d._place_seed(0x00202C2E), "refused")
        self.assertEqual(d.func_detector.candidates, [])

    def test_prologue_seed_inside_an_instruction_is_decoded_there(self):
        d = _disasm(prologues={0x00069538}, covered={0x00069538}, decodes_new={0x00069538})
        self.assertEqual(d._place_seed(0x00069538), "decoded")
        self.assertEqual(d.func_detector.candidates, [0x00069538])

    def test_observed_seed_inside_an_instruction_is_decoded_there(self):
        d = _disasm(observed={0x001CF6AC}, covered={0x001CF6AC}, decodes_new={0x001CF6AC})
        self.assertEqual(d._place_seed(0x001CF6AC), "decoded")
        self.assertEqual(d.func_detector.candidates, [0x001CF6AC])

    def test_forced_seed_inside_an_instruction_is_decoded_there(self):
        d = _disasm(forced={0x30000}, covered={0x30000, 0x30001}, decodes_new={0x30000, 0x30001})
        self.assertEqual(d._place_seed(0x30000), "decoded")
        self.assertEqual(d._place_seed(0x30001), "refused")
        self.assertEqual(d.func_detector.candidates, [0x30000])

    def test_trusted_seed_an_earlier_pass_decoded_is_kept(self):
        # Covered by the sweep's instruction, but an earlier realign already laid a chain from this exact address.
        d = _disasm(observed={0x0001B2F0}, covered={0x0001B2F0}, decoded={0x0001B2F0})
        self.assertEqual(d._place_seed(0x0001B2F0), "decoded")
        self.assertEqual(d.func_detector.candidates, [0x0001B2F0])
        self.assertEqual(d.engine.asked, [0x0001B2F0])    # that chain can have stopped at its instruction limit

    def test_plain_seeds(self):
        d = _disasm(decoded={0x10000}, decodes_new={0x20000})
        self.assertEqual(d._place_seed(0x10000), "listed")
        self.assertEqual(d._place_seed(0x20000), "decoded")
        self.assertEqual(d.func_detector.candidates, [0x10000, 0x20000])

    def test_loader_marks_observed_seeds(self):
        seeds = [
            {"start": "0x001CF6AC", "observed": True, "note": "x"},
            # Written by seed_from_log before the field existed.
            {"start": "0x00015C5A", "note": "PsCreateSystemThreadEx "
             "StartContext1 observed at runtime; decodes as a function body."},
            {"start": "0x00202C2E", "note": "RTTI vtable slot"},
            0x00010000,
        ]
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "seeds.json")
            with open(path, "w") as f:
                json.dump(seeds, f)
            observed = _load_observed_seeds(path)
            addrs = _load_seed_functions(path)
        self.assertEqual(sorted(addrs), [0x00010000, 0x00015C5A, 0x001CF6AC, 0x00202C2E])
        self.assertEqual(observed, {0x001CF6AC, 0x00015C5A})

    def test_vouched_seeds_are_part_of_the_cache_key(self):
        plain, seen, forced = _disasm(), _disasm(observed={0x001CF6AC}), _disasm(forced={0x001CF6AC})
        plain.seed_functions = seen.seed_functions = forced.seed_functions = [0x001CF6AC]
        self.assertNotEqual(plain._seed_key(), seen._seed_key())
        self.assertNotEqual(plain._seed_key(), forced._seed_key())

    def test_seed_from_log_writes_observed(self):
        self.assertEqual(_seed_entry("0x00012345", "Indirect-call target observed at runtime"),
                         {"start": "0x00012345", "observed": True,
                          "note": "Indirect-call target observed at runtime; decodes as a function body."})


if __name__ == "__main__":
    unittest.main()
