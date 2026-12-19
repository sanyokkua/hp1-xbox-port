"""SSE compare flags: LAHF after ucomiss, and a comiss consumer after a join."""
from tools.recomp import config
from tools.recomp.translator import FunctionTranslator

BASE = 0x10000


def translate(image):
    config._install([config.Section('.text', BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE,
                    origin='sse-compare-test')
    db = {BASE: {'start': hex(BASE), 'end': BASE + len(image),
                 '_addr': BASE, 'size': len(image)}}
    return FunctionTranslator(image, db).translate_function(BASE, db[BASE])


def test_lahf_after_ucomiss_loads_the_compare():
    # ucomiss xmm0, xmm1; lahf; test ah, 0x44; jnp +1; nop; ret
    code = translate(bytes.fromhex('0f2ec1' '9f' 'f6c444' '7b01' '90' 'c3'))
    assert 'SET_HI8(eax,' in code, code
    assert '_fca == _fcb' in code, code
    assert 'lahf - load AH' not in code, code


def test_jb_after_two_comiss_predecessors():
    # test ecx, ecx; jz alt; comiss xmm0, xmm1; jmp join;
    # alt: comiss xmm2, xmm0; join: jb +1; nop; ret
    code = translate(bytes.fromhex('85c9' '7405' '0f2fc1' 'eb03' '0f2fd0'
                                   '7201' '90' 'c3'))
    assert '!(_fca >= _fcb)' in code, code
    assert '_flags /* jb' not in code, code


def _x86_after_comiss(a, b):
    """ZF, PF, CF after comiss/ucomiss: 111 unordered, 001 below, 100 equal, 000 above."""
    if a != a or b != b:
        return 1, 1, 1
    return (1 if a == b else 0), 0, (1 if a < b else 0)


_JCC_TRUTH = {
    "ja": lambda z, p, c: not c and not z, "jae": lambda z, p, c: not c,
    "jb": lambda z, p, c: c, "jbe": lambda z, p, c: c or z,
    "je": lambda z, p, c: z, "jne": lambda z, p, c: not z,
    "jp": lambda z, p, c: p, "jnp": lambda z, p, c: not p,
}


def _eval_c(expr, a, b):
    import math
    py = (expr.replace('||', ' or ').replace('&&', ' and ').replace('!=', '<>')
          .replace('!', ' not ').replace('<>', '!='))
    py = py.split('/*')[0]
    return bool(eval(py, {'math': math}, {'_fca': a, '_fcb': b}))


def test_comiss_conditions_match_the_hardware_on_nan():
    # x86 sets ZF, PF and CF on an unordered compare, so jb, jbe and je are taken on a NaN and jne is not.
    from tools.recomp.lifter import _make_condition
    from tools.recomp.disasm import Operand
    ops = [Operand(type='reg', reg='xmm0'), Operand(type='reg', reg='xmm1')]
    nan = float('nan')
    for jcc, truth in _JCC_TRUTH.items():
        expr = _make_condition(jcc, 'comiss', ops)[0]
        for a, b in ((1.0, 2.0), (2.0, 2.0), (3.0, 2.0), (nan, 2.0), (2.0, nan)):
            assert _eval_c(expr, a, b) == bool(truth(*_x86_after_comiss(a, b))), (jcc, a, b, expr)
