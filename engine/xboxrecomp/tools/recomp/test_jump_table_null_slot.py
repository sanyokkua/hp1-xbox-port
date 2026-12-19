# SPDX-License-Identifier: MIT
"""A jump table whose slot 0 is 0 (an index the code never uses: a branch guards it).

XNET's IP checksum (FlatOut 0x201850) jumps through [0x20194C + ebx*4]; slot 0 holds 0 and slots 1..15 point into its
unrolled adc run. Both table readers stopped at the zero, the arms were never lifted, and the jump left registers and
the stack wrong: a corrupted packet descriptor and a write to 0xFFFFFFFC.
"""
import struct

from tools.recomp import config
from tools.recomp.lifter import Lifter
from tools.recomp.translator import FunctionTranslator

BASE = 0x10000
TABLE = BASE + 0x40
ARMS = [BASE + 0x10 + 2 * i for i in range(5)]


def _image(slot0):
    code = bytes([0x90] * 0x40)
    table = struct.pack('<6I', slot0, *ARMS) + struct.pack('<I', 0xFFFFFFFF)
    return code + table


def _install(image):
    config._install([config.Section('.text', BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin='jump-table-null-slot-test')


def test_lifter_reader_skips_a_zero_slot_zero():
    image = _image(0)
    _install(image)
    lifter = Lifter()
    lifter.xbe_data = image
    assert lifter._read_jump_table(TABLE) == ARMS


def test_lifter_reader_stops_at_a_later_zero():
    image = _image(ARMS[0])[:0x40] + struct.pack('<4I', ARMS[0], ARMS[1], 0, ARMS[2])
    _install(image)
    lifter = Lifter()
    lifter.xbe_data = image
    assert lifter._read_jump_table(TABLE) == ARMS[:2]


def test_translator_local_reader_skips_a_zero_slot_zero():
    image = _image(0)
    _install(image)
    db = {BASE: {'start': hex(BASE), 'end': TABLE, '_addr': BASE, 'size': TABLE - BASE}}
    tr = FunctionTranslator(image, db)
    assert tr._read_local_jump_table(TABLE, BASE, TABLE) == ARMS
