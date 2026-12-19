# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Scans a mounted DMG for game code and game data. Used by tests/dmg_no_game_code.sh.

    /usr/bin/python3 -IB tests/dmg_scan.py <mounted DMG folder> <disc>...   (a disc: an image, or a folder of extracted files)

Give one disc per game in the DMG. A disc is read through mac/xdvdfs.py when it is an image. Exit 0: clean. Exit 1: at least one FAIL line was printed.
Python 3.9 standard library only.
"""
import fnmatch
import hashlib
import json
import os
import re
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.realpath(__file__)), "..", "mac"))
import xdvdfs  # noqa: E402

MIN_FILE = 64                 # smaller files (empty ones) collide with our own empty files
WINDOW = 64                   # bytes of one code window
STRIDE = 1024                 # windows start every STRIDE bytes: any 3 KB slice of the code holds two of them
MIN_DISTINCT = 24             # a window with fewer distinct byte values is padding and matches any binary
MIN_WINDOW_HITS = 2
LIFTED_NAMES_LIMIT = 150      # distinct sub_XXXXXXXX names; one lifted chunk has 250 to 400
KIT_MUST_HAVE = ("kit/bin/probe", "kit/bin/install_steps.sh", "kit/mac/xdvdfs.py", "kit/mac/xbe_check.py",
                 "kit/mac/copy_disc.py", "kit/mac/migrate_settings.py", "kit/mac/build_game.sh", "kit/mac/assemble_app.sh", "kit/lift/tools",
                 "kit/lift/templates", "kit/py/capstone", "kit/libs/libSDL2-2.0.0.dylib", "kit/libs/libSDL3.0.dylib",
                 "kit/VERSION")
READY_GAME_MUST_HAVE = ("lift/seed_functions.json", "lift/hooks.c", "lift/lift.env", "lib/link.txt", "lib/cflags.txt")
BAD_NAMES = ("*.xbe", "default.xbe", "*.bin", "*.bfs", "*.fsb", "*.xmv", "*.hog", "*.thp", "*.awd", "*.bum", "*.btv", "*.bgv", "*.rws",
             "*.lwd", "*.hwd", "*.m2v", "*.xwb", "*.iso", "*.xiso", "*.icns", "*.pyc", "recomp_dispatch*", "recomp_*.o")
LIFTED_C = "recomp_*.c"

failed = False


def bad(text):
    global failed
    failed = True
    print("FAIL: " + text)


def dmg_files(top):
    """Real files of the DMG as (absolute path, path inside the DMG); symbolic links (Applications) are not followed."""
    for folder, dirs, names in os.walk(top):
        for n in names:
            p = os.path.join(folder, n)
            if os.path.isfile(p) and not os.path.islink(p):
                yield p, os.path.relpath(p, top)


class Disc:
    """The disc's files, from an image or a folder: (path, size) pairs and a way to read each one."""

    def __init__(self, source):
        self._folder = source if os.path.isdir(source) else None
        self._image = None if self._folder else xdvdfs.open_disc(source)
        if self._folder:
            self.files = []
            for folder, _, names in os.walk(self._folder):
                for n in names:
                    p = os.path.join(folder, n)
                    self.files.append((os.path.relpath(p, self._folder).replace(os.sep, "/"), os.path.getsize(p)))
        else:
            self.files = [(e.path, e.size) for e in self._image.walk() if not e.is_dir]

    def chunks(self, rel):
        if self._image:
            return self._image.iter_file(rel, 1 << 20)
        return self._read_folder_file(os.path.join(self._folder, *rel.split("/")))

    @staticmethod
    def _read_folder_file(path):
        with open(path, "rb") as f:
            for block in iter(lambda: f.read(1 << 20), b""):
                yield block

    def read(self, rel):
        return b"".join(self.chunks(rel))


def code_of(xbe):
    """The bytes of every executable section of a default.xbe (.text and the library code next to it)."""
    base = struct.unpack_from("<I", xbe, 0x104)[0]
    count, table = struct.unpack_from("<II", xbe, 0x11C)
    code = b""
    for i in range(count):
        flags, _, _, raw, size = struct.unpack_from("<IIIII", xbe, table - base + i * 56)
        if flags & 4:
            code += xbe[raw:raw + size]
    return code


def counting_table(w):
    """True for a window that is one arithmetic run of bytes, 16-bit or 32-bit words (0x64, 0x65, ...): a table that
    any binary may hold too (FlatOut's WMA decoder and capstone share three), not the game's own code."""
    for size in (1, 2, 4):
        vals = [int.from_bytes(w[i:i + size], "little") for i in range(0, len(w) - size + 1, size)]
        steps = {(b - a) % (1 << (8 * size)) for a, b in zip(vals, vals[1:])}
        if len(steps) == 1:
            return True
    return False


