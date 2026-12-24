# SPDX-License-Identifier: MIT
"""Guards of the called-start claim (FunctionDetector._claim_called_starts, DisasmEngine.claim_code).

- _final_decode terminates when its sorted address list holds an address no longer decoded (a claim deletes
  instructions while ownership checks still run).
- A claimed dispatch's table stops at a real function's start: an in-section dword there is that function's code.
- A claim that changes nothing is no round; rejected targets are not tried again; running out of rounds leaves the
  functions built from the final stream, with their count.
- A target inside another real function's body is not claimed (it would split that function).
- A body decoded out of data does not vouch for itself: its call to its own start is no real caller.
"""
import os
import signal
import struct
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.dirname(__file__))

import test_call_target_over_data_decode as fx  # noqa: E402
from tools.disasm.engine import DisasmEngine  # noqa: E402
from tools.disasm.functions import Function, FunctionDetector  # noqa: E402
from tools.disasm.labels import LabelManager  # noqa: E402
from tools.disasm.xrefs import XRefTracker  # noqa: E402


class _Timeout(Exception):
    pass


@pytest.fixture
def two_seconds():
    def boom(*_):
        raise _Timeout()
    old = signal.signal(signal.SIGALRM, boom)
    signal.alarm(2)
    yield
    signal.alarm(0)
    signal.signal(signal.SIGALRM, old)


def swept(code, data=None):
    img = fx.image(code + b"\xcc" * (fx.SIZE - len(code)), data or bytes(fx.SIZE))
    engine = DisasmEngine(img)
    engine.linear_sweep(img.sections[0])
    engine.resync_jump_tables()
    return img, engine


def detector(img, engine, functions):
    det = FunctionDetector(engine, img, XRefTracker(), LabelManager())
    for f in functions:
        det.functions[f.start] = f
    return det


def test_final_decode_skips_a_stale_address(two_seconds):
    img, engine = swept(b"\x90\x90\x90\xc3")              # nop; nop; nop; ret
    det = detector(img, engine, [])
    decoded = sorted(engine.instructions)
    del engine.instructions[fx.TEXT + 1]                  # deleted after the list was made
    got = det._final_decode(fx.TEXT, fx.TEXT + 4, decoded)
    assert got == {fx.TEXT, fx.TEXT + 2, fx.TEXT + 3}


def test_a_table_stops_at_a_real_functions_start():
    det, engine, at = fx.detect(f_after_table=True)
    f = at["f"]
    assert at["t"] in det.functions
    assert engine.jump_tables.get(at["jt_t"]) == at["jt_t"] + 24      # six entries, not F's first dword
    assert f in det.functions and f in engine.instructions
    assert engine.instructions[f].mnemonic == "push"


def test_a_claim_that_changes_nothing_is_no_round(monkeypatch):
    calls = []

    def nothing(self, entry, may_discard, **_kw):
        calls.append(entry)
        return set()                                      # the entry does not decode (a ret imm16 cut by the
                                                          # section end): nothing claimed, nothing changed

    monkeypatch.setattr(DisasmEngine, "claim_code", nothing)
    det, _engine, at = fx.detect()
    assert calls == [at["t"]]                             # tried once, then remembered as rejected
    assert at["t"] not in det.functions


def test_running_out_of_rounds_keeps_a_consistent_state(monkeypatch):
    monkeypatch.setattr(FunctionDetector, "_claim_called_starts", lambda self, sections: [0x12345])
    code, data, _at = fx.build()
    img = fx.image(code, data)
    engine = DisasmEngine(img)
    engine.linear_sweep(img.sections[0])
    engine.resync_jump_tables()
    det = FunctionDetector(engine, img, XRefTracker(), LabelManager())
    count = det.detect_all([img.sections[0]])
    assert det.functions and count == len(det.functions)


def test_a_target_inside_another_real_functions_body_is_not_claimed():
    # R calls a label inside F (F's own `ja` target); an obsolete decode starting inside F's mov covers that label.
    r_at, f_at = fx.TEXT, fx.TEXT + 0x20
    # F: cmp eax, 1 ; ja +6 ; mov eax, 0x05000001 ; ret ; xor eax, eax ; ret
    fn = b"\x83\xf8\x01" + b"\x77\x06" + b"\xb8\x01\x00\x00\x05\xc3" + b"\x33\xc0\xc3"
    target = f_at + 11
    r = b"\x55\x8b\xec" + b"\xe8" + fx.rel32(r_at + 3, target) + b"\x5d\xc3"
    img, engine = swept(r + b"\xcc" * (0x20 - len(r)) + fn)
    cs = next(engine._cs.disasm(img.read_bytes_at_va(f_at + 9, 5), f_at + 9))   # add eax, imm32: over the label
    engine.instructions[f_at + 9] = engine._classify_instruction(cs)
    engine._sorted_addrs = None
    assert engine.instruction_covering(target) is not None
    det = detector(img, engine, [Function(r_at, r_at + len(r), "r", detection_method="prologue"),
                                 Function(f_at, f_at + len(fn), "f", detection_method="prologue")])
    assert det._claim_called_starts([img.sections[0]]) == []
    assert f_at + 9 in engine.instructions                # nothing discarded


