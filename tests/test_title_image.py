# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Tests for xbe_title_image.py with a tiny made-up executable."""
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
PROGRAM = os.path.join(HERE, "xbe_title_image.py")
if not os.path.exists(PROGRAM):
    PROGRAM = os.path.join(HERE, "..", "mac", "icon", "xbe_title_image.py")

BASE = 0x10000
RED, BLUE = 0xF800, 0x001F
# Pixel n of a block gets colour number n % 4.
EVERY_NUMBER = sum((n % 4) << (2 * n) for n in range(16))


def block(first, second, bits=EVERY_NUMBER):
    return struct.pack("<HHI", first, second, bits)


def package(blocks, log_width=2, log_height=2, colour_format=0x0C, magic=b"XPR0"):
    format_word = (colour_format << 8) | (log_width << 20) | (log_height << 24)
    header = struct.pack("<4sIIIIIII", magic, 0x20 + len(blocks), 0x20, 0, 0, 0, format_word, 0)
    return header + blocks


def executable(section_data, name=b"$$XTIMAGE", magic=b"XBEH"):
    """Header, one section header at 0x180, its name, then its data at 0x200."""
    image = bytearray(0x200)
    image[:4] = magic
    struct.pack_into("<I", image, 0x104, BASE)
    struct.pack_into("<II", image, 0x11C, 1, BASE + 0x180)
    struct.pack_into("<IIIIII", image, 0x180, 0, 0, 0, 0x200, len(section_data), BASE + 0x1C0)
    image[0x1C0:0x1C0 + len(name)] = name
    return bytes(image) + section_data


def read_png(path):
    """Return (width, height, rows of RGBA tuples) of a PNG written with filter 0."""
    with open(path, "rb") as stream:
        data = stream.read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    position, chunks = 8, {}
    while position < len(data):
        length, kind = struct.unpack_from(">I4s", data, position)
        body = data[position + 8:position + 8 + length]
        assert struct.unpack_from(">I", data, position + 8 + length)[0] == zlib.crc32(kind + body)
        chunks[kind] = body
        position += 12 + length
    width, height, *rest = struct.unpack(">IIBBBBB", chunks[b"IHDR"])
    assert rest == [8, 6, 0, 0, 0]
    lines = zlib.decompress(chunks[b"IDAT"])
    stride = 1 + width * 4
    assert len(lines) == stride * height and not any(lines[::stride])
    rows = [[tuple(lines[y * stride + 1 + x * 4:y * stride + 5 + x * 4]) for x in range(width)]
            for y in range(height)]
    return width, height, rows


class TitleImageTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = folder.name
        self.source = os.path.join(self.folder, "default.xbe")
        self.target = os.path.join(self.folder, "out.png")

    def run_program(self, content, arguments=None):
        with open(self.source, "wb") as stream:
            stream.write(content)
        arguments = [self.source, self.target] if arguments is None else arguments
        return subprocess.run([sys.executable, "-IB", PROGRAM, *arguments], capture_output=True, text=True)

    def picture(self, content):
        result = self.run_program(content)
        self.assertEqual(result.returncode, 0, result.stderr)
        return read_png(self.target)

    def test_four_colour_block_rounds_down(self):
        _, _, rows = self.picture(executable(package(block(RED, BLUE))))
        expected = [(255, 0, 0, 255), (0, 0, 255, 255), (170, 0, 85, 255), (85, 0, 170, 255)]
        self.assertEqual(rows, [expected] * 4)

    def test_widening_and_thirds_use_floor(self):
        # 5-bit 1 is 8.2, 6-bit 1 is 4.04; thirds of (8, 4, 8) and 0 are not whole.
        _, _, rows = self.picture(executable(package(block(0x0821, 0x0000))))
        self.assertEqual(rows[0], [(8, 4, 8, 255), (0, 0, 0, 255), (5, 2, 5, 255), (2, 1, 2, 255)])

    def test_three_colour_block_has_transparent_pixel(self):
        _, _, rows = self.picture(executable(package(block(BLUE, RED))))
        self.assertEqual(rows[0], [(0, 0, 255, 255), (255, 0, 0, 255), (127, 0, 127, 255), (0, 0, 0, 0)])

    def test_equal_colours_select_three_colour_mode(self):
        _, _, rows = self.picture(executable(package(block(RED, RED))))
        self.assertEqual(rows[0][3], (0, 0, 0, 0))

    def test_picture_that_is_not_square(self):
        solid = [block(value, 0, 0) for value in (0xF800, 0x07E0, 0x001F, 0xFFFF)]
        width, height, rows = self.picture(executable(package(b"".join(solid), log_width=4, log_height=2)))
        self.assertEqual((width, height), (16, 4))
        self.assertEqual([rows[3][x] for x in (0, 4, 8, 12)],
                         [(255, 0, 0, 255), (0, 255, 0, 255), (0, 0, 255, 255), (255, 255, 255, 255)])

    def test_tall_picture_and_smaller_pictures_after_it(self):
        blocks = block(0xF800, 0, 0) + block(0x001F, 0, 0) + block(0x07E0, 0, 0)
        width, height, rows = self.picture(executable(package(blocks, log_width=2, log_height=3)))
        self.assertEqual((width, height), (4, 8))
        self.assertEqual((rows[0][0], rows[7][3]), ((255, 0, 0, 255), (0, 0, 255, 255)))

    def assert_fails(self, result, *words):
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(len(result.stderr.strip().splitlines()), 1, result.stderr)
        self.assertNotIn("Traceback", result.stderr)
        for word in words:
            self.assertIn(word, result.stderr)
        self.assertEqual(os.listdir(self.folder), ["default.xbe"])

    def test_bad_input(self):
        good = package(block(RED, BLUE))
        cases = {
            "no XBEH": (executable(good, magic=b"NOPE"), "XBEH"),
            "empty file": (b"", "XBEH"),
            "cut header": (b"XBEH", "too short"),
            "no section": (executable(good, name=b"$$XTINFO"), "no $$XTIMAGE"),
            "no XPR0": (executable(package(block(RED, BLUE), magic=b"XPR9")), "XPR0"),
            "other format": (executable(package(block(RED, BLUE), colour_format=0x0E)), "colour format"),
            "cut section": (executable(good)[:-1], "too short"),
            "cut pixels": (executable(good[:-1]), "too short"),
            "cut package header": (executable(good[:0x10]), "too short"),
        }
        for label, (content, reason) in cases.items():
            with self.subTest(label):
                self.assert_fails(self.run_program(content), self.source, reason)

    def test_wrong_number_of_arguments(self):
        good = executable(package(block(RED, BLUE)))
        for arguments in ([], [self.source], [self.source, self.target, "more"]):
            with self.subTest(len(arguments)):
                self.assert_fails(self.run_program(good, arguments), "arguments")

    def test_missing_input_and_unwritable_output(self):
        good = executable(package(block(RED, BLUE)))
        missing = os.path.join(self.folder, "missing.xbe")
        self.assert_fails(self.run_program(good, [missing, self.target]), missing)
        unwritable = os.path.join(self.folder, "no", "out.png")
        self.assert_fails(self.run_program(good, [self.source, unwritable]), unwritable)


if __name__ == "__main__":
    unittest.main()
