# SPDX-License-Identifier: MIT
"""A function packed right after a byte table, reached by rel32 calls from real code.

The linear sweep decodes the byte table as instructions, and the last one runs into the function's first bytes.
The call target then "splits" that decode, and _drop_unvouched_overlaps runs before every function is known: when
the callers' functions are found only later (a function reached through a data table, materialised as an alias),
the calls looked like calls from data and the function was dropped. Its callers then called a stub.

The calls are the evidence. A rel32 call on the final decode of a function that is not itself decoded out of data
makes the target a function start, and the sweep's instruction covering it is discarded when no detected function
holds it on its own final decode (bytes not proven to be code). The function's switch arms the same bad decode
covered are decoded too, so the body reaches them.

Harry Potter GoF (Xbox) has this at 0x1B2F0 (callers in 0x1B3C0 and 0x1C270, the second reached through a vtable);
the integration test at the end runs on that XBE when it is available.
"""
import os
import struct
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

from tools.disasm.engine import DisasmEngine  # noqa: E402
from tools.disasm.functions import FunctionDetector  # noqa: E402
from tools.disasm.labels import LabelManager  # noqa: E402
from tools.disasm.loader import BinaryImage, SectionInfo  # noqa: E402
from tools.disasm.xrefs import XRefTracker  # noqa: E402

BASE = 0x10000
TEXT = BASE + 0x1000
DATA = BASE + 0x2000
SIZE = 0x200


def rel32(at, target):
    """e8/e9 at `at`: the displacement to `target`."""
    return struct.pack("<i", target - (at + 5))


def build(with_data_pointer=True, f_after_table=False, f_by_pointer=False):
    """Return (text bytes, addresses). Layout:

    ENTRY  ret ; int3 padding
    S      a switch through a jump table and a byte index table; the index table's last byte (01) and the first five
           bytes of T decode as one `add dword ptr [ebx + disp32], eax`
    T      a switch of its own (its table right after its arms), packed straight after S's index table
    A      push esi ; call T ; pop esi ; ret                (called by B only)
    B      mov eax, [esp+4] ; call A ; call T ; ret         (packed after A's ret; reached only through DATA)
    """
    code = bytearray(b"\xc3" + b"\xcc" * 15)                     # ENTRY
    s = TEXT + len(code)
    jt_s = s + 40
    idx_s = jt_s + 12
    code += b"\x83\xc0\xfd"                                      # add eax, -3
    code += b"\x83\xf8\x02"                                      # cmp eax, 2
    code += b"\x77\x1a"                                          # ja default (s+34)
    code += b"\x0f\xb6\x80" + struct.pack("<I", idx_s)           # movzx eax, byte ptr [eax + IDX]
    code += b"\xff\x24\x85" + struct.pack("<I", jt_s)            # jmp dword ptr [eax*4 + JT]
    code += b"\xb8\x20\x00\x00\x00\xc3"                          # s+22 arm0
    code += b"\xb8\x10\x00\x00\x00\xc3"                          # s+28 arm1
    code += b"\x33\xc0\xc3"                                      # s+34 default
    code += b"\x8d\x49\x00"                                      # s+37 lea ecx, [ecx] (aligns the table)
    code += struct.pack("<III", s + 22, s + 28, s + 34)          # s+40 JT
    code += b"\x00\x01\x01"                                      # s+52 IDX
    t = TEXT + len(code)                                         # s+55
    jt_t = t + 32
    code += b"\x83\xc0\xfe"                                      # add eax, -2
    code += b"\x83\xf8\x05"                                      # cmp eax, 5   (the sweep: 05 = add eax, imm32)
    code += b"\x77\x13"                                          # ja default (t+27)
    code += b"\xff\x24\x85" + struct.pack("<I", jt_t)            # t+8  jmp dword ptr [eax*4 + JT_T]
    code += b"\xb8\x05\x00\x00\x00\xc3"                          # t+15 arm0
    code += b"\xb8\x00\x06\x00\x00\xc3"                          # t+21 arm1
    code += b"\x33\xc0\xc3"                                      # t+27 default
    code += b"\x8b\xff"                                          # t+30 mov edi, edi (aligns the table)
    code += struct.pack("<6I", *([t + 15, t + 21] * 3))          # t+32 JT_T
    f = None
    if f_after_table:
        # F, a real function packed straight after T's table, whose first dword reads as an address in .text
        f = TEXT + len(code)
        code += b"\x50\x10\x01\x00\xc0\x58\xc3"                  # push eax; adc [ecx], al; add al, al; pop eax; ret
    code += b"\xcc" * 2
    a = TEXT + len(code)
    code += b"\x56" + b"\xe8" + rel32(a + 1, t)                  # A: push esi; call T
    if f is not None and not f_by_pointer:
        code += b"\xe8" + rel32(a + 6, f)                         # call F
    code += b"\x5e\xc3"
    b = TEXT + len(code)
    code += b"\x8b\x44\x24\x04"                                  # B: mov eax, [esp+4]
    code += b"\xe8" + rel32(b + 4, a)                            # call A
    code += b"\xe8" + rel32(b + 9, t)                            # call T
    code += b"\xc3"
    code += b"\xcc" * (SIZE - len(code))
    data = struct.pack("<II", b if with_data_pointer else 0, f if f_by_pointer else 0) + bytes(SIZE - 8)
    return bytes(code), data, dict(s=s, t=t, a=a, b=b, f=f, arms=(t + 15, t + 21, t + 27), jt_t=jt_t)