def test_a_body_decoded_out_of_data_does_not_vouch_for_itself():
    # G calls its own start and T; nothing else calls G. T sits behind a byte that, decoded, covers it.
    g_at = fx.TEXT
    t_at = fx.TEXT + 0x20
    g = b"\xe8" + fx.rel32(g_at, g_at) + b"\xe8" + fx.rel32(g_at + 5, t_at) + b"\xc3"
    pad = b"\x90" * (0x20 - len(g) - 1) + b"\x05"          # 05: add eax, imm32 over T's first bytes
    t = b"\x33\xc0\xc3" + b"\x90\x90"
    img, engine = swept(g + pad + t)
    assert engine.instruction_covering(t_at) is not None
    det = detector(img, engine, [Function(g_at, g_at + len(g), "g", detection_method="call_target")])
    assert det._claim_called_starts([img.sections[0]]) == []


def _detect_recording_claims(img, engine, monkeypatch, seeds=()):
    """detect_all on a swept image; returns (detector, every target claim_code was asked for)."""
    asked = []
    real = DisasmEngine.claim_code

    def spy(self, entry, may_discard, **kw):
        asked.append(entry)
        return real(self, entry, may_discard, **kw)

    monkeypatch.setattr(DisasmEngine, "claim_code", spy)
    det = FunctionDetector(engine, img, XRefTracker(), LabelManager())
    for addr, method in seeds:
        det._add_candidate(addr, 0.95, method)
    det.detect_all([img.sections[0]])
    return det, asked


def test_a_call_to_a_label_is_judged_on_the_untruncated_body(monkeypatch):
    # As above, but through detect_all: the call-target pass makes the label a candidate, which truncates F at it
    # before the claim pass looks. Ownership must be judged on F's body as it is without that cut.
    r_at, f_at = fx.TEXT, fx.TEXT + 0x20
    # F: push ebp; mov ebp, esp; cmp eax, 1; ja L; mov eax, 0x05000001; pop ebp; ret; L: xor eax, eax; pop ebp; ret
    fn = b"\x55\x8b\xec" + b"\x83\xf8\x01" + b"\x77\x07" + b"\xb8\x01\x00\x00\x05\x5d\xc3" + b"\x33\xc0\x5d\xc3"
    label = f_at + 15
    r = b"\x55\x8b\xec" + b"\xe8" + fx.rel32(r_at + 3, label) + b"\x5d\xc3"
    img, engine = swept(r + b"\xcc" * (0x20 - len(r)) + fn)
    assert label in engine.instructions                    # the ja's target: a real label
    cs = next(engine._cs.disasm(img.read_bytes_at_va(f_at + 12, 5), f_at + 12))   # obsolete decode over it
    engine.instructions[f_at + 12] = engine._classify_instruction(cs)
    engine._sorted_addrs = None
    assert engine.instruction_covering(label) is not None
    _det, asked = _detect_recording_claims(img, engine, monkeypatch)
    assert label not in asked


def test_a_table_stops_at_a_function_reached_only_through_data(monkeypatch):
    # F after T's table is reached only through a pointer in .data: the data-pointer pass records it as an alias
    # (tail_jump_alias), and it is still a real start the claimed table must not run over.
    code, data, at = fx.build(f_after_table=True, f_by_pointer=True)
    img = fx.image(code, data)
    engine = DisasmEngine(img)
    engine.linear_sweep(img.sections[0])
    engine.resync_jump_tables()
    f = at["f"]
    engine.decode_at(f)                                   # as when the sweep comes back in phase at F
    seen = []
    real = FunctionDetector._claim_called_starts

    def spy(self, sections):
        seen.append(getattr(self.functions.get(f), "detection_method", None))
        return real(self, sections)

    monkeypatch.setattr(FunctionDetector, "_claim_called_starts", spy)
    det = FunctionDetector(engine, img, XRefTracker(), LabelManager())
    det.detect_all([img.sections[0]])
    assert seen[0] == "tail_jump_alias"
    assert at["t"] in det.functions
    assert engine.jump_tables.get(at["jt_t"]) == at["jt_t"] + 24
    assert f in det.functions and f in engine.instructions
    assert engine.instructions[f].mnemonic == "push"


