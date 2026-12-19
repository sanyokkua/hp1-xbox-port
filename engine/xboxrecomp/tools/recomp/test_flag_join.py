"""Comparison snapshots must survive a join of different CMP operands."""
import re
from tools.recomp import config
from tools.recomp.translator import FunctionTranslator, _merge_flag_states
from tools.recomp.disasm import Operand

BASE = 0x10000

def translate_join(consumer=bytes.fromhex('0f95c0c3')):
    # test ecx,ecx; jz alternate; cmp eax,edx; jmp join; nop;
    # alternate: cmp ebx,esi; join: consumer.
    image = bytes.fromhex('85c9740539d0eb039039f3') + consumer
    config._install([config.Section('.text', BASE, len(image), 0, len(image), True)],
                              entry_point=BASE, kernel_thunk_addr=BASE,
                              origin='flag-join-test')
    db = {BASE: {'start': hex(BASE), 'end': BASE + len(image),
                 '_addr': BASE, 'size': len(image)}}
    return FunctionTranslator(image, db).translate_function(BASE, db[BASE])

def test_different_cmp_operands_join_for_setne():
    code = translate_join()
    assert 'CMP_NE(_fa, _fb)' in code, code
    assert '_flags /* setne */' not in code

def test_different_cmp_operands_join_for_cmovne():
    code = translate_join(bytes.fromhex('0f45c7c3'))
    assert 'if (CMP_NE(_fa, _fb)) eax = edi;' in code, code

def test_unknown_path_is_not_guessed():
    assert _merge_flag_states([None, ('cmp', [])]) is None

def test_mixed_operations_materialize_per_path():
    # cmp on one edge, test on the other: no one expression of _fa/_fb answers
    # both, so the join keeps the flags each path computed in _e*f variables.
    a = Operand(type='reg', reg='eax')
    b = Operand(type='reg', reg='edx')
    kind, bits = _merge_flag_states([('cmp', [a, b]), ('test', [a, b])])
    assert kind == '__eflags'
    assert set('ZCSO') <= set(bits), bits

