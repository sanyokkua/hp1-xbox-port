#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""tools/ptrscan.py <game id>: missed functions reached only through a pointer table in data (driver tables, vtables,
callback lists). Lists every 4-byte-aligned value in the XBE that points into code at a clean start (right after a
`ret`, a `push ebp; mov ebp, esp` after padding, a switch's jump table, a tail jmp (tools/startrule.py), or, outside
every lifted function, any instruction right after int3 padding: a frameless handler such as HP1's 0x72340, `push ebx` after int3s, that has no lifted code at all) that is no
function start in the lift. Such a function either has
no lifted code at all or is merged into the function before it, and a call through the table ends in an [ICALL]
miss. Each hit says why it can be a start; C++ exception handlers are
listed apart, with their count. Review each hit (tools/seedcheck.py `<va>@<ref>`), then seed it in games/<id>/seed_functions.json. SEH `__except` blocks also
start after a ret and use the frame without a prologue; they are not functions and stay out.

Switch case tables next to their function are left out (the function ranges come from the last lift's
functions.json, which must be this game's). Env: GAME_XBE (default game/<id>/default.xbe), RECOMP_GEN_DIR (default engine/gen/<id>; reads recomp_funcs.h).
Some hits are plain numbers in library data that happen to look like code addresses: a review aid, not a gate.
Exit 1 when there are hits. Needs .venv (capstone)."""
import bisect
import json
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
from sigmatch import load, read  # noqa: E402
from capstone import Cs, CS_ARCH_X86, CS_MODE_32  # noqa: E402
import startrule  # noqa: E402
from startrule import CODE  # noqa: E402

MD = Cs(CS_ARCH_X86, CS_MODE_32)


def after_ret(secs, va):
    p = read(secs, va - 3, 3) or b""
    return p[2:] == b"\xc3" or (len(p) == 3 and p[0] == 0xC2 and p[2] == 0)


def frame_after_padding(secs, va):
    return read(secs, va, 3) == b"\x55\x8b\xec" and (read(secs, va - 1, 1) or b"") in (b"\x00", b"\xcc", b"\x90")


def after_int3_padding(secs, va):
    """Code right after int3 padding: the compiler's gap between two functions, whatever the first instruction. One
    0xCC byte counts only at a 16-byte boundary (where the compiler pads to); else it is often an operand byte."""
    if (read(secs, va, 1) or b"\xcc") == b"\xcc":
        return False
    return read(secs, va - 2, 2) == b"\xcc\xcc" or (va % 16 == 0 and read(secs, va - 1, 1) == b"\xcc")


def inside(ranges, starts, va):
    k = bisect.bisect_right(starts, va) - 1
    return k >= 0 and va < ranges[k][1]


def uses_frame_without_prologue(secs, va):
    """An SEH block: its first instructions read [ebp-x] although nothing set ebp up."""
    for ins, _ in zip(MD.disasm(read(secs, va, 32) or b"", va), range(3)):
        if "ebp -" in ins.op_str:
            return True
    return False


def decodes(secs, va):
    n = 0
    for ins in MD.disasm(read(secs, va, 96) or b"", va):
        n += 1
        if ins.mnemonic in ("ret", "jmp") or n >= 8:
            return True
    return False


def start_reason(secs, code, lifted, ranges, starts, v):
    if (read(secs, v, 1) or b"\xcc") == b"\xcc":
        return None
    if after_ret(secs, v):
        why = "ret"
    elif frame_after_padding(secs, v):
        why = "push ebp after padding"
    elif after_int3_padding(secs, v) and not inside(ranges, starts, v):
        why = "int3 padding"
    else:
        why = startrule.table_or_jmp(secs, code, lifted, v)
    if why and decodes(secs, v) and not uses_frame_without_prologue(secs, v):
        return why
    return None


def scan(secs, known, ranges=()):
    """{va: (why it can be a start, [places that point to it])}. ranges: the lifted functions' (start, end). In a code section only the bytes outside every function count, and
    a table there that points back into the function just before it is that function's switch case table."""
    code = startrule.code_spans(secs)
    starts = [r[0] for r in ranges]
    lifted = startrule.Lifted(ranges, known)
    hits, why = {}, {}
    for nm, va, vs, b in secs:
        for i in range((-va) % 4, len(b) - 3, 4):
            at = va + i
            v = struct.unpack_from("<I", b, i)[0]
            if nm in CODE and starts:
                # a switch's case table: in code, at or after the start of the function the case belongs to, and
                # before the next function starts
                k = bisect.bisect_right(starts, at) - 1
                if k >= 0 and (at < ranges[k][1] or (v < at and bisect.bisect_right(starts, v) - 1 == k)):
                    continue
            if v in known or not startrule.incode(code, v):
                continue
            if v not in why:
                why[v] = start_reason(secs, code, lifted, ranges, starts, v)
            if why[v]:
                hits.setdefault(v, (why[v], []))[1].append("%s:%08x" % (nm, va + i))
    return hits


def main(argv):
    if len(argv) != 2:
        sys.exit(__doc__)
    gid = argv[1]
    root = os.path.join(os.path.dirname(__file__), "..")
    xbe = os.environ.get("GAME_XBE", os.path.join(root, "game", gid, "default.xbe"))
    gen = os.environ.get("RECOMP_GEN_DIR", os.path.join(root, "engine", "gen", gid))
    secs = load(xbe)
    known = {int(m, 16) for m in re.findall(r"sub_([0-9A-F]{8})", open(os.path.join(gen, "recomp_funcs.h")).read())}
    tk = os.environ.get("XBOXRECOMP_DIR", os.path.join(root, "engine", "xboxrecomp"))
    fjson = os.path.join(tk, "tools", "disasm", "output", "functions.json")
    ranges = []
    if open(os.path.join(tk, "tools", "disasm", "output", ".game")).read().strip() == gid:
        ranges = sorted((int(f["start"], 16), int(f["end"], 16)) for f in json.load(open(fjson)))
    else:
        print("ptrscan: the toolkit output is not %s's: case tables are not told apart (relift first)" % gid)
    hits = scan(secs, known, ranges)
    eh = startrule.eh_entries(secs)
    handlers = {}
    for v, (why, refs) in sorted(hits.items()):
        line = "%08x  after %s; pointed to from %d place(s): %s" % (v, why, len(refs), " ".join(refs[:6]))
        if v in eh:
            handlers[v] = "%s [%s]" % (line, eh[v])
        else:
            print(line)
    startrule.print_eh(handlers)
    n = len(hits) - len(handlers)
    print("ptrscan: %d start(s) reached only through data" % n)
    return 1 if n else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
