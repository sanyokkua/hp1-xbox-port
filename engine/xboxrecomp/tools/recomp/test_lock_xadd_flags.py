# SPDX-License-Identifier: MIT
"""ZF/SF after `lock xadd` come from the sum the atomic add produced.

FlatOut 0x17FDCA is a run-once guard: `xor ecx,ecx; inc ecx; lock xadd [0x2B6658],ecx; jne skip`. The counter
starts at -1, so only the first caller sees a zero sum and runs the set-up. `lock xadd` cleared flag tracking, the
jne read the never-assigned _flags, and the set-up ran on every call.
"""
from tools.recomp import config
from tools.recomp.translator import FunctionTranslator

BASE = 0x10000


def translate(image):
    config._install([config.Section('.text', BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin='lock-xadd-test')
    db = {BASE: {'start': hex(BASE), 'end': BASE + len(image), '_addr': BASE, 'size': len(image)}}
    return FunctionTranslator(image, db).translate_function(BASE, db[BASE])


def test_jne_after_lock_xadd_reads_the_sum():
    # xor ecx,ecx; inc ecx; lock xadd [eax],ecx; jne +1; nop; ret
    code = translate(bytes.fromhex('31c9' '41' 'f00fc108' '7501' '90' 'c3'))
    assert '_flags /* jne' not in code, code
    assert '_fa = _old + _add' in code, code
    assert '(_fa != 0)' in code, code


def test_js_after_lock_xadd_reads_the_sign_of_the_sum():
    code = translate(bytes.fromhex('31c9' '41' 'f00fc108' '7801' '90' 'c3'))   # js
    assert '(_fas < 0)' in code, code


def test_carry_after_lock_xadd_is_not_guessed():
    code = translate(bytes.fromhex('31c9' '41' 'f00fc108' '7201' '90' 'c3'))   # jb
    assert '_flags /* jb' in code, code