def test_evidence_is_rechecked_before_each_claim(monkeypatch):
    # R calls X and Y, both behind a byte whose decode covers them. Claiming X erases R's call to Y (as a claimed
    # table over that call would): Y has no evidence left in this round and is not claimed on the stale snapshot.
    r_at, x_at, y_at = fx.TEXT, fx.TEXT + 0x20, fx.TEXT + 0x30
    r = b"\x55\x8b\xec" + b"\xe8" + fx.rel32(r_at + 3, x_at) + b"\xe8" + fx.rel32(r_at + 8, y_at) + b"\x5d\xc3"
    body = b"\x05" + b"\x33\xc0\xc3" + b"\xcc" * 12              # 05: add eax, imm32 over the body's first bytes
    code = r + b"\xcc" * (0x1F - len(r)) + body + b"\xcc" * (0x2F - 0x1F - len(body)) + body
    img, engine = swept(code)
    call_y = r_at + 8
    assert engine.instructions[call_y].call_target == y_at
    assert engine.instruction_covering(x_at) is not None and engine.instruction_covering(y_at) is not None
    asked = []

    def fake(self, entry, may_discard, owned_start=None, on_change=None):
        asked.append(entry)
        if entry == x_at:
            del self.instructions[call_y]
            self._sorted_addrs = None
            on_change(call_y, False)
        return {entry}

    monkeypatch.setattr(DisasmEngine, "claim_code", fake)
    det = detector(img, engine, [Function(r_at, r_at + len(r), "r", detection_method="prologue")])
    assert det._claim_called_starts([img.sections[0]]) == [x_at]
    assert asked == [x_at]


def test_a_claim_with_no_edit_is_no_claim():
    # Clean stream: the entry is decoded already, nothing conflicts, no new table. Nothing changed: None.
    img, engine = swept(b"\x33\xc0\xc3")
    before = dict(engine.instructions)
    assert engine.claim_code(fx.TEXT, lambda insn: True) is None
    assert engine.instructions == before


def test_the_prune_pass_does_not_let_a_data_body_vouch_for_itself():
    # Pre-existing (before the claim pass): G, a call target whose only caller is its own call to itself, is a
    # body decoded out of data; its call to T (which splits a decoded instruction) is no real caller of T.
    g_at = fx.TEXT
    t_at = fx.TEXT + 0x20
    g = b"\xe8" + fx.rel32(g_at, g_at) + b"\xe8" + fx.rel32(g_at + 5, t_at) + b"\xc3"
    pad = b"\x90" * (0x20 - len(g) - 1) + b"\x05"
    t = b"\x33\xc0\xc3" + b"\x90\x90"
    img, engine = swept(g + pad + t)
    det = detector(img, engine, [Function(g_at, g_at + len(g), "g", detection_method="call_target"),
                                 Function(t_at, t_at + 3, "t", detection_method="call_target")])
    det._candidates = {g_at: (0.9, "call_target"), t_at: (0.9, "call_target")}
    det._overlapping_call_targets = {t_at}
    assert det._drop_unvouched_overlaps()
    assert t_at not in det._candidates


@pytest.mark.xfail(strict=True, reason="known limit, pre-existing: resync_jump_tables measures the sweep's tables "
                   "before any function is known, so a table there still runs over a real start after it")
def test_a_table_the_sweep_measured_stops_at_a_real_functions_start():
    t_at = fx.TEXT
    jt = t_at + 16
    # T: cmp eax, 2; ja +12; jmp [eax*4 + JT]; arms; JT (3 entries); F straight after, its first dword in .text
    t = (b"\x83\xf8\x02" + b"\x77\x0a" + b"\xff\x24\x85" + struct.pack("<I", jt)
         + b"\x33\xc0\xc3" + b"\xc3")
    assert len(t) == 16
    t += struct.pack("<III", t_at + 12, t_at + 12, t_at + 15)
    f_at = t_at + len(t)
    fn = b"\x50\x10\x01\x00\xc0\x58\xc3"                    # push eax; adc [ecx], al; add al, al; pop eax; ret
    assert struct.unpack("<I", fn[:4])[0] in range(fx.TEXT, fx.TEXT + fx.SIZE)
    r_at = f_at + len(fn) + 1
    r = b"\x55\x8b\xec" + b"\xe8" + fx.rel32(r_at + 3, f_at) + b"\xe8" + fx.rel32(r_at + 8, t_at) + b"\x5d\xc3"
    img, engine = swept(t + fn + b"\xcc" + r)
    det = FunctionDetector(engine, img, XRefTracker(), LabelManager())
    det.detect_all([img.sections[0]])
    assert engine.jump_tables.get(jt) == jt + 12
    assert f_at in det.functions and engine.instructions.get(f_at) is not None
