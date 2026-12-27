#!/usr/bin/python3 -IB
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""The installer's copy step: the player's disc image or folder into the game folder.

    /usr/bin/python3 -IB copy_disc.py [--game <id>] <source> <dest dir>
    /usr/bin/python3 -IB copy_disc.py --recover <game folder>             finish or undo a merge that was killed
    /usr/bin/python3 -IB copy_disc.py [--game <id>] --check <game folder>    is everything in the `copy` list there?
    /usr/bin/python3 -IB copy_disc.py --game <id> --list <source>         prints games/<id>/files.json for this disc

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
games/<id>/files.json, when a game has it, is {"<path on the disc>": "<SHA-256>"} of every file that is copied. A file of it that is
missing or different stops the copy and fails --check; files it does not name are left alone
(so leave out a program that exists in several accepted versions: the probe checks it).
"""
import errno
import glob
import hashlib
import json
import os
import shutil
import signal
import sys

sys.path.insert(0, os.path.dirname(os.path.realpath(__file__)))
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


def _stream_out(chunks, out_path, size, progress, text, sha256=None):
    """sha256: what the file must be, None when that is not known."""
    written, seen = 0, hashlib.sha256()
    with open(out_path, "wb") as out:
        for chunk in chunks:
            out.write(chunk)
            if sha256:
                seen.update(chunk)
            written += len(chunk)
            progress.add(len(chunk), text)
    if written != size:
        raise CopyError("A file was copied short (%s). Try again." % os.path.basename(out_path))
    if sha256 and seen.hexdigest() != sha256:
        raise CopyError("%s is damaged or was changed: it is not the file of the original disc. Use an unchanged copy of your disc." % text)


def _folder_chunks(path):
    with open(path, "rb") as f:
        while True:
            b = f.read(CHUNK)
            if not b:
                return
            yield b


def _sha256(chunks):
    seen = hashlib.sha256()
    for chunk in chunks:
        seen.update(chunk)
    return seen.hexdigest()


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


def games():
    """{id: game.json} of the games/ folder next to this file's folder (repo: mac/ + games/; kit: kit/mac/ + kit/games/)."""
    out = {}
    for path in glob.glob(os.path.join(os.path.dirname(os.path.realpath(__file__)), "..", "games", "*", "game.json")):
        with open(path, encoding="utf-8") as f:
            game = json.load(f)
        out[game["id"]] = game
    return out


def game_copy_list(game_id):
    """(the `copy` list of games/<id>/game.json, its `copy_rest` switch)."""
    game = games().get(game_id)
    if game is None:
        raise CopyError("This installer does not know the game %s." % game_id)
    return game["copy"], bool(game.get("copy_rest", False))


def known_files(game_id):
    """{path in lower case: (path, SHA-256)} of games/<id>/files.json, or {} when the game has none."""
    path = os.path.join(os.path.dirname(os.path.realpath(__file__)), "..", "games", game_id, "files.json")
    if not os.path.exists(path):
        return {}
    with open(path, encoding="utf-8") as f:
        return {rel.lower(): (rel, sha256) for rel, sha256 in json.load(f).items()}


def _none_missing(known, files, where):
    there = {rel.lower() for rel, _ in files}
    missing = [rel for low, (rel, _) in known.items() if low not in there]
    if missing:
        more = " and %d more" % (len(missing) - 3) if len(missing) > 3 else ""
        raise CopyError("%s has no %s%s." % (where, ", ".join(missing[:3]), more))


def check_files(dest, known):
    """Every file of `known` must be in the game folder `dest`, unchanged."""
    advice = " Close this window and open the installer again, choose Remove (your saves are kept), then install from your disc image."
    files = [(rel, size) for rel, size in _walk_files(dest) if rel.lower() in known]
    try:
        _none_missing(known, files, "The game folder %s" % dest)
    except CopyError as e:
        raise CopyError(str(e) + advice)
    progress = Progress(sum(size for _, size in files))
    for rel, _ in files:
        def chunks():
            for chunk in _folder_chunks(os.path.join(dest, *rel.split("/"))):
                yield chunk
                progress.add(len(chunk), "Checking " + rel)
        if _sha256(chunks()) != known[rel.lower()][1]:
            raise CopyError("%s in the game folder is damaged or was changed.%s" % (rel, advice))


def _walk_files(root):
    for folder, _, names in os.walk(root):
        for name in names:
            path = os.path.join(folder, name)
            if os.path.isfile(path):
                yield os.path.relpath(path, root).replace(os.sep, "/"), os.path.getsize(path)


