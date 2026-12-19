# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Read-only reader for Xbox XDVDFS (XISO) disc images. Python 3.9 standard library only.

    with open_disc("game.iso") as disc:          # .iso/.xiso, .bin (2048 or 2352 byte sectors) or .cue
        for e in disc.walk(): ...                # Entry(path, size, is_dir), parents before children
        data = disc.read_file("default.xbe")     # bytes
        for chunk in disc.iter_file("x/y.bin"): ...

The format, in short:
- Sectors are 2048 bytes. The volume sits at one of four partition offsets (0, 0x18300000, 0x0FD90000, 0x02080000);
  its descriptor is at sector 32 of the partition and starts with the 20 bytes "MICROSOFT*XBOX*MEDIA". It holds the
  root directory's sector (u32 at +20) and size (u32 at +24).
- A directory is a table of records, each: left u16, right u16 (offsets in 4-byte units from the table start, 0 = none,
  together a binary search tree), start sector u32, size u32, attributes u8 (0x10 = folder), name length u8, name.
  Records are padded to 4 bytes; unused table space is 0xFF.
- Raw 2352-byte CD images: 12 sync bytes, a 4-byte header with the mode, and the 2048 data bytes at +16 (mode 1) or +24
  (mode 2 form 1).

Anything wrong (a bad offset, a name that could escape the target folder, a loop, a short read) raises DiscError with a
plain message. The reader checks every offset and size against its table and the image size, and never writes.
"""
import collections
import os
import re
import struct

SECTOR = 2048
RAW_SECTOR = 2352
MAGIC = b"MICROSOFT*XBOX*MEDIA"
PARTITION_OFFSETS = (0, 0x18300000, 0x0FD90000, 0x02080000)
MAX_DEPTH = 32
MAX_ENTRIES = 100000
MAX_TABLE = 16 * 1024 * 1024
_SYNC = b"\x00" + b"\xff" * 10 + b"\x00"

Entry = collections.namedtuple("Entry", "path size is_dir start")  # start: byte offset in the image (0 for folders)


class DiscError(Exception):
    """The image cannot be read as an Xbox disc. `not_xdvdfs` is True when it is simply not an XDVDFS image."""

    def __init__(self, message, not_xdvdfs=False):
        Exception.__init__(self, message)
        self.not_xdvdfs = not_xdvdfs


class _Source:
    """The image as a flat run of 2048-byte logical sectors, whatever the file's own sector size."""

    def __init__(self, path):
        try:
            self._f = open(path, "rb", buffering=0)  # unbuffered: a file that shrinks is seen at once
            self.source_size = os.fstat(self._f.fileno()).st_size
            head = self._f.read(16)
        except OSError as e:
            raise DiscError("The image could not be opened: %s." % (e.strerror or "read error"))
        self._data_at = None  # None: plain 2048 sectors
        if head[:12] == _SYNC:
            if head[15] == 1:
                self._data_at = 16
            elif head[15] == 2:
                self._data_at = 24
            else:
                self._f.close()
                raise DiscError("This is a raw disc image in a sector mode that is not supported.", not_xdvdfs=True)
            self.size = (self.source_size // RAW_SECTOR) * SECTOR
        else:
            self.size = self.source_size

    def close(self):
        self._f.close()

    def read_at(self, off, n):
        """Exactly n bytes at logical offset off, or DiscError."""
        if n < 0 or off < 0 or off + n > self.size:
            raise DiscError("The image ends too early (it may be incomplete or damaged).")
        try:
            if self._data_at is None:
                self._f.seek(off)
                data = self._f.read(n)
            else:
                parts, left = [], n
                while left > 0:
                    sec, inner = divmod(off, SECTOR)
                    take = min(left, SECTOR - inner)
                    self._f.seek(sec * RAW_SECTOR + self._data_at + inner)
                    parts.append(self._f.read(take))
                    off += take
                    left -= take
                data = b"".join(parts)
        except OSError as e:
            raise DiscError("The image could not be read: %s." % (e.strerror or "read error"))
        if len(data) != n:
            raise DiscError("The image ends too early (it may be incomplete or damaged).")
        return data


def _resolve_cue(cue):
    try:
        with open(cue, "r", encoding="utf-8", errors="replace") as f:
            text = f.read(1 << 20)
    except OSError as e:
        raise DiscError("The .cue file could not be read: %s." % (e.strerror or "read error"))
    m = re.search(r'^\s*FILE\s+(?:"([^"]+)"|(\S+))', text, re.I | re.M)
    if not m:
        raise DiscError("The .cue file names no data file (no FILE line).")
    name = m.group(1) or m.group(2)
    if "/" in name or "\\" in name or name in ("", ".", ".."):
        raise DiscError("The .cue file points outside its own folder; keep the .bin beside it.")
    target = os.path.join(os.path.dirname(os.path.abspath(cue)), name)
    if not os.path.isfile(target):
        raise DiscError("The .cue file names %s, which is not beside it." % name)
    return target


def open_disc(path):
    """Open an image (.iso/.xiso/.bin) or a .cue and find its XDVDFS volume."""
    path = os.fspath(path)
    if path.lower().endswith(".cue"):
        path = _resolve_cue(path)
    src = _Source(path)
    try:
        return Disc(src)
    except BaseException:
        src.close()
        raise


def _check_name(raw):
    if not raw or raw in (b".", b"..") or b"/" in raw or b"\\" in raw or b"\0" in raw \
            or any(c < 0x20 for c in raw):
        raise DiscError("The disc has a file name that is not allowed (%r)." % raw.decode("latin-1")[:40])
    return raw.decode("latin-1")


class Disc:
    def __init__(self, src):
        self._src = src
        self.source_size = src.source_size
        self._walked = None
        self._index = None
        self.partition_offset = None
        root = None
        for off in PARTITION_OFFSETS:
            at = off + 32 * SECTOR
            if at + SECTOR > src.size:
                continue
            vol = src.read_at(at, 28)
            if vol[:20] == MAGIC:
                self.partition_offset = off
                root = struct.unpack_from("<II", vol, 20)
                break
        if root is None:
            raise DiscError("This is not an Xbox disc image (no XDVDFS volume was found).", not_xdvdfs=True)
        self._root = root

    def close(self):
        self._src.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    @property
    def size(self):
        return self._src.size

    def _extent(self, sector, size, what):
        start = self.partition_offset + sector * SECTOR
        if size and start + size > self._src.size:
            raise DiscError("The disc says %s is outside the image (the image may be incomplete or damaged)." % what)
        return start

    def _table(self, sector, size, path):
        if size > MAX_TABLE:
            raise DiscError("A folder table on the disc is too large (damaged image?).")
        start = self._extent(sector, size, "the folder '%s'" % (path or "/"))
        return self._src.read_at(start, size)

    def walk(self):
        """Every file and folder as Entry(path, size, is_dir), parents before children. Paths use '/'."""
        if self._walked is not None:
            return self._walked
        out = []
        seen_paths = set()
        seen_tables = set()
        stack = [(self._root[0], self._root[1], "", 0)]
        while stack:
            sector, size, path, depth = stack.pop()
            if depth > MAX_DEPTH:
                raise DiscError("The folders on the disc are nested too deeply (damaged image?).")
            if size == 0 or sector == 0:
                continue
            if sector in seen_tables:
                raise DiscError("The folder structure on the disc loops back on itself (damaged image?).")
            seen_tables.add(sector)
            table = self._table(sector, size, path)
            if table[:4] == b"\xff\xff\xff\xff":
                continue
            children = []
            nodes, seen_nodes = [0], set()
            while nodes:
                off = nodes.pop()
                if off in seen_nodes:
                    raise DiscError("A folder table on the disc loops back on itself (damaged image?).")
                seen_nodes.add(off)
                if off + 14 > size:
                    raise DiscError("A folder table on the disc points outside itself (damaged image?).")
                left, right, fsec, fsize, attr, nlen = struct.unpack_from("<HHIIBB", table, off)
                if off + 14 + nlen > size:
                    raise DiscError("A folder table on the disc has a name that runs past its end.")
                name = _check_name(table[off + 14:off + 14 + nlen])
                sub = (path + "/" + name) if path else name
                key = sub.lower()
                if key in seen_paths:
                    raise DiscError("The disc lists '%s' twice." % sub)
                seen_paths.add(key)
                if len(seen_paths) > MAX_ENTRIES:
                    raise DiscError("The disc lists too many files (damaged image?).")
                is_dir = bool(attr & 0x10)
                if not is_dir and fsize:
                    self._extent(fsec, fsize, "the file '%s'" % sub)
                start = 0 if is_dir else self.partition_offset + fsec * SECTOR
                children.append((Entry(sub, 0 if is_dir else fsize, is_dir, start), fsec, fsize))
                for ptr in (left, right):
                    if ptr:
                        nodes.append(ptr * 4)
            children.sort(key=lambda c: c[0].path.lower())
            for entry, fsec, fsize in children:
                out.append(entry)
                if entry.is_dir:
                    stack.append((fsec, fsize, entry.path, depth + 1))
        # one stable order: by lower-case path, so a folder comes before its contents
        out.sort(key=lambda e: e.path.lower())
        self._walked = out
        return out

    def _locate(self, path):
        """(start byte, size) of a file; DiscError if it is missing or a folder."""
        if self._index is None:
            self._index = {e.path.lower(): e for e in self.walk()}
        key = "/".join(p for p in path.replace("\\", "/").split("/") if p).lower()
        hit = self._index.get(key)
        if hit is None or hit.is_dir:
            raise DiscError("The disc has no file '%s'." % path)
        return hit.start, hit.size

    def iter_file(self, path, chunk=1 << 20):
        """Yield the file's bytes in pieces of at most `chunk`."""
        start, size = self._locate(path)
        done = 0
        while done < size:
            n = min(chunk, size - done)
            yield self._src.read_at(start + done, n)
            done += n

    def read_file(self, path):
        """The whole file as bytes (use iter_file for big ones)."""
        return b"".join(self.iter_file(path))
