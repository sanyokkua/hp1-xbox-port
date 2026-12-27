#!/usr/bin/python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Take the title picture out of an Xbox executable and save it as a PNG.

Usage: xbe_title_image.py <default.xbe> <out.png>

The picture is the first one in the section "$$XTIMAGE" (an XPR0 package, DXT1 only).
On an error: one line with the file and the reason, exit code 1, no output file.
"""
import os
import struct
import sys
import tempfile
import zlib

SECTION_NAME = b"$$XTIMAGE\0"
SECTION_HEADER_SIZE = 0x38
FORMAT_DXT1 = 0x0C


class BadInput(Exception):
    """The executable cannot give a picture; the text is the reason."""


def slice_of(data, start, size):
    """Return exactly `size` bytes at `start`, or fail."""
    if start < 0 or start + size > len(data):
        raise BadInput("data is too short")
    return data[start:start + size]


def u32(data, offset):
    return struct.unpack("<I", slice_of(data, offset, 4))[0]


def find_title_section(xbe):
    """Return the bytes of the title image section."""
    if xbe[:4] != b"XBEH":
        raise BadInput("not an Xbox executable (no XBEH)")
    base = u32(xbe, 0x104)
    count = u32(xbe, 0x11C)
    headers = u32(xbe, 0x120) - base
    for index in range(count):
        header = headers + index * SECTION_HEADER_SIZE
        name = u32(xbe, header + 0x14) - base
        if name >= 0 and xbe[name:name + len(SECTION_NAME)] == SECTION_NAME:
            return slice_of(xbe, u32(xbe, header + 0x0C), u32(xbe, header + 0x10))
    raise BadInput("no $$XTIMAGE section")


def first_picture(package):
    """Return (width, height, DXT1 blocks) of the first picture in an XPR0 package."""
    if package[:4] != b"XPR0":
        raise BadInput("title image is not an XPR0 package")
    pixels = u32(package, 0x08)
    format_word = u32(package, 0x18)
    colour_format = (format_word >> 8) & 0xFF
    if colour_format != FORMAT_DXT1:
        raise BadInput("unsupported colour format 0x%02X (only DXT1)" % colour_format)
    width = 1 << ((format_word >> 20) & 0xF)
    height = 1 << ((format_word >> 24) & 0xF)
    size = ((width + 3) // 4) * ((height + 3) // 4) * 8
    return width, height, slice_of(package, pixels, size)


def rgb565(value):
    """Widen a 16-bit colour to 8 bits for each channel."""
    return ((value >> 11) * 255 // 31, ((value >> 5) & 0x3F) * 255 // 63, (value & 0x1F) * 255 // 31)


def block_colours(first, second):
    """Return the four RGBA colours of one block."""
    a, b = rgb565(first), rgb565(second)
    if first > second:
        third = tuple((2 * x + y) // 3 for x, y in zip(a, b))
        fourth = bytes((*((x + 2 * y) // 3 for x, y in zip(a, b)), 255))
    else:
        third = tuple((x + y) // 2 for x, y in zip(a, b))
        fourth = bytes(4)  # transparent black
    return bytes((*a, 255)), bytes((*b, 255)), bytes((*third, 255)), fourth


def decode_dxt1(width, height, blocks):
    """Return the picture as a list of RGBA rows."""
    rows = [bytearray(width * 4) for _ in range(height)]
    across = (width + 3) // 4
    for number, (first, second, bits) in enumerate(struct.iter_unpack("<HHI", blocks)):
        left, top = number % across * 4, number // across * 4
        colours = block_colours(first, second)
        # A picture smaller than a block uses only part of it.
        for y in range(min(4, height - top)):
            for x in range(min(4, width - left)):
                start = (left + x) * 4
                rows[top + y][start:start + 4] = colours[(bits >> (2 * (4 * y + x))) & 3]
    return rows


def png_chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))


def encode_png(width, height, rows):
    """Return an 8-bit RGBA PNG, not interlaced."""
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    lines = b"".join(b"\0" + bytes(row) for row in rows)  # filter 0 on every line
    return (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header)
            + png_chunk(b"IDAT", zlib.compress(lines, 9)) + png_chunk(b"IEND", b""))


def write_whole_file(path, content):
    """Write through a temporary file, so a failure leaves no half output."""
    handle, temporary = tempfile.mkstemp(dir=os.path.dirname(path) or ".")
    try:
        with os.fdopen(handle, "wb") as stream:
            stream.write(content)
        os.chmod(temporary, 0o644)
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary):
            os.remove(temporary)


def main(arguments=None):
    arguments = sys.argv[1:] if arguments is None else arguments
    if len(arguments) != 2:
        print("xbe_title_image.py: wrong number of arguments; usage: <default.xbe> <out.png>", file=sys.stderr)
        return 2
    source, target = arguments
    try:
        with open(source, "rb") as stream:
            xbe = stream.read()
        width, height, blocks = first_picture(find_title_section(xbe))
    except (OSError, BadInput) as error:
        reason = error.strerror if isinstance(error, OSError) else error
        print("%s: %s" % (source, reason), file=sys.stderr)
        return 1
    try:
        write_whole_file(target, encode_png(width, height, decode_dxt1(width, height, blocks)))
    except OSError as error:
        print("%s: cannot write: %s" % (target, error.strerror), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