def check_installed(dest, names):
    """Everything the copy would bring (`names`: a game's `copy` list) must be in the game folder `dest`. For a build
    from the installed files: default.xbe alone does not make a whole game. An emptied folder counts as missing; single files in it are not checked."""
    def holds_a_file(path):
        return not os.path.isdir(path) or any(f != ".DS_Store" and os.path.isfile(os.path.join(folder, f))
                                              for folder, _, files in os.walk(path) for f in files)

    there = {n.lower() for n in os.listdir(dest) if holds_a_file(os.path.join(dest, n))}
    missing = [n for n in names if n.lower() not in there]
    if missing:
        raise CopyError("The game folder %s has no %s. Close this window and open the installer again, choose Remove (your "
                        "saves are kept), then install from your disc image." % (dest, ", ".join(missing)))


def copy_into(source, part, progress_cb=None, only=None, known=None):
    """Fill the folder `part` from the image or folder `source`; `only` is (names, rest) as _only takes them, `known` as
    known_files() gives it. part=None copies nothing. Returns {path: SHA-256} when part is None."""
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
        if part is None:
            return {rel: _sha256(chunks(rel)) for rel, _ in sorted(files)}
        known = known or {}
        _none_missing(known, files, "The disc")
        progress = Progress(sum(s for _, s in files))
        os.makedirs(part)
        for d in dirs:
            os.makedirs(_target(part, d), exist_ok=True)
        for rel, size in files:
            out = _target(part, rel)
            os.makedirs(os.path.dirname(out), exist_ok=True)
            _stream_out(chunks(rel), out, size, progress, rel, known.get(rel.lower(), (rel, None))[1])
            if size == 0:
                progress.add(0, rel)
    finally:
        if disc:
            disc.close()


def _remove(path):
    if os.path.isdir(path) and not os.path.islink(path):
        shutil.rmtree(path)
    elif os.path.lexists(path):
        os.remove(path)


def _inside(dest, rel):
    """True when the folder of <dest>/<rel> is in the game folder, not somewhere else through a link."""
    root, parent = os.path.realpath(dest), os.path.realpath(os.path.dirname(os.path.join(dest, rel)))
    return parent == root or parent.startswith(root + os.sep)


def _ours(path):
    """merge()'s record is a plain file; a folder or a link of that name is somebody else's."""
    return os.path.isfile(path) and not os.path.islink(path)


def _damaged(dest):
    return CopyError("The record of an earlier copy that was cut short is damaged. Move %s.merge-log and %s.merge-old to "
                     "another folder, then try again." % (dest, dest))


def _journal(dest):
    """The steps of <dest>.merge-log. Each is checked before any is undone: a kind merge() writes and a path inside
    the game folder, not through a link. A line cut short is left out; recover() puts its file back."""
    log, steps = dest + ".merge-log", []
    try:
        with open(log, encoding="utf-8") as f:
            for line in f:
                if not line.endswith("\n"):
                    continue
                kind, rel = json.loads(line)
                if (kind not in ("made", "created", "replaced") or os.path.isabs(rel) or ".." in rel.split("/")
                        or not _inside(dest, rel)):
                    raise ValueError(line)
                steps.append((kind, rel))
    except (ValueError, TypeError, AttributeError):
        raise _damaged(dest)
    return steps


def recover(dest):
    """Finish what a merge into `dest` cut short (killed outright, so its own cleanup never ran).
    <dest>.merge-done: the merge was committed, only its replaced files were still being deleted: delete them.
    Else <dest>.merge-log (one JSON line a step, written before the step): undo the steps, newest first, so the game
    folder is as it was before that merge; when that folder is gone (Remove), its replaced files go too.
    With neither there was no merge: a folder called <dest>.merge-old is not ours (see _ours)."""
    old, log, done = dest + ".merge-old", dest + ".merge-log", dest + ".merge-done"
    if not _ours(done) and not _ours(log):
        return
    if not _ours(done) and os.path.isdir(dest):
        for kind, rel in reversed(_journal(dest)):
            to = os.path.join(dest, rel)
            if kind == "created" and os.path.lexists(to):
                os.remove(to)
            elif kind == "replaced" and os.path.lexists(os.path.join(old, rel)):
                os.makedirs(os.path.dirname(to), exist_ok=True)      # Remove may have deleted it, around the saves
                os.replace(os.path.join(old, rel), to)
            elif kind == "made":
                try:
                    os.rmdir(to)
                except OSError:
                    pass
        # A file still in the backup has no whole line in the journal (its end was lost, as in a power cut): back too.
        for folder, _dirs, files in os.walk(old):
            for name in files:
                rel = os.path.relpath(os.path.join(folder, name), old)
                if not _inside(dest, rel):
                    raise _damaged(dest)
                os.makedirs(os.path.dirname(os.path.join(dest, rel)), exist_ok=True)
                os.replace(os.path.join(old, rel), os.path.join(dest, rel))
    for path in (old, log, done):
        if path == old or _ours(path):
            _remove(path)


