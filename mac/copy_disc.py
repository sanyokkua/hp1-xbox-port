#!/usr/bin/python3 -IB
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""The installer's copy step: the player's disc image or folder into the game folder.

    /usr/bin/python3 -IB copy_disc.py [--game <id>] <source> <dest dir>

<source> is a disc image (.iso, .xiso, .bin, .cue; read with xdvdfs.py) or a folder of the game's files. Everything is
copied into <dest>.part first (files are streamed in 1 MiB chunks), then moved into <dest>:
- <dest> does not exist: <.part> is renamed to <dest>.
- <dest> exists: the disc's files replace their old copies and nothing else in <dest> is touched. The player's saves are
  in UDATA/ and TDATA/: a file there that already exists is never replaced.
Output on stdout: `PROGRESS <0-100> <text>` lines; on failure one `ERROR <plain message>` line, <dest>.part removed and
exit 1. Exit 0 on success. The disc itself is checked by the probe (installer/probe.py), not here.
--game <id>: only the top-level files and folders in the `copy` list of games/<id>/game.json are copied (names matched
without case; each must be there). With `"copy_rest": true` in game.json the rest of the disc root is copied as well
(for a game that keeps loose files at the root). The Xbox's own update files (update.xbe, dashupdate.xbe,
$SystemUpdate) are never copied with --game.
"""
import errno
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
import xbe_check  # noqa: E402
import xdvdfs  # noqa: E402

CHUNK = 1 << 20
SAVE_DIRS = ("udata", "tdata")
XBOX_UPDATE = ("update.xbe", "dashupdate.xbe", "$systemupdate")


class CopyError(Exception):
    pass


def clean(text):
    """Text for a protocol line: control characters (below 0x20, and DEL) are dropped, so a crafted file name cannot
    end the line and start another (CREATED ...)."""
    return "".join(c for c in str(text) if c >= " " and c != "\x7f")


def say(kind, text):
    print("%s %s" % (kind, clean(text)), flush=True)


class Progress:
    def __init__(self, total):
        self.total, self.done, self.last = max(total, 1), 0, -1

    def add(self, n, text):
        self.done += n
        pct = min(self.done * 99 // self.total, 99)  # 100 is printed once, at the end
        if pct != self.last:
            self.last = pct
            say("PROGRESS", "%d %s" % (pct, text))


def _target(root, rel):
    out = os.path.join(root, *rel.split("/"))
    if os.path.commonpath([root, out]) != root:  # the reader already refuses such names; keep this as a second guard
        raise CopyError("A file name would leave the target folder: %s." % rel)
    return out


def _list_folder(src):
    """(dirs, files as (rel, size)) of a folder; a symbolic link anywhere is an error."""
    dirs, files = [], []
    for root, dnames, fnames in os.walk(src):
        for n in dnames + fnames:
            full = os.path.join(root, n)
            if os.path.islink(full):
                raise CopyError("The folder holds a symbolic link (%s). Copy the real files into the folder and try again."
                                % n)
        for n in dnames + fnames:
            if clean(n) != n:
                raise CopyError("The folder holds a file with an unusable name (%s). Copy the real game files and try again."
                                % clean(n))
        rel_root = os.path.relpath(root, src)
        prefix = "" if rel_root == "." else rel_root.replace(os.sep, "/") + "/"
        dirs += [prefix + d for d in dnames]
        files += [(prefix + f, os.path.getsize(os.path.join(root, f))) for f in fnames]
    return dirs, files


def _stream_out(chunks, out_path, size, progress, text):
    written = 0
    with open(out_path, "wb") as out:
        for chunk in chunks:
            out.write(chunk)
            written += len(chunk)
            progress.add(len(chunk), text)
    if written != size:
        raise CopyError("A file was copied short (%s). Try again." % os.path.basename(out_path))


def _folder_chunks(path):
    with open(path, "rb") as f:
        while True:
            b = f.read(CHUNK)
            if not b:
                return
            yield b


def _only(dirs, files, names, rest=False):
    """Keep the entries under the top-level `names` (case ignored); every name must be on the source. With `rest`,
    keep every top-level entry but the Xbox's update files."""
    top = lambda rel: rel.split("/")[0].lower()  # noqa: E731
    found = {top(d) for d in dirs} | {top(f) for f, _ in files}
    missing = [n for n in names if n.lower() not in found]
    if missing:
        raise CopyError("The disc has no %s. Check that the whole disc was copied." % ", ".join(missing))
    keep = (lambda t: t not in XBOX_UPDATE) if rest else (lambda t: t in {n.lower() for n in names})  # noqa: E731
    return [d for d in dirs if keep(top(d))], [(f, n) for f, n in files if keep(top(f))]


