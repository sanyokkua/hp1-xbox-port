# SPDX-License-Identifier: MIT
"""Checked memory accessors for the functions of selected XBE sections.

The batch translator calls `rewrite` on the finished C text of a function
whose section was named with `--mmio-sections` (in practice the libraries
that drive the sound and peripheral hardware). Such code reaches device
registers through ordinary loads and stores, which the lifter writes as
MEM8/16/32 and SMEM8/16/32 calls. The runtime's MMIO_RDn / MMIO_WRn
accessors look at the address first and only then touch plain memory, so
this pass swaps every such call for the matching accessor.

A read becomes MMIO_RDn (with a cast back to the signed type for SMEMn).
An access that is the target of an assignment becomes one MMIO_WRn call
that takes the whole assigned value; for a compound operator the old value
is read first. Accesses nested in an address or in a value are converted as
well, innermost first, for example:

    SMEM16(edi + MEM8(ebx)) -= ecx;
      ->  MMIO_WR16(edi + MMIO_RD8(ebx), ((int16_t)MMIO_RD16(edi + MMIO_RD8(ebx))) - (ecx));

MEM64, MEMF, MEMD and any longer identifier that only ends in MEMn are not
accessors of this pass and stay untouched, as does every other character.
"""

import re

_WORD_CHARS = frozenset("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                        "0123456789_")
_WORD_RUN = re.compile(r"[A-Za-z0-9_]+")

# Accessor name -> (is it the signed form, width in bits).
_ACCESSORS = {
    "MEM8": (False, "8"), "MEM16": (False, "16"), "MEM32": (False, "32"),
    "SMEM8": (True, "8"), "SMEM16": (True, "16"), "SMEM32": (True, "32"),
}

# Operator tokens that may follow an access, longest first. None marks the
# comparisons, which leave the access a read.
_OPERATOR_TOKENS = (
    ("<<=", "<<"), (">>=", ">>"),
    ("==", None), ("!=", None), ("<=", None), (">=", None),
    ("+=", "+"), ("-=", "-"), ("*=", "*"), ("/=", "/"), ("%=", "%"),
    ("&=", "&"), ("|=", "|"), ("^=", "^"),
    ("=", ""),
)

# What C counts as white space between tokens (isspace in the C locale).
_BLANKS = " \t\n\v\f\r"


def _memory_call_start(text, pos):
    """Find the first accessor call at or after pos.

    Returns (start of the name, index of its `(`, is_signed, width) or None.
    The name must be a whole identifier on the left: the character before
    it (even one before pos) may not be a letter, digit or underscore.
    """
    for word in _WORD_RUN.finditer(text, pos):
        start, end = word.span()
        if start > 0 and text[start - 1] in _WORD_CHARS:
            continue
        kind = _ACCESSORS.get(word.group())
        if kind is not None and text.startswith("(", end):
            return start, end, kind[0], kind[1]
    return None


def _depth_walk(text, start, openers, closers):
    """Yield (index, char, depth) from start on; depth already counts the
    bracket at that index. Depth may go below zero on stray closers."""
    depth = 0
    for i in range(start, len(text)):
        ch = text[i]
        if ch in openers:
            depth += 1
        elif ch in closers:
            depth -= 1
        yield i, ch, depth


def _address_span_end(text, open_at):
    """Index of the `)` closing the `(` at open_at; only parentheses nest
    here. Raises ValueError when the access never closes."""
    for i, ch, depth in _depth_walk(text, open_at, "(", ")"):
        if ch == ")" and depth == 0:
            return i
    raise ValueError(f"memory access opened at offset {open_at} is never "
                     f"closed: {text[open_at:open_at + 60]!r}")


def _assignment_terminator(text, start):
    """Index of the `;` that ends an assigned value starting at start: the
    first one outside every (), [] and {}. Raises ValueError if the text
    ends first."""
    for i, ch, depth in _depth_walk(text, start, "([{", ")]}"):
        if ch == ";" and depth == 0:
            return i
    raise ValueError(f"assigned value at offset {start} has no closing ';': "
                     f"{text[start:start + 60]!r}")


def _operator_after(text, pos):
    """Classify the operator token after pos (blanks skipped).

    Returns (binary operator, index after the token) for an assignment, with
    "" for a plain `=`; None for a comparison or anything else.
    """
    i = pos
    while i < len(text) and text[i] in _BLANKS:
        i += 1
    for token, binary in _OPERATOR_TOKENS:
        if text.startswith(token, i):
            if binary is None:
                return None
            return binary, i + len(token)
    return None


def _checked_read(is_signed_access, width, address_expr):
    value = f"MMIO_RD{width}({address_expr})"
    if is_signed_access:
        return f"((int{width}_t){value})"
    return value


def _next_access(code, pos):
    """Describe the next access at or after pos as a dict, or None."""
    found = _memory_call_start(code, pos)
    if found is None:
        return None
    start, open_at, is_signed_access, width = found
    close_at = _address_span_end(code, open_at)
    access = {"start": start, "signed": is_signed_access, "width": width,
              "address": code[open_at + 1:close_at],
              "operator": None, "value": None, "end": close_at + 1}
    assignment = _operator_after(code, close_at + 1)
    if assignment is not None:
        binary, value_at = assignment
        semicolon = _assignment_terminator(code, value_at)
        access.update(operator=binary, value=code[value_at:semicolon].strip(),
                      end=semicolon)
    return access


def _render(access):
    address_expr = rewrite(access["address"])
    width = access["width"]
    if access["operator"] is None:
        return _checked_read(access["signed"], width, address_expr)
    value_expr = rewrite(access["value"])
    if access["operator"] == "":
        # A store puts the same bits in memory for MEMn and SMEMn alike.
        return f"MMIO_WR{width}({address_expr}, ({value_expr}))"
    # The compound operator combines the old value, read through the
    # accessor (and widened as signed for SMEMn), with the new one.
    prior_value_expr = _checked_read(access["signed"], width, address_expr)
    return (f"MMIO_WR{width}({address_expr}, {prior_value_expr} "
            f"{access['operator']} ({value_expr}))")


def rewrite(code: str) -> str:
    """Return code with the accessor calls converted and every other
    character copied in place: the spacing around an access, comments, and
    the `;` that ends an assignment, together with all text after it, come
    out exactly as they went in. Only the access itself, and for an
    assignment its operator and value, are replaced."""
    pieces = []
    copied_up_to = 0
    while True:
        access = _next_access(code, copied_up_to)
        if access is None:
            break
        pieces.append(code[copied_up_to:access["start"]])
        pieces.append(_render(access))
        copied_up_to = access["end"]
    pieces.append(code[copied_up_to:])
    return "".join(pieces)
