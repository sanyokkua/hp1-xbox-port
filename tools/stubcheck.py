#!/usr/bin/env python3
"""Are any of the lifter's "not detected" stubs real code?   .venv/bin/python tools/stubcheck.py <game id>  (capstone)

engine/gen/recomp_stubs_unresolved.c gives every direct call or jump target the disassembler did not
detect as a function an empty body (`g_esp += 4`, a bare ret; `g_esp += 4+N` where the bytes end in
`ret N`). For bytes the lifter decoded out of alignment that is harmless: nothing reaches them. For a real
instruction start -- typically a function's shared exit (`pop esi; pop ebp; pop edi; ret`) that another
path jumps to -- it is a silent bug: the pops never happen and the caller gets its registers and stack back
wrong (Harry Potter CoS: a tail jump to such an exit froze the game at the next door). Each stub is classed:
  BOUNDARY  an instruction start inside a detected function: real code, seed it (games/<id>/seed_functions.json)
  code      outside every function but in a code section: real code, seed it
  mid-insn  inside an instruction of a detected function: a misdecode, harmless
  pad       int3 alignment padding (reached only from a misdecoded jump table): harmless
  alias     the back-edge of an alias entry (a second entry into a body, lifted from that address on) into the part
            of its body before it: harmless unless that alias runs. Not counted.
  unref     an instruction start no lifted body calls or jumps to (its only callers were in code the lifter drops as
            dead, e.g. a body's bytes past its last ret): the empty stub never runs. Not counted.
  table     reached only from a jump table decoded as code (games/<id>/stubcheck.json, reviewed): harmless
  data      outside the code sections, or past a section's raw size (zero fill): harmless
Exits 1 when any stub is real code. Seeding one can split a function and turn its internal jumps into new
stubs: regenerate (engine/tools/regen.sh) and run this again until it passes.
From hpcos-xbox-port's tools/stubcheck.py; the XBE reader is inlined and the code ranges come from the
section headers."""
import bisect, glob, json, os, re, struct, sys
from capstone import Cs, CS_ARCH_X86, CS_MODE_32

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
# The title's code and the linked XDK code libraries (data sections such as .rdata, XON_RD, DOLBY are not code).
CODE_SECTIONS = {".text", "D3D", "D3DX", "XGRPH", "DSOUND", "XPP", "XMV", "WMADEC", "XONLINE", "XNET"}


def load(path):
    d = open(path, "rb").read()
    base, = struct.unpack_from("<I", d, 0x104)
    n, sa = struct.unpack_from("<II", d, 0x11C)
    secs = []
    for i in range(n):
        o = sa - base + i * 56
        _fl, va, vs, ra, rs, na = struct.unpack_from("<IIIIII", d, o)
        secs.append((d[na - base:na - base + 12].split(b"\0")[0].decode(), va, vs, d[ra:ra + rs]))
    return secs


def read(secs, va, n):
    for _nm, v, _vs, b in secs:
        if v <= va < v + len(b):
            return b[va - v:va - v + n]
    return b""


# What a lifted body reaches: a jump or tail call (`sub_X();`) and a direct call, which the lifter routes through
# RECOMP_ABI_CALL(0x<target>u, <name>) (the ABI check's hook; a plain call when it is off). The name is the function's
# or a label's (a naming pass may rename it), so a call counts by its address. Missing calls made a stub that lifted
# code calls look "unref" (Harry Potter GoF's 0x1B2F0, called from 0x1B3C0 and 0x1C270).
JUMP = re.compile(r"\b(sub_[0-9A-F]{8})\(\)")
CALL = re.compile(r"RECOMP_ABI_CALL\(0x([0-9A-Fa-f]+)u, [A-Za-z_]\w*\)")