def game_copy_list(game_id):
    """(the `copy` list of games/<id>/game.json, its `copy_rest` switch)."""
    for game in xbe_check.load_games():
        if game["id"] == game_id:
            return game["copy"], bool(game.get("copy_rest", False))
    raise CopyError("This installer does not know the game %s." % game_id)


def copy_into(source, part, progress_cb=None, only=None):
    """Fill the folder `part` from the image or folder `source`; `only` is (names, rest) as _only takes them."""
    disc = None
    if os.path.isdir(source):
        dirs, files = _list_folder(source)
        chunks = lambda rel: _folder_chunks(os.path.join(source, *rel.split("/")))  # noqa: E731
    else:
        disc = xdvdfs.open_disc(source)
        entries = disc.walk()  # checks every offset and size before anything is written
        dirs = [e.path for e in entries if e.is_dir]
        files = [(e.path, e.size) for e in entries if not e.is_dir]
        chunks = lambda rel: disc.iter_file(rel, CHUNK)  # noqa: E731
    try:
        if only is not None:
            dirs, files = _only(dirs, files, *only)
        progress = Progress(sum(s for _, s in files))
        os.makedirs(part)
        for d in dirs:
            os.makedirs(_target(part, d), exist_ok=True)
        for rel, size in files:
            out = _target(part, rel)
            os.makedirs(os.path.dirname(out), exist_ok=True)
            _stream_out(chunks(rel), out, size, progress, rel)
            if size == 0:
                progress.add(0, rel)
    finally:
        if disc:
            disc.close()


def merge(part, dest):
    """Move the files of `part` into the existing `dest`; keep everything else, and never replace a save."""
    for root, dnames, fnames in os.walk(part):
        rel_root = os.path.relpath(root, part)
        target_root = dest if rel_root == "." else os.path.join(dest, rel_root)
        if os.path.lexists(target_root) and not os.path.isdir(target_root):
            raise CopyError("%s exists but is not a folder." % rel_root)
        os.makedirs(target_root, exist_ok=True)
        saves = rel_root.split(os.sep)[0].lower() in SAVE_DIRS
        for f in fnames:
            to = os.path.join(target_root, f)
            if saves and os.path.lexists(to):
                continue
            if os.path.isdir(to) and not os.path.islink(to):
                raise CopyError("%s is a folder here, but the disc has a file of that name." % f)
            os.replace(os.path.join(root, f), to)


def run(source, dest, only=None):
    dest = os.path.abspath(dest.rstrip("/") or "/")
    part = dest + ".part"
    if os.path.lexists(dest) and not os.path.isdir(dest):
        raise CopyError("The game folder path is taken by a file. Remove it or choose another place.")
    if os.path.lexists(part):
        shutil.rmtree(part) if os.path.isdir(part) and not os.path.islink(part) else os.remove(part)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    try:
        copy_into(source, part, only=only)
        print("PROGRESS 99 Moving the files into place", flush=True)
        if os.path.lexists(dest):
            merge(part, dest)
            shutil.rmtree(part)
        else:
            os.rename(part, dest)
    except BaseException:
        shutil.rmtree(part, ignore_errors=True)
        raise
    print("PROGRESS 100 Done", flush=True)


def main(argv):
    game = None
    if len(argv) == 5 and argv[1] == "--game":
        game, argv = argv[2], argv[:1] + argv[3:]
    if len(argv) != 3:
        print("ERROR Usage: copy_disc.py [--game <id>] <disc image or folder> <game folder>", flush=True)
        return 1
    try:
        only = None if game is None else game_copy_list(game)
        if not os.path.exists(argv[1]):
            raise CopyError("The disc image or folder could not be found.")
        run(argv[1], argv[2], only)
    except (CopyError, xdvdfs.DiscError) as e:
        say("ERROR", e)
        return 1
    except OSError as e:
        if e.errno == errno.ENOSPC:
            print("ERROR There is not enough free space to copy the game. Free some space and try again.", flush=True)
        else:
            say("ERROR", "The files could not be copied: %s." % (e.strerror or "read or write error"))
        return 1
    except Exception as e:  # never leave the installer without a plain line
        print("ERROR The copy failed unexpectedly (%s)." % type(e).__name__, flush=True)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
