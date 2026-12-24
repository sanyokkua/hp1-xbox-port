# SPDX-License-Identifier: MIT
"""Give wait loops of the generated C a scheduling point.

Scope: one function's C text, after all other passes. The recognizer only
looks at a loop made of a single block: a `loc_X: ;` label, a few straight
lines, and a conditional `goto loc_X;` back to the label. Lifted guest
threads run on host threads, and a guest that spins on a flag or a device
register expects someone else to make progress meanwhile; on the host the
spinning thread may hold the core (or the guest lock) the other side needs.
So when the block can only be waiting, its back edge calls
RECOMP_SPIN_HINT() before jumping, which lets the runtime yield.

"Only waiting" means: the block reads memory, every address it reads stays
the same from one pass to the next, it stores nothing, calls nothing, has
no stack or x87 effects, and no register value flows from one pass into the
next. For instance a loop on a fence counter

    loc_00012340: ;
        ecx = MEM32(0x0004A120u);
        ecx = ecx & 0xFFu;
        if (CMP_NE(_fa, _fb)) goto loc_00012340; /* jne */

gets `if (CMP_NE(_fa, _fb)) { RECOMP_SPIN_HINT(); goto loc_00012340; } /* jne */`,
while a loop whose address register moves, or that counts, is left as it is.
"""

import re

# The closing branch is looked for this many lines past the label at most.
_MAX_SPAN = 40

_GUEST_REGS = frozenset(("eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp"))

