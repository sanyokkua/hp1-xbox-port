#!/usr/bin/python3 -IB
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""The stamp of one game's full lift: what the lift is made from.

    lift_stamp.py <game id> [--xbe <default.xbe>]             prints the stamp (two lines)
    lift_stamp.py <game id> --check <gen dir> [--xbe <xbe>]   exit 0 when <gen dir>/.lift_stamp is that stamp, else 1

Line 1, "inputs <sha256>": the game's seed_functions.json, lift.env and icall_caller_pop.json if any (games/<id>/), the hook declarations of its
hooks.c as the lifter reads them (tools/recomp/manual_scan.py: the functions it defines, wraps and names; not the
bodies), and every file of the toolkit's tools/ (Python and the data files it reads, not tests, docs or output) and
templates/runtime/ (the register model), the lifter's switches (SWITCHES, from the environment) and the feedback
files it reads by default (FEEDBACK, in its output folder). The toolkit is XBOXRECOMP_DIR's, as engine/tools/regen.sh uses it, else
engine/xboxrecomp. Line 2, "xbe <sha256>" of the program lifted ("xbe -" when not given); --check compares it only
when --xbe is given. engine/tools/regen.sh writes the stamp after a full lift; tools/build_release.sh and
tools/make_dmg.sh check it. Python 3.9 standard library only.
"""
import hashlib
import importlib.util
import os
import sys

ENGINE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
REPO = os.path.dirname(ENGINE)
SKIP_DIRS = {"output", "__pycache__", "tests", "conformance", ".pytest_cache"}
# The lifter's switches (tools/recomp/translator.py: registers, x87 and leaf values kept in C locals; on unless "0").
SWITCHES = ("RECOMP_LEAF_LOCALS", "RECOMP_X87_LOCALS", "RECOMP_REG_LOCALS")
# Feedback files tools.recomp reads by default from its own output folder (__main__.py --icall-sites).
FEEDBACK = (os.path.join("tools", "recomp", "output", "icall_sites.json"),)


def _toolkit():
    return os.path.realpath(os.environ.get("XBOXRECOMP_DIR") or os.path.join(ENGINE, "xboxrecomp"))


def _files(top):
    out = []
    for root, dirs, names in os.walk(top):
        dirs[:] = sorted(d for d in dirs if d not in SKIP_DIRS)
        for n in sorted(names):
            if n.startswith("test_") or n.endswith((".pyc", ".md")) or n == ".DS_Store":
                continue
            out.append(os.path.join(root, n))
    return out


def _hooks(tk, hooks):
    spec = importlib.util.spec_from_file_location("manual_scan", os.path.join(tk, "tools", "recomp", "manual_scan.py"))
    scan = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(scan)
    if not os.path.exists(hooks):
        return b"no hooks"
    return "\n".join(",".join("%08X" % a for a in sorted(s)) for s in scan.scan(hooks)).encode()


def _sha_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def stamp(game, xbe=None):
    tk = _toolkit()
    game_dir = os.path.join(REPO, "games", game)
    h = hashlib.sha256()
    for name in ("seed_functions.json", "lift.env"):
        h.update(name.encode() + b"\0" + _sha_file(os.path.join(game_dir, name)).encode() + b"\n")
    pops = os.path.join(game_dir, "icall_caller_pop.json")      # optional (regen.sh passes it when present)
    if os.path.exists(pops):
        h.update(b"icall_caller_pop.json\0" + _sha_file(pops).encode() + b"\n")
    h.update(b"hooks\0" + _hooks(tk, os.path.join(game_dir, "hooks.c")) + b"\n")
    for name in SWITCHES:
        h.update(("%s=%d\n" % (name, os.environ.get(name, "1") != "0")).encode())
    for rel in FEEDBACK:
        path = os.path.join(tk, rel)
        h.update(rel.encode() + b"\0" + (_sha_file(path).encode() if os.path.exists(path) else b"none") + b"\n")
    for top in (os.path.join(tk, "tools"), os.path.join(tk, "templates", "runtime")):
        for path in _files(top):
            h.update(os.path.relpath(path, tk).encode() + b"\0" + _sha_file(path).encode() + b"\n")
    return "inputs %s\nxbe %s\n" % (h.hexdigest(), _sha_file(xbe) if xbe else "-")


def main(argv):
    args = argv[1:]
    if not args:
        sys.exit(__doc__)
    game, xbe, check = args[0], None, None
    rest = args[1:]
    while rest:
        if rest[0] == "--xbe" and len(rest) > 1:
            xbe, rest = rest[1], rest[2:]
        elif rest[0] == "--check" and len(rest) > 1:
            check, rest = rest[1], rest[2:]
        else:
            sys.exit(__doc__)
    try:
        now = stamp(game, xbe)
    except OSError as e:
        print("lift_stamp: %s: %s" % (e.filename, e.strerror), file=sys.stderr)
        return 2
    if check is None:
        sys.stdout.write(now)
        return 0
    try:
        with open(os.path.join(check, ".lift_stamp")) as f:
            have = f.read().splitlines()
    except OSError:
        return 1
    want = now.splitlines()
    return 0 if have[:1] == want[:1] and (xbe is None or have[1:2] == want[1:2]) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
