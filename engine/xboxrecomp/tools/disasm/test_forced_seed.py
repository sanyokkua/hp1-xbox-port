# SPDX-License-Identifier: MIT
"""A seed marked "force" is loaded apart from the plain seed list.

A function right after a data table: the sweep reads the table as instructions
and one of them runs across the function's start, so the mid-instruction guard
(meant for bad seeds) drops the seed. "force": true says the start was reviewed;
test_observed_seeds.py checks that such a seed is placed.
"""
import json
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.disasm.__main__ import _load_forced_seeds, _load_seed_functions  # noqa: E402


def test_forced_seeds_are_listed_and_still_seeds(tmp_path):
    p = tmp_path / "seeds.json"
    p.write_text(json.dumps([{"start": "0x00023581", "force": True},
                             {"start": "0x00011000"},
                             {"start": "0x00022000", "force": False}]))
    assert _load_forced_seeds(str(p)) == {0x23581}
    assert sorted(_load_seed_functions(str(p))) == [0x11000, 0x22000, 0x23581]
