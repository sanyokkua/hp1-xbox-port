# SPDX-License-Identifier: MIT
"""What tools/immscan.py and tools/ptrscan.py share: the lifted functions, the two ways a referenced address can
start a function that padding and `ret` do not show (after a jump table, after an unconditional jmp), and the C++
exception handlers, recognised by their structure.
Limits: right after a byte table, a callback whose first byte is smaller than the number of table entries is taken
for more of the table; an exception stub is told by its FuncInfo magic alone."""
import bisect
import re
import struct

from capstone import Cs, CS_ARCH_X86, CS_MODE_32

from sigmatch import read

CODE = ('.text', 'D3D', 'D3DX', 'XGRPH', 'DSOUND', 'XPP', 'WMADEC', 'XACTENG', 'XNET', 'XONLINE', 'XMV')
MD = Cs(CS_ARCH_X86, CS_MODE_32)
TABLE_ENTRIES = 2           # fewer code addresses in a row are not called a jump table
TABLE_REACH = 0x10000       # a switch's cases lie this close before its table
BYTE_TABLE = 512            # the longest switch index table walked back over
FUNCINFO_MAGIC = (0x19930520, 0x19930521, 0x19930522)   # MSVC's C++ FuncInfo


def code_spans(secs):
    return [(s[1], s[1] + len(s[3])) for s in secs if s[0] in CODE]


def incode(spans, a):
    return any(s <= a < e for s, e in spans)


class Lifted:
    """The last lift's functions as (start, end) pairs; known: more addresses that are function starts."""

    def __init__(self, ranges, known=()):
        self.ranges = sorted((r[0], r[1]) for r in ranges)
        self.firsts = [r[0] for r in self.ranges]
        self.starts = set(self.firsts) | set(known)
        self.ends = {}
        for start, end in self.ranges:
            self.ends.setdefault(end, []).append(start)
        self._decoded = {}

    def around(self, va):
        """The function va falls strictly inside, else None."""
        i = bisect.bisect_right(self.firsts, va) - 1
        return self.ranges[i] if i >= 0 and self.firsts[i] < va < self.ranges[i][1] else None

    def inside(self, va):
        return va in self.starts or self.around(va) is not None

    def decode(self, secs, start, end):
        """{address: instruction} of the linear decode from a function's start, as the lifter decodes it."""
        if (start, end) not in self._decoded:
            self._decoded[start, end] = {x.address: x for x in MD.disasm(read(secs, start, end - start) or b"", start)}
        return self._decoded[start, end]


def dword(secs, a):
    b = read(secs, a, 4)
    return struct.unpack("<I", b)[0] if b and len(b) == 4 else None


def _entry(spans, value, table_end):
    return value is not None and table_end - TABLE_REACH <= value < table_end and incode(spans, value)


def after_jump_table(secs, spans, va):
    """The dwords just before va are code addresses behind it (a switch's jump table), directly or with the switch's
    byte index table in between: every byte of that one is smaller than the number of entries."""
    if _entry(spans, dword(secs, va), va):
        return False                        # va is itself an entry
    head = read(secs, va, 4) or b"\0"
    if head[0] == 0:
        return False                        # `add [..], al` starts no function
    for end in range(va & ~3, va - BYTE_TABLE, -4):
        index = read(secs, end, va - end) or b""
        entries = 0
        while _entry(spans, dword(secs, end - 4 * (entries + 1)), end):
            entries += 1
        if entries >= TABLE_ENTRIES and all(b < entries for b in index):
            in_table = all(b < entries for b in head) or (index and head[0] < entries)
            return not in_table              # else va is still in the byte table
    return False


def table_word(secs, spans, a):
    """The dword at a is one of a jump table: aligned, with a code address before or after it."""
    return a % 4 == 0 and any(_entry(spans, dword(secs, n), a) for n in (a - 4, a + 4))


def after_jmp(secs, lifted, va):
    """A free address right after a tail jmp: the end of a lifted function whose last instruction is a jmp, or a
    `jmp rel32` to a function start. After a jmp inside a function comes one of its branches, not a start."""
    if lifted.around(va):
        return False
    for start in lifted.ends.get(va, ()):
        if any(x.address + x.size == va and x.mnemonic == "jmp" for x in lifted.decode(secs, start, va).values()):
            return True
    b = read(secs, va - 5, 5) or b""
    return len(b) == 5 and b[0] == 0xE9 and va + struct.unpack("<i", b[1:])[0] in lifted.starts


def table_or_jmp(secs, spans, lifted, va):
    if after_jump_table(secs, spans, va):
        return "jump table"
    return "jmp" if after_jmp(secs, lifted, va) else None


def eh_entries(secs):
    """{va: kind} of the C++ exception handlers: each `mov eax, FuncInfo; jmp` stub whose FuncInfo has MSVC's magic,
    and the unwind funclets and catch blocks that FuncInfo names. The frame handler alone calls them."""
    spans = code_spans(secs)
    out = {}

    def table(at, n, size):
        """The addresses of the n rows of a FuncInfo table, none for a count that cannot be one."""
        return range(at, at + n * size, size) if at and n and n <= 0x1000 else ()

    def note(va, kind):
        if va and incode(spans, va):
            out[va] = kind

    for s in secs:
        if s[0] not in CODE:
            continue
        for m in re.finditer(rb"(?=\xb8(....)\xe9....)", s[3], re.S):
            info = struct.unpack("<I", m.group(1))[0]
            if dword(secs, info) not in FUNCINFO_MAGIC:
                continue
            note(s[1] + m.start(), "ehhandler stub")
            states, unwind, tries, blocks = [dword(secs, info + 4 * i) for i in range(1, 5)]
            for row in table(unwind, states, 8):
                note(dword(secs, row + 4), "unwind funclet")
            for row in table(blocks, tries, 20):
                for handler in table(dword(secs, row + 16), dword(secs, row + 12), 16):
                    note(dword(secs, handler + 12), "catch block")
    return out


def print_eh(found, out=print):
    """The exception handlers' own group: found {va: text}."""
    out("C++ exception handlers (only the frame handler calls them; not missed functions): %d" % len(found))
    for va in sorted(found):
        out("  %s" % found[va])
