# SPDX-License-Identifier: MIT
"""A provisional call entry (one that overlaps decoded code) keeps its
candidate record only if some call to it is credible: the call instruction
lies inside a built function, and that function is not itself known only
through calls found in bytes that no function owns."""

import pytest

from tools.disasm.functions import FunctionDetector

BASE = 0x00080000
HOST = BASE                       # a prologue-found function, 0x200 bytes
PROVISIONAL = HOST + 0x84         # the call entry under test, inside HOST
RELAY = BASE + 0x1000             # a function found only as a call target
CALL_IN_HOST = HOST + 0x20
CALL_IN_RELAY = RELAY + 0x10
UNOWNED_CALL = BASE + 0x3000      # bytes outside every built function

PROLOGUE = (0.9, "prologue")
CALL_ENTRY = (0.8, "call_target")


class _Call:
    def __init__(self, addr, destination):
        self.address = addr
        self.call_target = destination


class _Func:
    def __init__(self, start, size):
        self.start = start
        self.end = start + size


class _Engine:
    def __init__(self, calls):
        self.instructions = {a: _Call(a, d) for a, d in calls}


def _detector(calls, functions, candidates, provisional=(PROVISIONAL,)):
    det = FunctionDetector.__new__(FunctionDetector)
    det._overlapping_call_targets = set(provisional)
    det._candidates = dict(candidates)
    det.functions = {f.start: f for f in functions}
    det.engine = _Engine(calls)
    return det


HOST_ONLY = {HOST: PROLOGUE, PROVISIONAL: CALL_ENTRY}
WITH_RELAY = {**HOST_ONLY, RELAY: CALL_ENTRY}
HOST_FUNC = [_Func(HOST, 0x200)]
HOST_AND_RELAY = HOST_FUNC + [_Func(RELAY, 0x100)]

CASES = {
    "only an unowned call": (
        [(UNOWNED_CALL, PROVISIONAL)], HOST_FUNC, HOST_ONLY, True),
    "a call from inside a function": (
        [(UNOWNED_CALL, PROVISIONAL), (CALL_IN_HOST, PROVISIONAL)],
        HOST_FUNC, HOST_ONLY, False),
    "a call from a function known only through unowned calls": (
        [(UNOWNED_CALL, RELAY), (CALL_IN_RELAY, PROVISIONAL)],
        HOST_AND_RELAY, WITH_RELAY, True),
    "a call from a function that is itself called credibly": (
        [(UNOWNED_CALL, RELAY), (CALL_IN_HOST, RELAY), (CALL_IN_RELAY, PROVISIONAL)],
        HOST_AND_RELAY, WITH_RELAY, False),
    "an entry also found as a prologue": (
        [(UNOWNED_CALL, PROVISIONAL)], HOST_FUNC,
        {HOST: PROLOGUE, PROVISIONAL: PROLOGUE}, False),
}


@pytest.mark.parametrize("calls, functions, candidates, removed",
                         list(CASES.values()), ids=list(CASES))
def test_credible_callers_decide(calls, functions, candidates, removed):
    det = _detector(calls, functions, candidates)
    assert det._drop_unvouched_overlaps() is removed
    want = dict(candidates)
    if removed:
        del want[PROVISIONAL]
    assert det._candidates == want


def test_removal_is_reported(capsys):
    det = _detector([(UNOWNED_CALL, PROVISIONAL)], HOST_FUNC, HOST_ONLY)
    assert det._drop_unvouched_overlaps() is True
    assert capsys.readouterr().out == (
        "  Provisional call entries removed (no credible caller): 0x00080084\n")


def test_no_provisional_entries_means_no_change(capsys):
    det = _detector([(UNOWNED_CALL, PROVISIONAL)], HOST_FUNC, HOST_ONLY,
                    provisional=())
    assert det._drop_unvouched_overlaps() is False
    assert det._candidates == HOST_ONLY
    assert capsys.readouterr().out == ""


def test_an_earlier_removal_makes_its_calls_count_later():
    # Both entries are provisional and settled in address order. RELAY goes
    # first (only an unowned call). Once its record is gone it no longer
    # counts as known only through unowned calls, so the call inside it then
    # vouches for the entry at RELAY + 0x200.
    later = RELAY + 0x200
    det = _detector([(UNOWNED_CALL, RELAY), (CALL_IN_RELAY, later)],
                    HOST_AND_RELAY, {HOST: PROLOGUE, RELAY: CALL_ENTRY, later: CALL_ENTRY},
                    provisional=(RELAY, later))
    assert det._drop_unvouched_overlaps() is True
    assert det._candidates == {HOST: PROLOGUE, later: CALL_ENTRY}


def test_the_same_graph_with_the_addresses_reversed_drops_both():
    # The call graph of the test above, but the entry called from inside
    # RELAY now lies below it and is settled first, while RELAY still rests
    # on its unowned call alone. The order dependence is kept on purpose:
    # it is the behaviour the shipped lifts were made with.
    earlier = RELAY - 0x200
    det = _detector([(UNOWNED_CALL, RELAY), (CALL_IN_RELAY, earlier)],
                    HOST_AND_RELAY, {HOST: PROLOGUE, RELAY: CALL_ENTRY, earlier: CALL_ENTRY},
                    provisional=(RELAY, earlier))
    assert det._drop_unvouched_overlaps() is True
    assert det._candidates == {HOST: PROLOGUE}


def test_pass_call_targets_records_only_unconvincing_splits():
    plain, prologue, fresh = BASE + 0x40, BASE + 0x60, BASE + 0x80

    class Section:
        executable = True

    class Image:
        def get_section_at_va(self, addr):
            return Section()

    class Engine:
        instructions = {plain: object(), prologue: object(), fresh: object()}

        def get_call_targets(self):
            return {plain, prologue, fresh}

        def instruction_covering(self, addr):
            return None if addr == fresh else object()

        def probes_as_prologue(self, addr):
            return addr == prologue

        def probes_as_constant_stub(self, addr):
            return False

        def probes_as_vcall_thunk(self, addr):
            return False

    det = FunctionDetector.__new__(FunctionDetector)
    det.engine = Engine()
    det.image = Image()
    det._candidates = {}
    det._overlapping_call_targets = set()
    det._add_candidate = lambda addr, conf, why: det._candidates.__setitem__(addr, (conf, why))
    det._pass_call_targets([])
    assert det._overlapping_call_targets == {plain}
    assert set(det._candidates) == {plain, prologue, fresh}