def translate_mixed_width_join(consumer):
    # test ecx,ecx; jz narrow; test eax,eax; jmp join; nop; narrow: test bl,bl; join: consumer.
    # FlatOut's career race loop at 0x56D0F is this shape: the je there was lifted to the
    # never-assigned _flags, the race-over gate never skipped, and every race ended after 5 s.
    image = bytes.fromhex('85c9740585c0eb039084db') + consumer
    config._install([config.Section('.text', BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin='flag-join-width-test')
    db = {BASE: {'start': hex(BASE), 'end': BASE + len(image), '_addr': BASE, 'size': len(image)}}
    return FunctionTranslator(image, db).translate_function(BASE, db[BASE])

def test_mixed_widths_join_for_zero_flag():
    code = translate_mixed_width_join(bytes.fromhex('0f94c0c3'))      # sete al
    assert 'CMP_EQ(_fa, _fb)' in code, code
    assert '_flags /* sete */' not in code

def test_mixed_widths_join_for_unsigned_and_signed_compares():
    # The snapshots are masked (_fa/_fb) and sign-extended (_fas/_fbs) at each compare's own width.
    assert 'CMP_B(_fa, _fb)' in translate_mixed_width_join(bytes.fromhex('0f92c0c3'))    # setb al
    assert 'CMP_L(_fas, _fbs)' in translate_mixed_width_join(bytes.fromhex('0f9cc0c3'))  # setl al

def test_mixed_widths_answer_the_sign_flag_per_path():
    # SF is the top bit at the operand's own width: no one expression of _fa/_fb
    # answers both paths, so each edge writes its own SF (8-bit on one, 32-bit
    # on the other) and the join reads that.
    code = translate_mixed_width_join(bytes.fromhex('0f98c0c3'))       # sets al
    assert '_flags /* sets */' not in code, code
    assert '(_esf) ? 1 : 0' in code, code
    assert code.count('_esf = (') == 2, code
    assert '(uint8_t)' in code and '>> 7' in code, code
    assert '>> 31' in code, code

def test_mixed_widths_are_marked():
    wide = [Operand(type='reg', reg='eax'), Operand(type='reg', reg='edx')]
    narrow = [Operand(type='reg', reg='al'), Operand(type='reg', reg='dl')]
    kind, ops = _merge_flag_states([('cmp', wide), ('cmp', narrow)])
    assert kind == '__mixed_width_cmp' and ops == wide


def test_mixed_width_marker_met_again_materializes():
    # A later join of the marker and a plain compare is not merged as a marker.
    wide = [Operand(type='reg', reg='eax'), Operand(type='reg', reg='edx')]
    kind, bits = _merge_flag_states([('__mixed_width_cmp', wide), ('cmp', wide)])
    assert kind == '__eflags' and set('ZC') <= set(bits), bits


# ── Joins of different flag setters: each path writes the flags it set ──

def translate_two_paths(path_a, path_b, consumer, warnings=None):
    """test ecx,ecx; jz B; <path_a>; jmp join; B: <path_b>; join: <consumer>."""
    image = (bytes.fromhex('85c9') + bytes([0x74, len(path_a) + 2]) + path_a
             + bytes([0xEB, len(path_b)]) + path_b + consumer)
    config._install([config.Section('.text', BASE, len(image), 0, len(image), True)],
                    entry_point=BASE, kernel_thunk_addr=BASE, origin='flag-join-paths')
    db = {BASE: {'start': hex(BASE), 'end': BASE + len(image),
                 'name': 'sub_join', '_addr': BASE, 'size': len(image)}}
    t = FunctionTranslator(image, db)
    code = t.translate_function(BASE, db[BASE])
    if warnings is not None:
        warnings.extend(t.flag_join_warnings)
    return code

SUB_EAX_ECX = bytes.fromhex('29c8')
CMP_EBX_EDX = bytes.fromhex('39d3')

def _no_fallback(code):
    return not re.search(r'_flags /\* (j|set|cmov)', code)

def test_sub_and_cmp_join_for_jne():
    code = translate_two_paths(SUB_EAX_ECX, CMP_EBX_EDX, bytes.fromhex('7500c3'))
    assert _no_fallback(code), code
    assert code.count('_ezf = (') == 2, code
    assert 'if (!_ezf)' in code, code
    # The sub path's ZF is its result, the cmp path's the compare.
    assert '_ezf = ((_fa == 0)) ? 1 : 0' in code, code
    assert '_ezf = (CMP_EQ(_fa, _fb)) ? 1 : 0' in code, code

def test_test_and_cmp_join_for_je():
    code = translate_two_paths(bytes.fromhex('85d8'), bytes.fromhex('3c05'),
                               bytes.fromhex('7400c3'))            # test eax,ebx / cmp al,5
    assert _no_fallback(code), code
    assert 'if (_ezf)' in code, code
    assert 'TEST_Z(_fa, _fb)' in code and 'CMP_EQ(_fa, _fb)' in code, code

def test_inc_keeps_the_carry_of_the_compare_before_it():
    # cmp eax,edx; inc ecx on one path (CF from the cmp), add eax,ebx on the
    # other (CF from the add): jb reads each path's carry.
    code = translate_two_paths(bytes.fromhex('39d041'), bytes.fromhex('01d8'),
                               bytes.fromhex('7200c3'))
    assert _no_fallback(code), code
    assert 'int _cf = 0' in code, code
    assert '_cf = (int)(_fa < _fb);' in code, code          # the cmp produces CF
    assert code.count('_ecf = (_cf) ? 1 : 0') == 2, code
    assert 'if (_ecf)' in code, code

def test_add_and_sub_carries_join_for_jae():
    code = translate_two_paths(bytes.fromhex('01d8'), bytes.fromhex('29d1'),
                               bytes.fromhex('7300c3'))            # add eax,ebx / sub ecx,edx
    assert _no_fallback(code), code
    assert 'if (!_ecf)' in code, code
    assert code.count('_ecf = (_cf) ? 1 : 0') == 2, code

def test_shift_carry_joins_a_compare():
    code = translate_two_paths(bytes.fromhex('d1e0'), CMP_EBX_EDX,
                               bytes.fromhex('7200c3'))            # shl eax,1 / cmp
    assert _no_fallback(code), code
    assert '_ecf = (_cf) ? 1 : 0' in code, code
    assert '_ecf = (CMP_B(_fa, _fb)) ? 1 : 0' in code, code

def test_js_and_jns_after_sub_and_byte_compare():
    for consumer, want in ((bytes.fromhex('7800c3'), 'if (_esf)'),
                           (bytes.fromhex('7900c3'), 'if (!_esf)')):
        code = translate_two_paths(SUB_EAX_ECX, bytes.fromhex('80fb05'), consumer)
        assert _no_fallback(code), code
        assert want in code, code
        assert '_esf = ((_fas < 0)) ? 1 : 0' in code, code      # sub: sign of the result
        assert '(uint8_t)' in code and '>> 7' in code, code      # cmp bl,5: bit 7

def test_signed_less_reads_sign_and_overflow_per_path():
    code = translate_two_paths(bytes.fromhex('28c8'), bytes.fromhex('39d0'),
                               bytes.fromhex('7c00c3'))            # sub al,cl / cmp eax,edx
    assert _no_fallback(code), code
    assert 'if ((_esf != _eof))' in code, code
    assert code.count('_eof = (') == 2, code

def test_overflow_of_a_byte_add_is_exact():
    code = translate_two_paths(bytes.fromhex('00c8'), bytes.fromhex('39d0'),
                               bytes.fromhex('7000c3'))            # add al,cl / cmp eax,edx; jo
    assert _no_fallback(code), code
    assert 'if (_eof)' in code, code
    # add: original = result - source, OF from the signs at 8 bits.
    assert '(uint8_t)((_fa - _fb) ^ _fa)' in code, code

def test_and_path_has_no_carry_or_overflow():
    code = translate_two_paths(bytes.fromhex('21d8'), CMP_EBX_EDX,
                               bytes.fromhex('7700c3'))            # and eax,ebx / cmp; ja
    assert _no_fallback(code), code
    assert '_ecf = (0) ? 1 : 0' in code, code
    assert 'if ((!_ecf && !_ezf))' in code, code

def test_mixed_width_sete_keeps_the_width_free_marker():
    # The cheaper width-free marker still answers what it can: no _e*f there.
    code = translate_mixed_width_join(bytes.fromhex('0f94c0c3'))
    assert '_ezf' not in code, code

def test_unknown_path_keeps_the_fallback_and_warns():
    # mul leaves ZF undefined: the join cannot know it on that path.
    warnings = []
    code = translate_two_paths(bytes.fromhex('f7e1'), CMP_EBX_EDX,
                               bytes.fromhex('7400c3'), warnings)
    assert '_flags /* je' in code, code
    assert warnings and 'sub_join' in warnings[0] and '0x' in warnings[0], warnings

def test_fcmov_reads_the_carry_each_path_wrote():
    # fcmovb after a sub/cmp join: the x87 move reads _ecf like a jb would.
    code = translate_two_paths(SUB_EAX_ECX, CMP_EBX_EDX, bytes.fromhex('dac1c3'))
    assert code.count('_ecf = (') == 2, code
    assert 'if (_ecf) fp_top() = fp_st1();' in code, code