def code_windows(code):
    wins = [code[i:i + WINDOW] for i in range(0, len(code) - WINDOW, STRIDE)]
    return [w for w in wins if len(set(w)) >= MIN_DISTINCT and not counting_table(w)]


def check_names(files, discs):
    disc_names = {os.path.basename(p).lower() for disc in discs for p, size in disc.files if size >= MIN_FILE}
    for _, rel in files:
        name = os.path.basename(rel)
        if any(fnmatch.fnmatchcase(name.lower(), pat.lower()) for pat in BAD_NAMES):
            bad("a game or generated file by name: " + rel)
        elif fnmatch.fnmatchcase(name, LIFTED_C):
            bad("lifted game code by name: " + rel)
        elif "__pycache__" in rel.split(os.sep):
            bad("a Python cache (it holds the builder's paths): " + rel)
        elif name.lower() in disc_names:
            bad("a file named like one on the disc: " + rel)


def check_kit_layout(files):
    rels = [rel.replace(os.sep, "/") for _, rel in files]

    def has(path):
        return any(r.endswith("/" + path) or ("/" + path + "/") in r for r in rels)

    for want in KIT_MUST_HAVE:
        if not has(want):
            bad("the kit file is missing: " + want)
    ready = []
    for path, rel in files:
        parts = rel.replace(os.sep, "/").split("/")
        if parts[-1] == "game.json" and "games" in parts:
            with open(path) as f:
                info = json.load(f)
            if info.get("ready"):
                ready.append("/".join(parts[:-1]))
    if not ready:
        bad("the kit holds no ready game")
    for folder in ready:
        for want in READY_GAME_MUST_HAVE:
            if not any(r == folder + "/" + want or r.startswith(folder + "/" + want + "/") for r in rels):
                bad("the kit file is missing: %s/%s" % (folder, want))


def title_id(xbe):
    """The title id in an XBE's certificate (0 when the file is too short)."""
    if len(xbe) < 0x120:
        return 0
    base, cert = struct.unpack_from("<I", xbe, 0x104)[0], struct.unpack_from("<I", xbe, 0x118)[0]
    off = cert - base + 8
    return struct.unpack_from("<I", xbe, off)[0] if 0 <= off <= len(xbe) - 4 else 0


def check_discs(files, discs):
    """Every ready game in the kit needs its own disc among the ones given (its default.xbe's title id), so that
    the content check compares the kit with every ready game's code and files."""
    have = set()
    for d in discs:
        if any(rel == "default.xbe" for rel, _ in d.files):
            have.add(title_id(d.read("default.xbe")))
    for path, rel in files:
        parts = rel.replace(os.sep, "/").split("/")
        if parts[-1] == "game.json" and "games" in parts:
            with open(path) as f:
                info = json.load(f)
            if info.get("ready") and int(info["xbe"]["title_id"], 16) not in have:
                bad("no disc given for the ready game %s (title %s)" % (info.get("id"), info["xbe"]["title_id"][2:]))


def check_content(files, discs):
    sizes = {}
    windows = []
    code_kb = 0
    disc_files = 0
    for disc in discs:
        disc_files += len(disc.files)
        for rel, size in disc.files:
            if size >= MIN_FILE:
                h = hashlib.sha1()
                for block in disc.chunks(rel):
                    h.update(block)
                sizes.setdefault(size, set()).add(h.hexdigest())
        code = code_of(disc.read("default.xbe"))
        windows += code_windows(code)
        code_kb += len(code) // 1024
    names = re.compile(rb"sub_[0-9A-F]{8}")
    home = os.path.expanduser("~").encode()
    for path, rel in files:
        with open(path, "rb") as f:
            data = f.read()
        if len(data) >= MIN_FILE and hashlib.sha1(data).hexdigest() in sizes.get(len(data), ()):
            bad("a file of the disc: " + rel)
        hits = sum(1 for w in windows if w in data)
        if hits >= MIN_WINDOW_HITS:
            bad("%d code windows of default.xbe in %s" % (hits, rel))
        found = len(set(names.findall(data)))
        if found > LIFTED_NAMES_LIMIT:
            bad("%d lifted function names in %s" % (found, rel))
        if home != b"/" and home in data:
            bad("the builder's home folder path in " + rel)
    print("checked %d files against %d disc files and %d code windows (%d KB of executable sections)" %
          (len(files), disc_files, len(windows), code_kb))


def main(argv):
    if len(argv) < 3:
        sys.exit(__doc__)
    top, discs = argv[1], [Disc(d) for d in argv[2:]]
    files = list(dmg_files(top))
    check_names(files, discs)
    check_kit_layout(files)
    check_discs(files, discs)
    check_content(files, discs)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
