#!/usr/bin/env python3
"""Is a VA a safe seed? tools/seedcheck.py [--observed] [--seeds <seed_functions.json>] <va>[@<ref>] ...  (.venv)
Prints the byte before it, its first instructions, and the lifted function it falls inside, then a
`PROBLEM <va>: <reason>` line for each VA that is no plausible entry, and exits 1 if there is any:
outside executable code, no decode, padding or zero fill, inside an instruction of the lifted function it falls in
(decoded linearly from that function's start, as the lifter does), splitting that function in mid-flow (a seed
inside a function is fine only after a ret, jmp or padding), an alias entry into another body's shared tail, inside a
string run of strings.json (XBE data sections can be flagged executable), or a free address with no plausible
prologue (push reg, sub esp, mov reg, [esp+N], mov edi, edi) unless --observed (a run called it) or a reference
proves it.
A reference is <ref>, the address of what holds the VA: a push or mov instruction with it as its immediate, or an
aligned data word outside the lifted functions, and in no known string. It is checked in the XBE, and a false one is
always a problem. A seed
entry keeps it as "ref": "0x..."; --seeds checks every such entry of the file.
The disasm output must have been made from GAME_XBE (summary.json binary_sha1), else it exits 2.
Env: GAME_XBE (default game/extracted/default.xbe), FUNCTIONS_JSON (default the toolkit's
tools/disasm/output/functions.json; summary.json and strings.json are read next to it)."""
import bisect, hashlib, json, os, struct, sys
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
from capstone.x86 import X86_OP_IMM

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
XBE_EXEC = 0x4                         # XBE section flag: executable


def load(path):
    """Sections of an XBE as (name, va, size, raw bytes, executable)."""
    d = open(path, "rb").read()
    base, = struct.unpack_from("<I", d, 0x104)
    n, sa = struct.unpack_from("<II", d, 0x11C)
    secs = []
    for i in range(n):
        fl, va, vs, ra, rs, na = struct.unpack_from("<IIIIII", d, sa - base + i * 56)
        name = d[na - base:na - base + 12].split(b"\0")[0].decode()
        secs.append((name, va, vs, d[ra:ra + rs], bool(fl & XBE_EXEC)))
    return secs


def _section(secs, va):
    for s in secs:
        if s[1] <= va < s[1] + s[2]:
            return s
    return None


def _read(secs, va, n):
    s = _section(secs, va)
    return s[3][va - s[1]:va - s[1] + n] if s else b""


def _plausible_prologue(x):
    ops = x.op_str.replace(" ", "")
    return ((x.mnemonic == "push" and x.op_str in ("ebp", "esi", "edi", "ebx", "ecx"))
            or (x.mnemonic == "sub" and ops.startswith("esp,"))
            or (x.mnemonic == "mov" and "[esp" in ops and not ops.startswith("dwordptr["))
            or (x.mnemonic == "mov" and ops == "edi,edi"))


def _string_at(data_runs, va):
    return next(((s, n) for s, n in data_runs if s <= va < s + n), None)


def reference(secs, funcs, va, ref):
    """What at `ref` holds va (text for the report), or None when nothing there does."""
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    md.detail = True
    sec = _section(secs, ref)
    if sec is None:
        return None
    body = max(((f[0], f[1]) for f in funcs
                if f[0] <= ref < f[1] and not (len(f) > 2 and f[2] == "tail_jump_alias")), default=None)
    if sec[4]:
        on_boundary = body is None or any(x.address == ref for x in md.disasm(_read(secs, body[0], ref - body[0] + 16), body[0]))
        x = next(md.disasm(_read(secs, ref, 16), ref), None) if on_boundary else None
        if x and x.mnemonic in ("push", "mov") and any(o.type == X86_OP_IMM and o.imm & 0xFFFFFFFF == va
                                                         for o in x.operands):
            return f"{x.mnemonic} {x.op_str}"
    if body is None and ref % 4 == 0 and _read(secs, ref, 4) == struct.pack("<I", va):
        return f"the data word in {sec[0]}"
    return None