def merge(part, dest):
    """Move the files of `part` into the existing `dest`; keep everything else, and never replace a save.
    A file it replaces waits in <dest>.merge-old, and each step is logged in <dest>.merge-log before it is taken (each
    is one rename on the same volume): a merge that fails or is stopped (SIGTERM, see stop_on_term) is undone at once,
    one killed outright is undone by the next run (recover). Once every new file is in place the merge is committed
    (<dest>.merge-done) and the replaced files are deleted with SIGTERM held back: a Stop then no longer undoes it."""
    recover(dest)
    old, log_path, done = dest + ".merge-old", dest + ".merge-log", dest + ".merge-done"
    for path in (old, log_path, done):
        if os.path.lexists(path):
            raise CopyError("%s is in the way. Move it to another folder, then try again." % path)
    log = open(log_path, "w", encoding="utf-8", buffering=1)     # line-buffered: each step is written before it runs

    def step(kind, path):
        log.write(json.dumps([kind, os.path.relpath(path, dest)]) + "\n")

    try:
        for root, dnames, fnames in os.walk(part):
            rel_root = os.path.relpath(root, part)
            target_root = dest if rel_root == "." else os.path.join(dest, rel_root)
            if os.path.lexists(target_root) and not os.path.isdir(target_root):
                raise CopyError("%s exists but is not a folder." % rel_root)
            if not os.path.isdir(target_root):
                step("made", target_root)
                os.mkdir(target_root)
            saves = rel_root.split(os.sep)[0].lower() in SAVE_DIRS
            for f in fnames:
                to = os.path.join(target_root, f)
                if saves and os.path.lexists(to):
                    continue
                if os.path.isdir(to) and not os.path.islink(to):
                    raise CopyError("%s is a folder here, but the disc has a file of that name." % f)
                if os.path.lexists(to):
                    keep = os.path.join(old, os.path.relpath(to, dest))
                    os.makedirs(os.path.dirname(keep), exist_ok=True)
                    step("replaced", to)
                    os.replace(to, keep)
                else:
                    step("created", to)
                os.replace(os.path.join(root, f), to)
        log.close()
    except BaseException:
        log.close()
        recover(dest)
        raise
    held = signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGTERM})
    try:
        open(done, "w").close()
        for path in (old, log_path, done):
            _remove(path)
    finally:
        signal.pthread_sigmask(signal.SIG_SETMASK, held)


def stop_on_term():
    """The installer's Stop (SIGTERM to the group) ends the copy through KeyboardInterrupt, so the cleanup in run()
    and merge() runs."""
    def stop(signum, frame):
        signal.signal(signal.SIGTERM, signal.SIG_IGN)    # one Stop: the cleanup is not cut short by another
        raise KeyboardInterrupt
    signal.signal(signal.SIGTERM, stop)


def run(source, dest, only=None, known=None):
    dest = os.path.abspath(dest.rstrip("/") or "/")
    part = dest + ".part"
    if os.path.lexists(dest) and not os.path.isdir(dest):
        raise CopyError("The game folder path is taken by a file. Remove it or choose another place.")
    if os.path.lexists(part):
        shutil.rmtree(part) if os.path.isdir(part) and not os.path.islink(part) else os.remove(part)
    recover(dest)                   # a merge killed outright is undone (or, if it was committed, finished) first
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    try:
        copy_into(source, part, only=only, known=known)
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
        print("ERROR Usage: copy_disc.py [--game <id>] <disc image or folder> <game folder>, or --recover <game folder>, or [--game <id>] --check <game folder>, or --game <id> --list <disc image or folder>", flush=True)
        return 1
    if argv[1] == "--list" and game is not None:
        try:
            print(json.dumps(copy_into(argv[2], None, only=game_copy_list(game)), indent=0, sort_keys=True))
        except (CopyError, xdvdfs.DiscError, OSError) as e:
            say("ERROR", e)
            return 1
        return 0
    if argv[1] == "--recover":          # not stopped by SIGTERM: it is short, and can be run again
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
        try:
            recover(os.path.abspath(argv[2]))
        except CopyError as e:
            say("ERROR", e)
            return 1
        except OSError as e:
            say("ERROR", "An earlier copy that was cut short could not be undone: %s." % e.strerror)
            return 1
        return 0
    if argv[1] == "--check":
        try:
            ids = list(games())
            game = game or (ids[0] if len(ids) == 1 else None)
            if game is not None:
                check_installed(argv[2], game_copy_list(game)[0])
                known = known_files(game)
                if known:
                    check_files(argv[2], known)
        except CopyError as e:
            say("ERROR", e)
            return 1
        except OSError as e:
            say("ERROR", "The game folder could not be read: %s." % e.strerror)
            return 1
        return 0
    stop_on_term()
    try:
        only = None if game is None else game_copy_list(game)
        if not os.path.exists(argv[1]):
            raise CopyError("The disc image or folder could not be found.")
        run(argv[1], argv[2], only, None if game is None else known_files(game))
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
