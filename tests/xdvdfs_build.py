# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Builds tiny synthetic XDVDFS images for the tests. No game data.

A tree is a nested dict: {"name": bytes (a file) or dict (a folder)}. Names are not checked, so a test can put
"..", "a/b" or "" in a table. build() returns (image bytes, Info); Info tells where things are, so a test can patch them.
"""
import hashlib
import json
import struct

SECTOR = 2048
MAGIC = b"MICROSOFT*XBOX*MEDIA"


class Info:
    def __init__(self):
        self.dir_sector = {}   # "" for the root, "DIR/SUB" for others -> first sector of its table
        self.entry_pos = {}    # path -> byte offset (in the logical image) of that entry's record
        self.file_sector = {}  # path -> first sector
        self.root_sector = 0


def _entry_len(name):
    return (14 + len(name) + 3) & ~3


def _balanced(lo, hi, out):
    """Index of the subtree root over names[lo:hi]; out[i] = (left, right) as indexes or None."""
    if lo >= hi:
        return None
    mid = (lo + hi) // 2
    out[mid] = (_balanced(lo, mid, out), _balanced(mid + 1, hi, out))
    return mid


def build(tree, volume_sector=32):
    info = Info()
    nxt = [volume_sector + 1]
    placed = {}  # id(node dict) -> (sector, size)

    def table_size(node):
        total = sum(_entry_len(n if isinstance(n, bytes) else n.encode("latin-1")) for n in node)
        return (total + SECTOR - 1) // SECTOR * SECTOR if node else 0

    def alloc(node, path):
        size = table_size(node)
        sector = nxt[0] if size else 0
        nxt[0] += size // SECTOR
        placed[path] = (sector, size)
        info.dir_sector[path] = sector
        for name, child in sorted(node.items()):
            p = (path + "/" + name) if path else name
            if isinstance(child, dict):
                alloc(child, p)
            else:
                n = (len(child) + SECTOR - 1) // SECTOR
                placed[p] = (nxt[0] if child else 0, len(child))
                info.file_sector[p] = placed[p][0]
                nxt[0] += n

    alloc(tree, "")
    info.root_sector = placed[""][0]
    image = bytearray(nxt[0] * SECTOR)

    def write_table(node, path):
        sector, size = placed[path]
        names = sorted(node)
        if not names:
            return
        links = {}
        top = _balanced(0, len(names), links)
        order, todo = [], [top]  # pre-order: the tree's root is the first record, as on a real disc
        while todo:
            i = todo.pop()
            order.append(i)
            todo.extend(c for c in reversed(links[i]) if c is not None)
        offs, pos = {}, 0
        for i in order:
            offs[i] = pos
            pos += _entry_len(names[i].encode("latin-1"))
        table = bytearray(b"\xff" * size)
        for i in order:
            n = names[i]
            child = node[n]
            p = (path + "/" + n) if path else n
            l, r = links[i]
            left = offs[l] // 4 if l is not None else 0
            right = offs[r] // 4 if r is not None else 0
            csec, csize = placed[p]
            attr = 0x10 if isinstance(child, dict) else 0x20
            raw = n.encode("latin-1")
            rec = struct.pack("<HHIIBB", left, right, csec, csize, attr, len(raw)) + raw
            rec += b"\xff" * (_entry_len(raw) - len(rec))
            table[offs[i]:offs[i] + len(rec)] = rec
            info.entry_pos[p] = sector * SECTOR + offs[i]
            if isinstance(child, dict):
                write_table(child, p)
            elif child:
                image[csec * SECTOR:csec * SECTOR + len(child)] = child
        image[sector * SECTOR:sector * SECTOR + size] = table

    write_table(tree, "")
    vol = bytearray(SECTOR)
    vol[0:20] = MAGIC
    struct.pack_into("<II", vol, 20, info.root_sector, placed[""][1])
    vol[0x7EC:0x7EC + 20] = MAGIC
    image[volume_sector * SECTOR:(volume_sector + 1) * SECTOR] = vol
    return bytes(image), info


def to_raw(logical, mode=1):
    """Wrap 2048-byte sectors as 2352-byte raw CD sectors: mode 1 (data at +16) or mode 2 form 1 (data at +24)."""
    out = bytearray()
    sync = b"\x00" + b"\xff" * 10 + b"\x00"
    for i in range(0, len(logical), SECTOR):
        out += sync + b"\x00\x02\x00" + bytes([mode])
        if mode == 2:
            out += b"\x00\x00\x08\x00" * 2
        out += logical[i:i + SECTOR]
        out += b"\x00" * (2352 - len(out) % 2352 if len(out) % 2352 else 0)
    return bytes(out)


def write_image(path, logical, partition=0):
    """Write the image at byte offset `partition` (sparse: the gap is not stored)."""
    with open(path, "wb") as f:
        if partition:
            f.seek(partition)
        f.write(logical)


def _section_digest(data):
    return hashlib.sha1(struct.pack("<I", len(data)) + data).hexdigest()


def fake_xbe(title_id, sections):
    """Build an XBE with synthetic sections and optional stored digest overrides (hex)."""
    base, cert, table = 0x10000, 0x200, 0x300
    image = bytearray(table + 56 * len(sections))
    image[:4] = b"XBEH"
    struct.pack_into("<I", image, 0x104, base)
    struct.pack_into("<III", image, 0x118, base + cert, len(sections), base + table)
    struct.pack_into("<I", image, cert + 8, title_id)
    for index, (name, data, digest) in enumerate(sections):
        offset = table + 56 * index
        name_addr = base + len(image)
        image.extend(name.encode("ascii") + b"\0")
        struct.pack_into("<III", image, offset + 12, len(image), len(data), name_addr)
        image[offset + 36:offset + 56] = bytes.fromhex(digest if digest is not None else _section_digest(data))
        image.extend(data)
    return bytes(image)


def write_game(games_dir, game, title_id, sections):
    """Write a synthetic game manifest with digests computed from its section data."""
    game = dict(game, xbe={
        "title_id": f"0x{title_id:08X}",
        "sections": [[name, len(data), _section_digest(data)] for name, data, _ in sections],
    })
    path = games_dir / game["id"] / "game.json"
    path.parent.mkdir(parents=True)
    path.write_text(json.dumps(game), encoding="utf-8")
    return game