def lifted_refs(paths):
    """{"sub_X": {the lifted functions (or "?") that call or jump to address X}} over the generated C files."""
    refs = {}
    for path in paths:
        cur = None
        for line in open(path, errors="ignore"):
            m = re.match(r"^void (sub_[0-9A-F]{8})(_gen)?\(void\)", line)
            if m:
                cur = m.group(1)
            targets = JUMP.findall(line) + ["sub_%08X" % int(a, 16) for a in CALL.findall(line)]
            for t in targets:
                refs.setdefault(t, set()).add(cur or "?")
    return refs


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    GAME = sys.argv[1]
    XBE = os.environ.get("GAME_XBE", os.path.join(R, "game", GAME, "default.xbe"))
    GEN = os.environ.get("RECOMP_GEN_DIR", os.path.join(R, "engine/gen", GAME))
    OUT = os.path.join(R, "engine/xboxrecomp/tools/disasm/output")
    FUNCS = os.path.join(OUT, "functions.json")
    if open(os.path.join(OUT, ".game")).read().strip() != GAME:
        sys.exit(f"stubcheck: the toolkit output is not {GAME}'s: run engine/tools/regen.sh {GAME}")
    secs = load(XBE)
    code = [(v, v + vs) for nm, v, vs, _ in secs if nm in CODE_SECTIONS]
    fs = json.load(open(FUNCS))
    rng = sorted((int(f["start"], 16), int(f["end"], 16)) for f in fs)
    starts = [r[0] for r in rng]
    alias = {int(f["start"], 16) for f in fs if f.get("detection_method") == "tail_jump_alias"}
    own = [r for r in rng if r[0] not in alias]          # bodies; an alias is a second entry into one
    own_starts = [r[0] for r in own]
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    refs = lifted_refs(glob.glob(os.path.join(GEN, "recomp_0*.c")))
    stubs = re.findall(r"0x([0-9A-F]+): (?:not detected|ret \d+) \*/",
                       open(os.path.join(GEN, "recomp_stubs_unresolved.c")).read())
    # Reviewed stubs reached only from bytes the lifter decoded out of a jump table (unreachable code after an indirect
    # jump and its cases' returns), each with the reason. Kept short: every entry was disassembled by hand.
    _reviewed = os.path.join(R, "games", GAME, "stubcheck.json")   # {"0xADDR": "reason"}: each disassembled by hand
    TABLE_MISDECODE = {int(k, 16): v for k, v in json.load(open(_reviewed)).items()} if os.path.exists(_reviewed) else {}
    real = 0
    for a in (int(x, 16) for x in stubs):
        i = bisect.bisect_right(starts, a) - 1
        if not any(lo <= a < hi for lo, hi in code):
            kind = "data"          # a "function" the disassembler found in a data section (e.g. XON_RD) is not code
        elif i >= 0 and rng[i][0] <= a < rng[i][1]:
            s = rng[i][0]
            kind = "BOUNDARY" if a in {x.address for x in md.disasm(read(secs, s, a - s + 16), s)} else "mid-insn"
            j = bisect.bisect_right(own_starts, a) - 1
            body = own[j] if j >= 0 and own[j][0] < a < own[j][1] else None
            src = [int(n[4:], 16) for n in refs.get("sub_%08X" % a, []) if n.startswith("sub_")]
            if kind == "BOUNDARY" and body and src and all(x in alias and body[0] <= x < body[1] for x in src):
                kind = "alias"
        else:
            # bytes past a section's raw data (zero fill, nothing in the file) are not code
            kind = "code" if any(lo <= a < hi for lo, hi in code) and read(secs, a, 1) else "data"
        if kind in ("BOUNDARY", "code") and read(secs, a, 1) == b"\xcc":
            kind = "pad"
        if kind in ("BOUNDARY", "code") and a in TABLE_MISDECODE:
            kind = "table"
        if kind in ("BOUNDARY", "code") and not refs.get("sub_%08X" % a):
            kind = "unref"
        real += kind in ("BOUNDARY", "code")
        ins = [f"{x.mnemonic} {x.op_str}" for x, _ in zip(md.disasm(read(secs, a, 16), a), range(2))]
        print(f"{a:#010x} {kind:8} from {','.join(sorted(refs.get('sub_%08X' % a, [])))} | {' ; '.join(ins)}")
    print(f"stubcheck: {len(stubs)} stubs, {real} real code" + (" -- seed them" if real else ""))
    sys.exit(1 if real else 0)


if __name__ == "__main__":
    main()