def image(code, data):
    raw = bytes(0x1000) + code + data
    sections = [
        SectionInfo(".text", TEXT, SIZE, 0x1000, SIZE, False, True, "rx"),
        SectionInfo(".data", DATA, SIZE, 0x1000 + SIZE, SIZE, True, False, "rw"),
    ]
    return BinaryImage("synthetic", raw, BASE, 0x2000 + SIZE, TEXT, 0, sections)


def detect(with_data_pointer=True, seed=False, f_after_table=False, f_by_pointer=False):
    code, data, at = build(with_data_pointer, f_after_table, f_by_pointer)
    img = image(code, data)
    engine = DisasmEngine(img)
    text = img.sections[0]
    engine.linear_sweep(text)
    engine.resync_jump_tables()
    det = FunctionDetector(engine, img, XRefTracker(), LabelManager())
    if seed:                                              # as disasm.py applies an observed seed
        engine.decode_at(at["t"])
        det._add_candidate(at["t"], 0.95, "seed_vtable_thunk")
    det.detect_all([text])
    return det, engine, at


def test_the_fixture_reproduces_the_bad_decode():
    code, data, at = build()
    img = image(code, data)
    engine = DisasmEngine(img)
    engine.linear_sweep(img.sections[0])
    engine.resync_jump_tables()
    covering = engine.instruction_covering(at["t"])
    assert covering is not None and covering.address == at["t"] - 1, covering


def test_a_function_reached_by_calls_from_real_code_is_kept():
    det, engine, at = detect()
    t = at["t"]
    assert at["b"] in det.functions                       # the late caller (a data-table alias)
    assert at["a"] in det.functions
    assert t in det.functions, sorted(hex(x) for x in det.functions)
    # The sweep's instruction over the index table and T's first bytes is gone; T's own decode stays.
    assert engine.instruction_covering(t) is None
    assert t in engine.instructions and engine.instructions[t].mnemonic == "add"
    # T's body reaches its arms (its table was measured), and no arm became a function of its own.
    f = det.functions[t]
    assert f.end >= at["arms"][-1] + 3, hex(f.end)
    for arm in at["arms"]:
        assert arm not in det.functions, hex(arm)
    assert at["jt_t"] in engine.jump_tables
    # S, the neighbour whose table was decoded as code, is unchanged.
    assert det.functions[at["s"]].end == at["s"] + 37


def test_a_seeded_start_gets_its_arms_too():
    # GoF's port seeds 0x1B2F0. The seed kept the start, but its arms stayed under the bad decode and the jump to
    # its default arm made an alias running over its table (bytes decoded as code): the body ended at its dispatch.
    det, engine, at = detect(seed=True)
    t = at["t"]
    assert t in det.functions
    assert det.functions[t].end >= at["arms"][-1] + 3, hex(det.functions[t].end)
    for arm in at["arms"]:
        assert arm not in det.functions, hex(arm)
    assert at["jt_t"] in engine.jump_tables


def test_a_target_called_only_from_data_is_still_dropped():
    # Without the data pointer B is never a function: A's only caller is outside every function, so A is a body
    # decoded out of data, and T's callers are all data. T stays dropped and the sweep's decode stays.
    det, engine, at = detect(with_data_pointer=False)
    assert at["b"] not in det.functions
    assert at["t"] not in det.functions
    assert engine.instruction_covering(at["t"]) is not None


GOF_XBE = os.environ.get("GOF_XBE", "")


@pytest.mark.skipif(not os.path.isfile(GOF_XBE), reason="set GOF_XBE to the GoF (Xbox, USA) default.xbe")
@pytest.mark.parametrize("seed", [False, True])          # the port seeds it (observed)
def test_gof_0x1b2f0(tmp_path, seed):
    import subprocess
    from tools.disasm.loader import load_image
    analysis = tmp_path / "analysis.json"
    subprocess.run([sys.executable, "-m", "tools.xbe_parser", GOF_XBE, "--json", str(analysis), "--quiet"],
                   cwd=os.path.join(os.path.dirname(__file__), "..", ".."), check=True)
    img = load_image(GOF_XBE, str(analysis))
    sections = list(img.get_code_sections())
    engine = DisasmEngine(img)
    for sec in sections:
        engine.linear_sweep(sec)
    engine.resync_jump_tables()
    det = FunctionDetector(engine, img, XRefTracker(), LabelManager())
    if seed:
        engine.decode_at(0x1B2F0)
        det._add_candidate(0x1B2F0, 0.95, "seed_vtable_thunk")
    det.detect_all(sections)
    f = det.functions.get(0x1B2F0)
    assert f is not None
    assert f.end >= 0x1B327, hex(f.end)                   # its six arms, through the default at 0x1B324
    for arm in (0x1B306, 0x1B30C, 0x1B312, 0x1B318, 0x1B31E, 0x1B324):
        assert arm not in det.functions, hex(arm)
    assert engine.instruction_covering(0x1B2F0) is None
    assert 0x1B328 in engine.jump_tables
