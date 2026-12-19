# SPDX-License-Identifier: MIT
"""A zero-flag join must answer from the result at the setter, not from the register at the branch.

FlatOut 2's bit-stream reader (0x1C6414) computes `and ecx, 0x80000007` (with a signed fix-up path that
ends in `inc ecx`), then loads a buffer pointer into ecx and only then branches with `jne`. The two
paths are different setters on the same register, so the translator merges them into a ZF-only
marker. That marker re-read ecx at the jne, after the load had replaced it: byte-aligned reads took
the unaligned path, 16-bit values lost their last byte, and a replayed rotation decoded to NaN. The
game then hung at the launch of every stunt.
"""
from tools.recomp import config
from tools.recomp.translator import FunctionTranslator

BASE = 0x10000


def _translate(image):
    config._install([config.Section('.text', BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin='flag-join-dest-reload-test')
    db = {BASE: {'start': hex(BASE), 'end': BASE + len(image), '_addr': BASE, 'size': len(image)}}
    return FunctionTranslator(image, db).translate_function(BASE, db[BASE])


def test_jne_after_the_register_is_reloaded_reads_the_saved_result():
    # and ecx,0x80000007; jns join; dec ecx; or ecx,-8; inc ecx;
    # join: mov ecx,[ebx+8]; jne t; xor eax,eax; ret; t: mov eax,1; ret
    image = bytes.fromhex('81e107000080' '7905' '49' '83c9f8' '41'
                          '8b4b08' '7503' '31c0' 'c3' 'b801000000' 'c3')
    code = _translate(image)
    jne = [line for line in code.splitlines() if '/* jne' in line]
    assert jne, code
    assert '(ecx != 0)' not in jne[0], jne[0]
    assert '_fa != 0' in jne[0], jne[0]


def test_je_after_the_register_is_reloaded_reads_the_saved_result():
    # Same shape with je (0x74) at the join.
    image = bytes.fromhex('81e107000080' '7905' '49' '83c9f8' '41'
                          '8b4b08' '7403' '31c0' 'c3' 'b801000000' 'c3')
    code = _translate(image)
    je = [line for line in code.splitlines() if '/* je' in line]
    assert je, code
    assert '(ecx == 0)' not in je[0], je[0]
    assert '_fa == 0' in je[0], je[0]
