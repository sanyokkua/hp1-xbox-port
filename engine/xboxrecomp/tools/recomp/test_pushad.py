# SPDX-License-Identifier: MIT
"""The register-stack pair: the save pushes eight dwords (eax, ecx, edx, ebx,
the esp value from before the first push, ebp, esi, edi), and the restore pops
them in reverse, stepping over the saved esp slot instead of loading it."""

import pytest

from . import config
from .translator import FunctionTranslator

BASE = 0x00011000

_CONFIG_GLOBALS = (
    "_SECTIONS", "SECTIONS", "_configured_from",
    "TEXT_VA_START", "TEXT_VA_END", "RDATA_VA_START", "RDATA_VA_END",
    "DATA_VA_START", "DATA_VA_END", "KERNEL_THUNK_ADDR", "ENTRY_POINT",
)


@pytest.fixture
def translate():
    saved = {k: getattr(config, k) for k in _CONFIG_GLOBALS}

    def run(code_hex):
        image = bytes.fromhex(code_hex)
        config._install(
            [config.Section(".text", BASE, len(image), 0, len(image), True)],
            entry_point=BASE, kernel_thunk_addr=BASE, origin="register-stack-fixture")
        db = {BASE: {"start": f"0x{BASE:08X}", "end": BASE + len(image),
                     "_addr": BASE, "size": len(image)}}
        return FunctionTranslator(image, db).translate_function(BASE, db[BASE])

    yield run
    for k, v in saved.items():
        setattr(config, k, v)


def _stack_steps(statement):
    """The pushed or popped operands of one lowered statement, in order;
    `skip` for an esp adjustment that steps over a slot."""
    return [("skip" if part.strip() == "esp += 4" else part.split(",")[1].strip(" )"))
            for part in statement.split(";")
            if "PUSH32(" in part or "POP32(" in part or part.strip() == "esp += 4"]


def test_restore_unwinds_the_saved_frame(translate):
    # pushad; mov ecx, 0x33333333; mov esi, 0x44444444; popad; ret
    c = translate("60" "b933333333" "be44444444" "61" "c3")
    assert "RECOMP_UNIMPL" not in c
    save = next(l for l in c.split("\n") if l.endswith("/* pushal */"))
    restore = next(l for l in c.split("\n") if l.endswith("/* popal */"))
    assert c.index(save) < c.index(restore)
    assert "uint32_t _pa_esp = esp;" in save
    pushed = _stack_steps(save)
    assert pushed == ["eax", "ecx", "edx", "ebx", "_pa_esp", "ebp", "esi", "edi"]
    # Last in, first out, with the saved esp slot skipped rather than loaded.
    assert _stack_steps(restore) == ["skip" if r == "_pa_esp" else r
                                     for r in reversed(pushed)]


@pytest.mark.parametrize("code, declares_ebp", [
    ("61c3", True),     # popad; ret: no operand names ebp
    ("60c3", True),     # pushad; ret
    ("90c3", False),    # nop; ret: nothing touches ebp
])
def test_implicit_register_use_declares_ebp(translate, code, declares_ebp):
    assert ("uint32_t ebp" in translate(code)) is declares_ebp


def test_exact_text():
    from .disasm import Instruction
    from .lifter import Lifter
    lifter = Lifter()
    push = lifter.lift_instruction(Instruction(BASE, 1, "pushal", "", "60"))
    pop = lifter.lift_instruction(Instruction(BASE, 1, "popad", "", "61"))
    assert push == ["{ uint32_t _pa_esp = esp; PUSH32(esp, eax); PUSH32(esp, ecx); "
                    "PUSH32(esp, edx); PUSH32(esp, ebx); PUSH32(esp, _pa_esp); "
                    "PUSH32(esp, ebp); PUSH32(esp, esi); PUSH32(esp, edi); } /* pushal */"]
    assert pop == ["POP32(esp, edi); POP32(esp, esi); POP32(esp, ebp); esp += 4; "
                   "POP32(esp, ebx); POP32(esp, edx); POP32(esp, ecx); POP32(esp, eax); /* popal */"]


def test_flags_survive_pushad():
    from .lifter import _EFLAGS_PRESERVE
    assert {"pushal", "popal"} <= _EFLAGS_PRESERVE
