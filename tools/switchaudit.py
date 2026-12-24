#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""tools/switchaudit.py <game id>: does every lifted jump table keep all its arms?   (.venv: capstone)

For each `switch: N entries` in the generated code (build/gen/<id>, or RECOMP_GEN_DIR), finds the indirect jump that
reads the table (`jmp [reg*4 + table]`) in the XBE and the table's bound from the code before it:
  direct     `cmp reg, K; ja/jae` on the index: K+1 entries (K for jae)
  byte map   `movzx reg, byte [x + map]` after such a cmp: the largest byte of map[0..K], plus one
and prints every switch whose N differs: SHORT (fewer arms than the bound) is a bug; long (more) is the next table's
words read as arms of this one, never taken. A lifted switch with fewer arms than the table sends the missing indexes to the
indirect-call table: an arm that is a function of its own there (recomp_dispatch.c) runs, so a switch whose missing arms
all are is whole (`itail`); one that is not is an [ICALL] miss at run time. A seed inside the function (it splits the
body and the lifter ends a table at the first arm outside its piece) is the usual cause. Lines whose jump sits in a
function's alias copy are marked `alias`: those bodies run only if something jumps into that second entry.
Env: GAME_XBE (default game/<id>/default.xbe). Exit 1 on a short switch outside alias copies, or when no switch is found."""
import bisect, glob, json, os, re, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sigmatch import load, read  # noqa: E402
from capstone import Cs, CS_ARCH_X86, CS_MODE_32  # noqa: E402
from capstone.x86 import X86_OP_IMM, X86_OP_MEM, X86_OP_REG  # noqa: E402

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
if len(sys.argv) != 2:
    sys.exit(__doc__)
GAME = sys.argv[1]
XBE = os.environ.get("GAME_XBE", os.path.join(R, "game", GAME, "default.xbe"))
GEN = os.environ.get("RECOMP_GEN_DIR", os.path.join(R, "build/gen", GAME))
secs = load(XBE)
fs = json.load(open(os.path.join(R, "engine/xboxrecomp/tools/disasm/output/functions.json")))
ranges = sorted((int(f["start"], 16), int(f["end"], 16)) for f in fs)
starts = [r[0] for r in ranges]
md = Cs(CS_ARCH_X86, CS_MODE_32)
md.detail = True

FUNC = re.compile(r"^void (sub_[0-9A-F]{8})(?:_gen)?\(void\)")   # _gen: a body a hook wraps
SWITCH = re.compile(r"MEM32\((\w+) \* 4 \+ 0x([0-9A-F]+)\); /\* switch: (\d+) entries")
LABEL = re.compile(r"^loc_([0-9A-F]{8}): ;")
ARM = re.compile(r"\s*if \(_jt == 0x([0-9A-F]{8})u\) goto ")
ENTRY = re.compile(r"\{ 0x([0-9A-F]{8})u, ")

dispatch = set()
if os.path.isfile(os.path.join(GEN, "recomp_dispatch.c")):
    with open(os.path.join(GEN, "recomp_dispatch.c"), errors="replace") as f:
        dispatch = {int(va, 16) for va in ENTRY.findall(f.read())}
FAILED = re.compile(r"/\* FAILED[^*\n]* at 0x([0-9A-F]{8}) \*/")    # the lifter's empty body: in the table, but no code
for name in os.listdir(GEN) if os.path.isdir(GEN) else ():
    if name.endswith(".c"):
        with open(os.path.join(GEN, name), errors="replace") as f:
            dispatch -= {int(va, 16) for va in FAILED.findall(f.read())}


def lost_arm(lines, i, table, want):
    """True when one of the table's `want` arms is neither a case of the switch at lines[i] nor in the dispatch table."""
    cases = set()
    for line in lines[i + 1:]:
        m = ARM.match(line)
        if not m:
            break
        cases.add(int(m.group(1), 16))
    words = read(secs, table, 4 * want)
    if not words or len(words) < 4 * want:
        return True
    return any(w not in cases and w not in dispatch for w, in struct.iter_unpack("<I", words))


def jumps_to(table):
    """VAs of `jmp dword ptr [reg*4 + table]` (ff 24 xx <table>) in the code sections."""
    pat = re.compile(rb"\xff\x24[\x85\x8d\x95\x9d\xad\xb5\xbd]" + re.escape(struct.pack("<I", table)))
    out = []
    for name, va, _vs, raw in secs:
        out += [va + m.start() for m in pat.finditer(raw)]
    return out


NO_FLAGS = {"mov", "movss", "movsd", "movaps", "movups", "movzx", "movsx", "lea", "push", "pop", "nop", "fld", "fst",
            "fstp", "fild", "fxch", "xchg", "xorps", "movsb", "movsw", "rep", "fldz", "fld1"}


def reg_const(ins, j, reg):
    """The constant a register holds at ins[j] (`mov reg, imm` before it, the register not written in between)."""
    for x in reversed(ins[max(0, j - 40):j]):
        if x.mnemonic == "mov" and x.operands[0].type == X86_OP_REG and x.reg_name(x.operands[0].reg) == reg:
            return x.operands[1].imm if x.operands[1].type == X86_OP_IMM else None
        if x.op_str.split(",")[0].strip() == reg or (x.mnemonic == "call" and reg in ("eax", "ecx", "edx")):
            return None
    return None