def check(secs, funcs, va, data_runs=(), observed=False, ref=None, md=Cs(CS_ARCH_X86, CS_MODE_32)):
    """(info line, [problems]) for one VA. funcs: sorted (start, end[, detection_method]) of the lifted functions;
    data_runs: (start, length) of known data (strings.json); observed: a run reached it (seed_icalls);
    ref: the address said to hold va."""
    text = None if ref is None else _string_at(data_runs, ref)
    by = None if ref is None or text else reference(secs, funcs, va, ref)
    info, probs = _check_start(secs, funcs, va, data_runs, observed, by is not None, md)
    if by is not None:
        info += f" | referenced by {ref:#010x} ({by})"
    elif text:
        probs = probs + [f"0x{ref:08X} lies inside the string at 0x{text[0]:08X}"]
    elif ref is not None:
        probs = probs + [f"0x{ref:08X} does not reference 0x{va:08X}"]
    return info, probs


def _check_start(secs, funcs, va, data_runs, observed, proven, md):
    aliases = {f[0] for f in funcs if len(f) > 2 and f[2] == "tail_jump_alias"}
    bodies = sorted((f[0], f[1]) for f in funcs if f[0] not in aliases)
    starts = [f[0] for f in bodies]
    i = bisect.bisect_right(starts, va) - 1
    inside = i >= 0 and bodies[i][0] <= va < bodies[i][1]
    prev = _read(secs, va - 1, 1)
    decoded = [x for x, _ in zip(md.disasm(_read(secs, va, 32), va), range(3))]
    ins = [f"{x.mnemonic} {x.op_str}".strip() for x in decoded]
    where = ("START" if inside and bodies[i][0] == va else ("inside %#x-%#x" % bodies[i] if inside else "free")
             ) + (" alias" if va in aliases else "")
    info = f"{va:#x}: prev={prev.hex() if prev else None} {where} | {' ; '.join(ins)}"

    sec = _section(secs, va)
    if sec is None or not sec[4]:
        return info, ["outside executable code" + (f" ({sec[0]})" if sec else "")]
    run_at = _string_at(data_runs, va)
    if run_at:
        return info, [f"inside the string at 0x{run_at[0]:08X} ({run_at[1]} bytes)"]
    head = _read(secs, va, 2)
    if head[:1] == b"\xcc" or head == b"\0\0":
        return info, ["starts with padding or zero fill"]
    if not ins:
        return info, ["no instruction decodes here"]
    if not inside:
        if va in aliases or observed or proven or _plausible_prologue(decoded[0]):
            return info, []
        return info, [f"free code with no plausible prologue ({ins[0]}), not observed"]
    start, end = bodies[i]
    if start == va:
        return info, []
    if va in aliases:
        # Seeding the alias splits the body at its shared epilogue: the body above then ends without its tail.
        return info, [f"an alias entry into the shared tail of 0x{start:08X}-0x{end:08X}"]
    last = None
    for x in md.disasm(_read(secs, start, va - start + 16), start):
        if x.address == va:
            break
        if x.address + x.size > va:
            return info, [f"inside the instruction at 0x{x.address:08X} ({x.mnemonic} {x.op_str})".replace(" )", ")")]
        last = x
    else:
        return info, [f"no linear decode of 0x{start:08X}-0x{end:08X} reaches it"]
    if last is not None and not (last.mnemonic.startswith(("ret", "jmp")) or last.mnemonic in ("int3", "nop")):
        return info, [f"splits 0x{start:08X}-0x{end:08X} after {last.mnemonic} {last.op_str}".rstrip()
                      + " (not after ret/jmp/padding)"]
    return info, []