# Character classes. The left bound of every name is ASCII-only; the `\w`,
# `\s` and `\d` places below follow Python's Unicode classes.
_ASCII_WORD = frozenset("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                        "0123456789_")
_HEX_DIGITS = frozenset("0123456789ABCDEFabcdef")
_WORD_RUN = re.compile(r"[A-Za-z0-9_]+")
_BLANKS = re.compile(r"\s*")
_CALL_SUFFIX = re.compile(r"\w*\s*\(")     # after `sub_XXXXXXXX`
_STACK_SUFFIX = re.compile(r"\d*\(")       # after `PUSH` / `POP`


# --- operators ---------------------------------------------------------------

# Assignment-like operator -> does the new value also read the old one?
# Shifts and plain `=` are not counted as reading their target.
_ASSIGNMENTS = (
    ("<<=", False), (">>=", False), ("+=", True), ("-=", True), ("*=", True),
    ("/=", True), ("%=", True), ("&=", True), ("|=", True), ("^=", True),
)
_STEPS = (("++", True), ("--", True))


def _operator_at(text, i, with_steps):
    """(operator, reads its target) for the assignment at i, or None.

    A single `=` counts unless another `=` follows it. With with_steps the
    increment and decrement operators count as well.
    """
    for token, reads_target in _ASSIGNMENTS:
        if text.startswith(token, i):
            return token, reads_target
    if text.startswith("=", i) and not text.startswith("==", i):
        return "=", False
    if with_steps:
        for token, reads_target in _STEPS:
            if text.startswith(token, i):
                return token, reads_target
    return None


def _operator_after_blanks(text, i, with_steps):
    return _operator_at(text, _BLANKS.match(text, i).end(), with_steps)


# --- identifiers -------------------------------------------------------------

def _names(text):
    """Every identifier-like run with nothing word-like right before it."""
    return _WORD_RUN.finditer(text)


def _register_words(text):
    """(name, start) of each register name standing as a whole word."""
    return [(m.group(), m.start()) for m in _names(text) if m.group() in _GUEST_REGS]


_DISQUALIFYING_PREFIXES = ("RECOMP_ICALL", "ICALL", "MMIO_WR", "RECOMP_ATOMIC",
                           "__sync", "__atomic", "longjmp", "recomp_", "fp_")


def _is_unicode_word(ch):
    return ch.isalnum() or ch == "_"


def _has_disqualifying_effect(text):
    """Calls, stack pushes and pops, checked stores, atomics, returns, jumps
    out, runtime helpers and x87 stack operations."""
    for name in _names(text):
        start = name.start()
        if text.startswith(_DISQUALIFYING_PREFIXES, start):
            return True
        if text.startswith("return", start):
            after = start + len("return")
            if after == len(text) or not _is_unicode_word(text[after]):
                return True
        if (text.startswith("sub_", start)
                and all(ch in _HEX_DIGITS for ch in text[start + 4:start + 12])
                and len(text) >= start + 12
                and _CALL_SUFFIX.match(text, start + 12)):
            return True
        for stack_op in ("PUSH", "POP"):
            if (text.startswith(stack_op, start)
                    and _STACK_SUFFIX.match(text, start + len(stack_op))):
                return True
    return False


_PLAIN_LOADS = frozenset(prefix + "MEM" + width for prefix in ("", "S")
                         for width in ("8", "16", "32", "64", "F", "D"))
_CHECKED_LOADS = frozenset(("MMIO_RD8", "MMIO_RD16", "MMIO_RD32"))


def _memory_calls(text, accessor_names):
    """Index of the `(` of each call of one of accessor_names."""
    return [m.end() for m in _names(text)
            if m.group() in accessor_names and text.startswith("(", m.end())]


def _stores_to_memory(text):
    """A plain accessor whose call is followed, before the next `;`, by a
    `)` and an assignment operator."""
    for open_at in _memory_calls(text, _PLAIN_LOADS):
        semicolon = text.find(";", open_at + 1)
        limit = len(text) if semicolon < 0 else semicolon
        close_at = text.find(")", open_at + 1, limit)
        while close_at >= 0:
            if _operator_after_blanks(text, close_at + 1, with_steps=False):
                return True
            close_at = text.find(")", close_at + 1, limit)
    return False


def _argument_span(text, open_at):
    """(start, end) of the text inside the `(` at open_at. When the call is
    never closed the span runs to the last character, which it leaves out."""
    depth = 0
    for i in range(open_at, len(text)):
        if text[i] == "(":
            depth += 1
        elif text[i] == ")":
            depth -= 1
            if depth == 0:
                return open_at + 1, i
    return open_at + 1, len(text) - 1


def _register_writes(text):
    """(register, start, operator reads the register) of each assignment to
    a register, in text order. Struct members (`x.eax`, `p->eax`) are not
    registers."""
    writes = []
    for reg, start in _register_words(text):
        if start > 0 and text[start - 1] in ".>":
            continue
        operator = _operator_after_blanks(text, start + 3, with_steps=True)
        if operator is not None:
            writes.append((reg, start, operator[1]))
    return writes


# --- the loop test -----------------------------------------------------------

def _hint_is_safe(body_lines):
    text = "\n".join(body_lines)
    if _has_disqualifying_effect(text) or _stores_to_memory(text):
        return False
    load_calls = _memory_calls(text, _PLAIN_LOADS | _CHECKED_LOADS)
    if not load_calls:
        return False
    modified_regs = {reg for reg, _, _ in _register_writes(text)}

    # Every load must use the same address on every pass.
    for open_at in load_calls:
        start, end = _argument_span(text, open_at)
        if any(reg in modified_regs for reg, _ in _register_words(text[start:end])):
            return False

    # The registers live at loop entry are the modified ones that a line
    # reads before the loop has defined them in this pass; any such register
    # carries a value round the loop. Comments do not count, and only the
    # first assignment of a line defines its register.
    defined_this_pass = set()
    for line in body_lines:
        code = line.split("/*", 1)[0]
        writes = _register_writes(code)
        target, target_at, reads_target = writes[0] if writes else (None, -1, False)
        uses = [reg for reg, at in _register_words(code) if at != target_at]
        if reads_target:
            uses.append(target)
        if any(reg in modified_regs and reg not in defined_this_pass for reg in uses):
            return False
        if target is not None:
            defined_this_pass.add(target)
    return True


# --- block walk --------------------------------------------------------------

def _parse_label(text, at):
    """End index of a `loc_<hex>: ;` label starting at `at`, or None."""
    if not text.startswith("loc_", at):
        return None
    digits_end = at + 4
    while digits_end < len(text) and text[digits_end] in _HEX_DIGITS:
        digits_end += 1
    if digits_end == at + 4 or not text.startswith(": ;", digits_end):
        return None
    return digits_end + 3


def _loop_label(line):
    """`loc_X` when the line holds a label and nothing else."""
    stripped = line.strip()
    if _parse_label(stripped, 0) == len(stripped):
        return stripped[:-len(": ;")]
    return None


def _ends_block(line):
    return (_parse_label(line, _BLANKS.match(line).end()) is not None
            or line.startswith("}") or "goto " in line)


def _is_back_edge(line, label):
    """A conditional whose only goto jumps to label, with at most one
    trailing comment after it."""
    stripped = line.strip()
    if not stripped.startswith("if (") or stripped.count("goto ") != 1:
        return False
    jump = "goto " + label + ";"
    at = stripped.find(jump)
    if at < 0:
        return False
    tail = stripped[_BLANKS.match(stripped, at + len(jump)).end():]
    return tail == "" or (len(tail) >= 4 and tail.startswith("/*") and tail.endswith("*/"))


def _candidate_loops(lines):
    """(label, label line, closing line) of each block that ends a scan."""
    found = []
    i = 0
    while i < len(lines):
        label = _loop_label(lines[i])
        if label is None:
            i += 1
            continue
        limit = min(len(lines), i + _MAX_SPAN + 1)
        closing = next((j for j in range(i + 1, limit) if _ends_block(lines[j])), None)
        if closing is None:
            i = limit
            continue
        found.append((label, i, closing))
        i = closing
    return found


def rewrite(code: str):
    """Mark the back edges of wait loops in code.

    Returns the new text and the number of loops that got the hint."""
    lines = code.split("\n")
    hinted = [(label, closing) for label, head, closing in _candidate_loops(lines)
              if _is_back_edge(lines[closing], label)
              and _hint_is_safe(lines[head + 1:closing])]
    for label, closing in hinted:
        jump = f"goto {label};"
        lines[closing] = lines[closing].replace(
            jump, f"{{ RECOMP_SPIN_HINT(); goto {label}; }}", 1)
    return "\n".join(lines), len(hinted)