def bound(jmp_va, lo):
    """The table's entry count from the code between lo and the jump, or None when no bound is found."""
    for start in [lo] + list(range(jmp_va - 0x80, jmp_va - 8)):   # a start whose decode lands on the jump
        if start < lo:
            continue
        ins = [i for i in md.disasm(read(secs, start, jmp_va - start + 8) or b"", start) if i.address <= jmp_va]
        if ins and ins[-1].address == jmp_va and len(ins) > 4:
            break
    else:
        return None, "no decode"
    k = idx = None
    bytemap = None
    for i in reversed(ins[-20:-1]):
        if i.mnemonic == "movzx" and len(i.operands) == 2 and i.operands[1].type == X86_OP_MEM and i.operands[1].size == 1:
            bytemap = i.operands[1].mem.disp
        if i.mnemonic in ("ja", "jae") and k is None:
            # the compiler may schedule moves between the cmp and the ja: skip instructions that leave the flags
            j = ins.index(i) - 1
            while j >= 0 and ins[j].mnemonic.split()[0] in NO_FLAGS:
                j -= 1
            c = ins[j] if j >= 0 else None
            if c is None or c.mnemonic != "cmp":
                break   # the nearest flag setter is not a cmp: no bound
            if c.operands[1].type == X86_OP_IMM:
                lim = c.operands[1].imm
            elif c.operands[1].type == X86_OP_REG:   # cmp eax, edi after `mov edi, 3`
                lim = reg_const(ins, j, c.reg_name(c.operands[1].reg))
            else:
                lim = None
            if lim is None:
                break
            k = lim + (1 if i.mnemonic == "ja" else 0)
            idx = c.op_str
            # `cmp r, K; ja; je`: the index K takes the je, so the table (or map) is indexed by 0..K-1 only
            nxt = ins[ins.index(i) + 1]
            if i.mnemonic == "ja" and nxt.mnemonic == "je" and nxt.address < jmp_va:
                k -= 1
            break
    if k is None:
        return None, "no cmp/ja"
    if bytemap:
        m = read(secs, bytemap & 0xFFFFFFFF, k)
        if not m or len(m) < k:
            return None, "byte map unreadable"
        return max(m) + 1, f"byte map {bytemap:#x}[0..{k - 1}] via {idx}"
    return k, f"cmp {idx}"


def words_into(table, rng):
    """How many words from the table on point into the function range rng (a fallback when no bound is found; it
    over-counts when the next table follows at once)."""
    k = 0
    while rng:
        w = read(secs, table + 4 * k, 4)
        if not w or len(w) < 4 or not rng[0] <= struct.unpack("<I", w)[0] < rng[1] + 0x400:
            return k
        k += 1
    return 0


def owner(va):
    """The widest lifted function holding va (an alias entry's range sits inside its main function's)."""
    held = [r for r in ranges[:bisect.bisect_right(starts, va)] if r[0] <= va < r[1]]
    return min(held) if held else None


bad = 0
rows = []
total = 0
for path in sorted(glob.glob(os.path.join(GEN, "recomp_*.c"))):
    fn = None
    label = None
    with open(path, errors="replace") as f:
        lines = f.readlines()
    for i, line in enumerate(lines):
        m = FUNC.match(line)
        if m:
            fn, label = m.group(1), None
            continue
        m = LABEL.match(line)
        if m:
            label = int(m.group(1), 16)
        m = SWITCH.search(line)
        if not m:
            continue
        total += 1
        table, n = int(m.group(2), 16), int(m.group(3))
        fva = int(fn[4:], 16)
        jmps = [j for j in jumps_to(table) if j >= fva and (owner(j) is None or owner(j)[0] <= j)]
        jmps = [j for j in jmps if j >= (label or fva)] or jmps
        if not jmps:
            rows.append((fn, table, n, None, f"jump not found; {words_into(table, owner(fva))} table words point into "
                         "the function", "", False))
            continue
        j = min(jmps)
        want, how = bound(j, label if label and label <= j else max(fva, j - 0x60))
        if want is None:
            want, how = bound(j, max(fva, j - 0x60))
        alias = "alias" if any(s < fva < e for s, e in ranges if s != fva and e >= j) else ""
        if want is None:
            how += f"; {words_into(table, owner(j))} table words point into the function"
        elif how.startswith("byte map") and words_into(table, owner(j)) < want:
            # a map value past the table's last code word would jump to data on the console too: never used
            want = words_into(table, owner(j))
            how += f", capped at the table's {want} code words"
        itail = want is not None and n < want and not lost_arm(lines, i, table, want)
        rows.append((fn, table, n, want, how, alias, itail))
        if want is not None and n < want and not alias and not itail:
            bad += 1

if not total:
    sys.exit(f"switchaudit: no switches found in {GEN} (not lifted yet, or another folder: RECOMP_GEN_DIR)")
ok = sum(1 for r in rows if r[3] == r[2])
unk = [r for r in rows if r[3] is None]
short = [r for r in rows if r[3] is not None and r[2] < r[3] and not r[6]]
itails = [r for r in rows if r[6]]
long_ = [r for r in rows if r[3] is not None and r[2] > r[3]]
print(f"switchaudit: {total} switches, {ok} match their bound, {len(short)} short ({bad} outside alias copies), "
      f"{len(itails)} whole through the dispatch table, {len(long_)} long, {len(unk)} without a bound found")
for fn, table, n, want, how, alias, _ in short:
    print(f"  SHORT {fn} table {table:#x}: lifted {n}, bound {want} ({how}) {alias}")
for fn, table, n, want, how, alias, _ in itails:
    print(f"  itail {fn} table {table:#x}: lifted {n}, bound {want} ({how}) {alias}")
for fn, table, n, want, how, alias, _ in long_:   # the next table's words read as arms: never taken, harmless
    print(f"  long  {fn} table {table:#x}: lifted {n}, bound {want} ({how}) {alias}")
for fn, table, n, want, how, alias, _ in unk:
    print(f"  ?     {fn} table {table:#x}: lifted {n} ({how}) {alias}")
sys.exit(1 if bad else 0)