def parse_target(text):
    """(va, ref or None) of `<va>` or `<va>@<ref>`, both hex; ValueError for anything else."""
    va, at, ref = text.partition("@")
    try:
        pair = int(va, 16), int(ref, 16) if at else None
    except ValueError:
        raise ValueError(f"{text}: not <va> or <va>@<ref> in hex") from None
    if not all(x is None or 0 <= x <= 0xFFFFFFFF for x in pair):
        raise ValueError(f"{text}: an address has 32 bits at most")
    return pair


def seed_targets(path):
    """(va, ref) of every seed entry that names the address that references it. ValueError for a file that is not a
    list of seeds: an address, or an object whose "start" (and "ref", if it has one) is a hex string."""
    with open(path) as fh:
        data = json.load(fh)
    if not isinstance(data, list):
        raise ValueError(f"{path}: not a list of seeds")
    targets = []
    for e in data:
        if type(e) is int and 0 <= e <= 0xFFFFFFFF:
            continue
        if not (isinstance(e, dict) and isinstance(e.get("start"), str) and isinstance(e.get("ref", ""), str)):
            raise ValueError(f"{path}: not a seed: {json.dumps(e)}")
        if parse_target(e["start"])[1] is not None:
            raise ValueError(f"{path}: \"start\" is one address: {e['start']}")
        if "ref" in e:
            targets.append(parse_target(f"{e['start']}@{e['ref']}"))
    return targets


def run(secs, funcs, vas, out=print, data_runs=(), observed=False):
    bad = 0
    lines = []
    for target in vas:                   # a VA, or (VA, the address said to reference it)
        va, ref = target if isinstance(target, tuple) else (target, None)
        info, probs = check(secs, funcs, va, data_runs=data_runs, observed=observed, ref=ref)
        out(info)
        for p in probs:
            lines.append(f"PROBLEM 0x{va:08X}: {p}")
        bad += bool(probs)
    for line in lines:
        out(line)
    return 1 if bad else 0


def pairing_problem(xbe_path, functions_path):
    """None if the disasm output next to functions_path was made from xbe_path (summary.json binary_sha1)."""
    try:
        with open(os.path.join(os.path.dirname(functions_path), "summary.json")) as fh:
            recorded = json.load(fh).get("binary_sha1")
    except (OSError, ValueError):
        recorded = None
    if not recorded:
        return "the disasm output records no binary_sha1: re-run tools.disasm on this XBE"
    with open(xbe_path, "rb") as fh:
        have = hashlib.sha1(fh.read()).hexdigest()
    if have != recorded.lower():
        return f"the disasm output was made from another XBE (sha1 {recorded}, this one {have})"
    return None


def main(argv):
    observed = "--observed" in argv
    argv = [a for a in argv if a != "--observed"]
    try:
        seeds = []
        if "--seeds" in argv:
            i = argv.index("--seeds")
            if i + 1 == len(argv):
                raise ValueError("--seeds needs a file")
            seeds, argv = seed_targets(argv[i + 1]), argv[:i] + argv[i + 2:]
        targets = seeds + [parse_target(x) for x in argv]
    except (OSError, ValueError, KeyError, TypeError) as e:
        print(f"seedcheck: {e}", file=sys.stderr)
        return 2
    xbe = os.environ.get("GAME_XBE", os.path.join(R, "game/extracted/default.xbe"))
    fpath = os.environ.get("FUNCTIONS_JSON",
                           os.path.join(R, "engine/xboxrecomp/tools/disasm/output/functions.json"))
    bad = pairing_problem(xbe, fpath)
    if bad:
        print(f"seedcheck: {bad}", file=sys.stderr)
        return 2
    funcs = sorted((int(f["start"], 16), int(f["end"], 16), f.get("detection_method", ""))
                   for f in json.load(open(fpath)))
    try:
        with open(os.path.join(os.path.dirname(fpath), "strings.json")) as fh:
            data_runs = [(int(e["address"], 16), int(e["length"])) for e in json.load(fh)]
    except OSError:
        data_runs = []
    return run(load(xbe), funcs, targets, data_runs=data_runs, observed=observed)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
