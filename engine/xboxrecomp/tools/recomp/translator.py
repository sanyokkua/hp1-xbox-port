"""
Function-level x86 → C translator.

For each function:
1. Read raw bytes from XBE
2. Disassemble with Capstone
3. Build basic blocks
4. Lift each block to C statements
5. Generate a complete C function

Produces compilable C code using recomp_types.h macros.
"""

import bisect
import json
import glob
import os
import re
import struct
import sys

# Import the functions, not the VA constants: configure_from_xbe() rebinds those
# at startup, so a by-value import would freeze the fallback layout.
from .config import va_to_file_offset, is_code_address
from . import config as _config
from .disasm import Disassembler
from .lifter import MIXED_WIDTH_SETTERS, EFLAGS_STATE
from .lifter import _edge_flag_stmt, flag_bit_exprs
from .lifter import call_flag_import, _call_flag_export, _operand_width
from .lifter import INEXACT_FLAG_WRITERS, unsure_flag_writer, SSE_COMPARES
from .lifter import (Lifter, lift_basic_block, detect_seh_helpers,
                     _RESULT_SNAPSHOT_SETTERS, _as_addr_set,
                     detect_setjmp_helpers, _func_ident, _operand_width,
                     table_slots)


# Join states that answer only some conditions (see _merge_flag_states).
_JOIN_MARKERS = frozenset(MIXED_WIDTH_SETTERS.values()) | {"__zf_from_dest"}


def _merge_flag_states(states, markers=True):
    """Merge comparable snapshots without requiring identical source operands.

    CMP/TEST save their operands into function-local _fa/_fb/_fas/_fbs at
    runtime. A shared consumer can use whichever predecessor executed. Keep
    operation and width equal because sign/parity handling depends on them;
    arithmetic states still reconstruct operands and cannot use this merge.

    Paths that set the flags in ways no one expression answers (`sub` and `cmp`,
    `test` and `cmp`, `inc` and `add`) give the materialized state: each path
    writes its flags into _e*f at its end (_materialized_state). With markers
    off, the partial markers below are skipped for it as well.
    """
    if not states or any(not state or not state[0] for state in states):
        return None
    first = states[0]
    if all(state == first for state in states[1:]):
        return first
    # Predecessor states can share one flag expression when that expression
    # reads the same variables on every path. Each SSE compare (comiss,
    # comisd, ucomiss, ucomisd) leaves its inputs in _fca/_fcb, so states
    # that are all SSE compares share the expression built from the first
    # one; the others differ only in the operands named in comments. No
    # expression covers an SSE compare together with any other setter, so
    # such a join falls back to the materialized flags.
    from_sse_compare = [kind in SSE_COMPARES for kind, _ in states]
    if all(from_sse_compare):
        return first
    if not markers or from_sse_compare[0]:
        return _materialized_state(states)
    if first[0] in ("cmp", "test") and len(first[1]) == 2:
        width = _operand_width(first[1][0]) or _operand_width(first[1][1])
        mixed = False
        for kind, ops in states[1:]:
            if kind != first[0] or len(ops) != 2:
                return _materialized_state(states)
            if (_operand_width(ops[0]) or _operand_width(ops[1])) != width:
                mixed = True
        # Each compare masks (_fa/_fb) and sign-extends (_fas/_fbs) its operands
        # at its own width, so ZF and the unsigned and signed orders read from
        # the snapshots are right whichever path ran. SF, OF and PF are not:
        # _make_condition answers only the width-free conditions for this marker.
        # Refusing the merge outright left `test eax,eax` / `test bl,bl` before a
        # shared je as the never-assigned _flags (FlatOut 0x56D0F).
        # A marker met again at a later join (or met by a plain compare) is
        # not merged here: that join materializes instead.
        return (MIXED_WIDTH_SETTERS[first[0]], first[1]) if mixed else first
    return _merge_zero_flag(states) or _materialized_state(states)


def _materialized_state(states):
    """The join state of paths that each write their own flags.

    Its operands are the flags every path can write (letters of ZCSOP, a
    tuple); a consumer needing another one gets no condition and a warning.
    """
    if any(not state or not state[0] for state in states):
        return None
    common = None
    for setter, ops in states:
        bits = set(flag_bit_exprs(setter, ops))
        common = bits if common is None else common & bits
    return (EFLAGS_STATE, tuple(b for b in "ZCSOP" if b in common))


def _merge_zero_flag(states):
    """Predecessors that disagree on the operation but not on the zero flag.

    `sub eax, ecx` reaching a loop head by fall-through and `dec eax` reaching
    it by the back edge are different setters, so the state cannot be
    inherited as itself -- yet both leave ZF as (eax == 0), which is the whole
    of what a je or jne there is asking.

    Unlike the CMP/TEST merge above, these reconstruct their operands rather
    than reading a snapshot, so the merge only survives when every predecessor
    names the same destination register. The name carries the width, so
    `dec al` and `sub eax, ecx` do not merge.

    The marker is deliberately narrow: only ZF is answerable from it, and
    _make_condition refuses everything else.
    """
    from .lifter import ZF_FROM_DEST
    dests = set()
    for setter, ops in states:
        if setter not in ZF_FROM_DEST or not ops:
            return None
        op = ops[0]
        # disasm.Operand, not a capstone operand: .type is the string "reg".
        if getattr(op, "type", None) != "reg" or not op.reg:
            return None
        dests.add(op.reg)
    if len(dests) != 1:
        return None
    return ("__zf_from_dest", [states[0][1][0]])


def _incoming_flag_state(sources, known, is_entry, markers=True,
                         entry_state=None):
    """The flag state a block inherits, or None when it cannot be known.

    A predecessor with no computed state yet makes the result unknown rather
    than guessed: that costs a fallback condition and never a wrong one.
    The entry has its callers' flags only when they hand them over
    (entry_state, the flags loaded into _e*f).
    """
    if is_entry:
        if entry_state is None:
            return None
        if not sources:
            return entry_state
        if not all(p in known for p in sources):
            return None
        return _merge_flag_states([entry_state] + [known[p] for p in sources],
                                  markers)
    if not sources:
        return None
    if not all(p in known for p in sources):
        return None
    return _merge_flag_states([known[p] for p in sources], markers)


# Instructions between a flag read and the call its flags come from: they
# leave the flags alone. The lifter's own list (an SSE move between a call and
# its jcc keeps the callee's flags there too), and x87 arithmetic; its
# compares that set EFLAGS do not.
def _keeps_flags(m):
    from .lifter import _EFLAGS_PRESERVE
    if m in ("call", "ret", "int3", "int", "loop", "loope", "loopne", "ljmp"):
        return False
    return m in _EFLAGS_PRESERVE or (
        m.startswith("f") and not m.startswith("fcmov")
        and not m.startswith(("fcomi", "fucomi", "fcompi", "fucompi")))


# Setters that define every flag a call hands over (ZCSOP).
# (Not neg: the lifter's OF after neg is not exact; not the SSE compares: they
# leave _cf untracked and ucomisd/comisd read the low float lane.)
_FULL_SETTERS = frozenset({
    "cmp", "test", "add", "sub", "and", "or", "xor", "adc", "sbb"})


def _has_unsure_flag_writer(instructions):
    """Whether a body writes flags by an instruction the lift may model
    wrong (unsure_flag_writer): such a body hands no flags to an entry, loads
    no hand-back and takes no flags on entry."""
    for i in instructions:
        m = i.mnemonic
        if (_keeps_flags(m) or i.is_cond_jump or i.is_call or i.is_ret
                or m.startswith(("set", "cmov", "j", "loop", "rep movs",
                                 "rep stos", "rep lods"))
                or m in ("int3", "int", "ud2", "hlt", "lahf", "nop")):
            continue
        if unsure_flag_writer(m, list(i.operands)):
            return True
    return False


def _sets_all_flags_at_every_ret(instructions):
    """Whether every path from the entry to each ret of the body sets all of
    ZCSOP itself, last, by one of _FULL_SETTERS: its flags at a ret are then
    certainly its own. A path that calls, leaves the body, runs off its end
    or ends on any other flag writer (inc keeps CF; a shift's OF) fails."""
    if not instructions or any(i.mnemonic in INEXACT_FLAG_WRITERS
                               for i in instructions):
        return False
    index = {insn.address: k for k, insn in enumerate(instructions)}
    seen, work, rets = set(), [(0, "none")], 0
    while work:
        k, st = work.pop()
        while True:
            if (k, st) in seen:
                break
            seen.add((k, st))
            if k >= len(instructions):
                return False                    # runs into the next body
            insn = instructions[k]
            m = insn.mnemonic
            if insn.is_ret:
                if st != "full":
                    return False
                rets += 1
                break
            if insn.is_call:
                return False
            # int3, int 0x2d, ud2 and hlt: the lift may step over them (a
            # debug slide), so the path goes on.
            if m == "jmp":
                if insn.jump_target not in index:
                    return False                # tail jump or indirect
                k = index[insn.jump_target]
                continue
            if insn.is_cond_jump or m in ("jecxz", "jcxz", "loop", "loope",
                                          "loopne"):
                if insn.jump_target not in index:
                    return False
                work.append((index[insn.jump_target], st))
            elif m in _FULL_SETTERS and (
                    m in ("cmp", "test", "and", "or", "xor")
                    or _operand_width(insn.operands[0]) in (None, 4)):
                # 8- and 16-bit add/sub/adc/sbb flags are not all exact in
                # the lifter (a sign-extended source): not certain. adc/sbb
                # read CF: certain only from a certain setter on this path.
                st = "full" if m not in ("adc", "sbb") or st == "full" else "other"
            elif not (_keeps_flags(m) or m.startswith(("set", "cmov"))):
                st = "other"
            k += 1
    return rets > 0


_CARRY_READERS = frozenset({"adc", "sbb", "rcl", "rcr", "cmc"})


# Flag writers that are not _FULL_SETTERS: what each leaves of the flags it
# was given (inc/dec keep CF; stc/clc set only CF). The others set them all.
_PARTIAL_SETTERS = {"inc": "C", "dec": "C", "stc": "ZSOP", "clc": "ZSOP",
                    "cld": "ZCSOP", "std": "ZCSOP"}
_KNOWN_WRITERS = frozenset({
    "shl", "sal", "shr", "sar", "rol", "ror", "rcl", "rcr", "shld", "shrd",
    "bt", "bts", "btr", "btc", "bsf", "bsr", "mul", "imul", "div", "idiv",
    "sahf", "popfd", "cmpxchg", "xadd", "cmc", "aaa", "aas", "daa", "das",
    "fcomi", "fcomip", "fucomi", "fucomip", "fcompi", "fucompi"})


def _flags_read_ahead(instructions, start=0, budget=256):
    """(flags, maybe): the flags (letters of ZCSOP) the code from
    instructions[start] reads before it sets them, and whether it may read
    more than that.

    Every consumer counts, on every path: a jcc goes both ways and a jmp to
    its own body is followed (`call F; jmp L; L: jb`); `inc` keeps CF live
    (`inc ecx; jb`), lahf reads four flags, adc/sbb/rcl/rcr/cmc the carry. A
    path stops at a setter of all of them, a call or a ret. One that leaves
    the body, runs off its end, meets an instruction not known to keep or set
    the flags, or outlasts the budget may read more: `maybe`.
    """
    from .lifter import flags_read_by
    index = {insn.address: k for k, insn in enumerate(instructions)}
    bits, seen, maybe = set(), set(), False
    work = [(start, frozenset("ZCSOP"))]
    while work:
        k, live = work.pop()
        while True:
            if budget <= 0:
                return "".join(b for b in "ZCSOP" if b in bits), True
            if (k, live) in seen:
                break
            seen.add((k, live))
            budget -= 1
            if k is None or k >= len(instructions):
                maybe = True                    # leaves or runs off the body
                break
            insn = instructions[k]
            m = insn.mnemonic
            base = m.split()[-1] if m else m
            nxt = k + 1
            read = flags_read_by(m)
            if m in _CARRY_READERS:
                read = "C"
            bits.update(b for b in read if b in live)
            if insn.is_ret or insn.is_call:
                break
            if m in _FULL_SETTERS or m in ("adc", "sbb", "rcl", "rcr"):
                break
            if insn.is_cond_jump or m in ("jecxz", "jcxz", "loop", "loope",
                                          "loopne"):
                if insn.jump_target in index:
                    work.append((index[insn.jump_target], live))
                else:
                    maybe = True
            elif m == "jmp":
                nxt = index.get(insn.jump_target)
            elif m in _PARTIAL_SETTERS:
                live = frozenset(b for b in live if b in _PARTIAL_SETTERS[m])
                if not live:
                    break
            elif m in _KNOWN_WRITERS or m.startswith(("cmps", "scas", "repe", "repne")):
                break
            elif not (read or m == "int3" or _keeps_flags(m)
                      or base.startswith(("movs", "stos", "lods"))):
                maybe = True                    # not known: it may read them
                break
            k = nxt
    return "".join(b for b in "ZCSOP" if b in bits), maybe


def _entry_flag_reads(instructions):
    """Flags the code from an entry reads before it sets any; '' when none."""
    return _flags_read_ahead(instructions)[0]


def write_if_changed(path, text):
    """Write text to path only when it differs from what is already there.

    Every regen rewrites all 54 chunks of generated C. If the bytes are
    identical the mtime bump still forces the compiler to redo the whole
    365 MB at /O2, which is minutes of a saturated box for a one-function
    change. Comparing first makes an unchanged chunk free.

    Returns True if the file was written.
    """
    try:
        with open(path, "r", encoding="utf-8") as f:
            if f.read() == text:
                return False
    except OSError:
        pass
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)
    return True


# ── Guest registers held in C locals ──────────────────────────────────────
#
# The guest registers (g_eax .. g_esp, g_mm0 .. g_mm7) and the x87 stack
# (g_fp_stack, g_fp_top) live in the thread's register block. That block is
# the state other code sees: the function's callers and callees, the
# interrupt and exception paths, and the next guest thread at a hand-over.
# Inside a straight stretch of this function nobody else looks, so the passes
# below give the registers it names C locals of the same name, which the host
# compiler can keep in host registers.
#
# The locals are loaded right after the RECOMP_PREEMPT() line, the boundary
# between the entry prologue and the body; only the lines after it are
# rewritten. From there a local is the valid copy until control leaves for
# other guest code (a call, a tail call, a runtime service) or the function
# returns. Each of those points first writes the locals back into the block;
# after a call returns, the block is the valid copy again and the locals are
# reloaded from it. _unmacro_localized then lets the locals shadow the
# register macros.
#
# The three passes run in a fixed order, each on the previous one's output:
# the MMX leaf pass, the x87 top pass, the integer pass. The spellings below
# are the generated C they look for.

_UNICODE_WORD = re.compile(r"\w+")
_ASCII_WORD = re.compile(r"[A-Za-z0-9_]+")
_SUB_NAME = re.compile(r"sub_[0-9A-Fa-f]+(?:_gen)?")
_SPACES_THEN_PAREN = re.compile(r"\s*\(")

# Registers in x86 encoding order; the passes declare them in this order.
_ENCODING_ORDER = ("eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi")
# ebp is always a C local of the function already; esp is not cached in a
# leaf, where interrupt delivery pushes through the block's copy.
_LEAF_INT_REGS = tuple(r for r in _ENCODING_ORDER if r not in ("esp", "ebp"))
_INT_LOCAL_REGS = _LEAF_INT_REGS + ("esp",)
_LEAF_MMX_REGS = tuple(f"mm{k}" for k in range(8))


_GENERAL_REGISTERS = frozenset(_ENCODING_ORDER)

# Implicit register effects of the register-stack pair (both spellings):
# the save reads all eight registers, the restore writes all eight.
_REGISTER_STACK_OPS = {"pushal": "reads", "pushad": "reads",
                       "popal": "writes", "popad": "writes"}
_TOUCHES_EVERY_REGISTER = frozenset(_REGISTER_STACK_OPS)
_RELOADS_EVERY_REGISTER = frozenset(m for m, effect in _REGISTER_STACK_OPS.items()
                                    if effect == "writes")


def _local_c_type(reg):
    return "RecompMmx" if reg.startswith("mm") else "uint32_t"


# Statements after which other guest code has run, by effect. A regex built
# from these finds where a statement that needs synchronization starts.
_ENTERS_GUEST_FUNCTION = ("RECOMP_ABI_CALL(", "RECOMP_ICALL", "RECOMP_ITAIL")
_ENTERS_RUNTIME_SERVICE = ("RECOMP_UNIMPL(", "RECOMP_SPIN_HINT",
                           "recomp_debug_service(", "xbe_entry_point(")
_DIRECT_SUB_CALL = r"(?<![A-Za-z0-9_])sub_[0-9A-Fa-f]{8}(?:_gen)? *\( *\)"


def _sync_points(*spelling_groups):
    spellings = [re.escape(s) for group in spelling_groups for s in group]
    return re.compile("|".join(spellings + [_DIRECT_SUB_CALL]))


# The integer registers are guest-visible to every callee and to the runtime
# services; the x87 top only to guest functions (the services do not use
# the x87 stack).
_INT_SYNC_POINTS = _sync_points(_ENTERS_GUEST_FUNCTION, _ENTERS_RUNTIME_SERVICE)
_X87_CALLS_NEEDING_TOP_SYNC = _sync_points(_ENTERS_GUEST_FUNCTION)

# Effects that read or replace guest state behind the locals' back: the pass
# that would cache that state does not run at all.
_NONLOCAL_CONTROL = ("setjmp", "longjmp", "RECOMP_SEH")
_X87_STATE_TRANSFER = ("recomp_fsave", "recomp_frstor", "recomp_fxsave",
                       "recomp_fxrstor", "recomp_fldenv", "recomp_fstenv")
_X87_STACK_NAMES = frozenset({"fp_push", "fp_pop", "fp_top", "fp_st", "fp_st1",
                              "g_fp_stack"})

# Instructions a leaf may contain besides ret and branches inside itself.
_LEAF_INT_OPS = frozenset({
    # data movement and address arithmetic
    "mov", "movzx", "movsx", "lea", "push", "pop",
    # arithmetic and comparison
    "add", "sub", "inc", "dec", "neg", "cmp",
    # logic
    "and", "or", "xor", "not", "test",
    # shifts
    "shl", "sal", "shr", "sar",
    "nop"})
# The pand/pandn/por/pxor logic ops come in with the binary registry.
_LEAF_MMX_OPS = frozenset({
    *Lifter._MMX_BINARY, *Lifter._MMX_SHIFT, "movq", "movd", "emms"})
# Operand text naming state that a leaf's locals would not cover.
_LEAF_FOREIGN_OPERANDS = ("xmm", "fs:", "gs:", "st(")


def _words(text):
    return set(_UNICODE_WORD.findall(text))


def _return_spans(line):
    """(start, end) of each `return;` statement of a line."""
    return [(m.start(), m.end() + 1) for m in _UNICODE_WORD.finditer(line)
            if m.group() == "return" and line.startswith(";", m.end())]


def _has_return(text):
    return bool(_return_spans(text))


def _write_back_at_returns(line, write_back):
    """Each `return;` becomes `{ <write_back> return; }`."""
    pieces = []
    copied = 0
    for start, end in _return_spans(line):
        pieces.append(line[copied:start])
        pieces.append("{ " + write_back + " return; }")
        copied = end
    pieces.append(line[copied:])
    return "".join(pieces)


def _calls_a_sub(text):
    """A call through a sub_ name, also one split over lines."""
    for name in _ASCII_WORD.finditer(text):
        if (_SUB_NAME.fullmatch(name.group())
                and _SPACES_THEN_PAREN.match(text, name.end())):
            return True
    return False


def _uses_x87_stack(text):
    return any(name in _X87_STACK_NAMES for name in _ASCII_WORD.findall(text))


def _paren_partners(line):
    """Map the index of each closed `(` of the line to the index of the `)`
    that closes it. Unclosed `(` and stray `)` have no entry."""
    partners = {}
    unclosed = []
    for i, ch in enumerate(line):
        if ch == "(":
            unclosed.append(i)
        elif ch == ")" and unclosed:
            partners[unclosed.pop()] = i
    return partners


def _guest_call_statements(line, sync_points):
    """(start, end) of each complete statement a sync point begins, in line
    order. The statement runs from the sync point to just past the first `;`
    after the `)` that closes the first `(` at or after it; a statement
    whose `(` or `;` is not on this line is left out."""
    partners = _paren_partners(line)
    for point in sync_points.finditer(line):
        close_at = partners.get(line.find("(", point.start()))
        if close_at is None:
            continue
        semicolon = line.find(";", close_at)
        if semicolon >= 0:
            yield point.start(), semicolon + 1


def _sync_around_guest_calls(line, sync_points, write_back, read_back):
    """Write the locals back before each return and each statement that
    enters other guest code, and read them back after such a statement.

    All statement boundaries are taken from the line as it is; the new line
    is then assembled left to right from its text between those boundaries.
    Where a statement ends right where the next begins, the read-back comes
    first, then the write-back; statements ending at the same place (one
    nested in another's arguments) put their read-backs in line order.
    Lines the translator emits keep every nested call inside the argument
    list of the enclosing one, so no boundary falls inside inserted text.
    """
    if write_back:
        line = _write_back_at_returns(line, write_back)
    statements = list(_guest_call_statements(line, sync_points))
    inserted_at = {}
    for _, end in statements:
        inserted_at.setdefault(end, []).append(" " + read_back)
    for start, _ in statements:
        inserted_at.setdefault(start, []).append(write_back + " ")
    pieces = []
    copied = 0
    for at in sorted(inserted_at):
        pieces.append(line[copied:at])
        pieces.extend(inserted_at[at])
        copied = at
    pieces.append(line[copied:])
    return "".join(pieces)


def _rebuild(lines, body_start, head, rewrite_line, tail=()):
    """The prologue up to the boundary, the new declaration lines, every body
    line through rewrite_line, then the tail lines."""
    body = lines[body_start + 1:]
    return (lines[:body_start + 1] + list(head)
            + [rewrite_line(line) for line in body] + list(tail))


def _body_text(lines, body_start):
    return "\n".join(lines[body_start + 1:])


def _is_mmx_leaf(instructions, start, end):
    """Calls nothing, branches only inside [start, end), and uses nothing
    but the integer and MMX instructions the leaf locals cover."""
    for insn in instructions:
        if any(t in (insn.op_str or "") for t in _LEAF_FOREIGN_OPERANDS):
            return False
        m = insn.mnemonic
        if m == "ret":
            continue
        if insn.is_branch:
            t = insn.jump_target
            if t is None or not (start <= t < end):
                return False
            continue
        if m not in _LEAF_INT_OPS and m not in _LEAF_MMX_OPS:
            return False
    return True


def _cache_mmx_leaf_registers(lines, body_start, instructions, start, end):
    """In an MMX leaf every register it names stays in a local for the whole
    body. A leaf leaves only through `return;`, so that is the one place the
    locals are written back; nothing is appended at the end."""
    if body_start is None or not _is_mmx_leaf(instructions, start, end):
        return lines
    text = _body_text(lines, body_start)
    if "RECOMP_ICALL" in text or "RECOMP_SPIN" in text or _calls_a_sub(text):
        return lines
    named = _words(text)
    cached = [r for r in _LEAF_INT_REGS + _LEAF_MMX_REGS if r in named]
    if not any(r in _LEAF_MMX_REGS for r in cached) or not _has_return(text):
        return lines
    head = [f"    {_local_c_type(r)} g_{r} = recomp_leaf_ld_{r}(); "
            "/* leaf: register in a local */" for r in cached]
    write_back = " ".join(f"recomp_leaf_st_{r}(g_{r});" for r in cached)
    return _rebuild(lines, body_start, head,
                    lambda line: _write_back_at_returns(line, write_back))


def _cache_x87_top(lines, body_start):
    """The x87 stack base and top in locals. Only the top changes, so it is
    the value written back for guest calls and returns and reloaded after
    calls; the stack slots themselves stay in the register block."""
    if body_start is None:
        return lines
    text = _body_text(lines, body_start)
    if not _uses_x87_stack(text):
        return lines
    if any(s in text for s in _NONLOCAL_CONTROL + _X87_STATE_TRANSFER):
        return lines
    write_back = "recomp_fp_top_st(g_fp_top);"
    read_back = "g_fp_top = recomp_fp_top_ld();"
    head = ["    double *const g_fp_stack = recomp_fp_base(); "
            "int g_fp_top = recomp_fp_top_ld(); /* x87 top in a local */"]
    tail = ["    recomp_fp_top_st(g_fp_top); /* x87 top back at the end */"]
    return _rebuild(lines, body_start, head,
                    lambda line: _sync_around_guest_calls(
                        line, _X87_CALLS_NEEDING_TOP_SYNC, write_back, read_back),
                    tail)


def _cache_int_registers(lines, body_start):
    """The integer registers a function names in locals. They are written
    back for every call, runtime service and return, reloaded after calls,
    and written back once more where control falls off the end."""
    if body_start is None:
        return lines
    text = _body_text(lines, body_start)
    if "leaf: register in a local" in text:
        return lines
    if any(s in text for s in _NONLOCAL_CONTROL):
        return lines
    named = _words(text)
    cached = [r for r in _INT_LOCAL_REGS if r in named]
    if not cached:
        return lines
    write_back = " ".join(f"recomp_leaf_st_{r}(g_{r});" for r in cached)
    read_back = " ".join(f"g_{r} = recomp_leaf_ld_{r}();" for r in cached)
    head = ["    " + " ".join(f"uint32_t g_{r} = recomp_leaf_ld_{r}();" for r in cached)
            + " /* registers in locals */"]
    tail = [f"    {write_back} /* registers back at the end */"]
    return _rebuild(lines, body_start, head,
                    lambda line: _sync_around_guest_calls(
                        line, _INT_SYNC_POINTS, write_back, read_back),
                    tail)


# Pass order and the environment switch of each ("0" turns a pass off).
_REGISTER_LOCAL_PASSES = (
    ("RECOMP_LEAF_LOCALS",
     lambda lines, at, insns, start, end:
         _cache_mmx_leaf_registers(lines, at, insns, start, end)),
    ("RECOMP_X87_LOCALS",
     lambda lines, at, insns, start, end: _cache_x87_top(lines, at)),
    ("RECOMP_REG_LOCALS",
     lambda lines, at, insns, start, end: _cache_int_registers(lines, at)),
)


def _cache_registers_in_locals(lines, body_start, instructions, start, end):
    """Run the enabled register-local passes in order. body_start is the
    index of the RECOMP_PREEMPT() line, recorded when it was emitted; every
    pass keeps the lines up to it in place, so it holds for all three."""
    if lines[body_start].strip() != "RECOMP_PREEMPT();":
        raise AssertionError("register-local passes: body boundary moved")
    for switch, run in _REGISTER_LOCAL_PASSES:
        if os.environ.get(switch, "1") != "0":
            lines = run(lines, body_start, instructions, start, end)
    return lines


# _unmacro_localized finds the locals by the declarations the passes above
# emit (`<type> g_<reg> = recomp_<loader>();`).
_LOCAL_REG_DECL_RE = None


def _unmacro_localized(lines):
    """Let a function's register locals shadow the register names again.

    The register-local passes name their locals g_eax, g_fp_top and so on
    on purpose: every expression that already says g_<reg> (the eax macro,
    the header's macros, the lifter's own output) then uses the local with no
    rewriting. But recomp_cpu.h defines those names as macros for fields of
    the thread's register block, and a C declaration cannot shadow a macro:
    `uint32_t g_eax = ...` would expand into a declaration of a struct
    field. So each name a function declares is #undef'd after the
    pre-emption point, before the declarations, and #define'd back to the
    recomp_cpu.h text at the function's end, so the functions after it see
    the register block again. The recomp_leaf_ld_/st_ and recomp_fp_* helpers
    are functions defined in the header and keep reaching the block.

    Returns (lines, restore): the lines to put before the closing brace.
    """
    import re
    global _LOCAL_REG_DECL_RE
    if _LOCAL_REG_DECL_RE is None:
        _LOCAL_REG_DECL_RE = re.compile(
            r"(?:uint32_t|int|RecompMmx|double \*const) (g_[a-z0-9_]+) = "
            r"recomp_(?:leaf_ld_[a-z0-9]+|fp_base|fp_top_ld)\(\);")
    at = None
    names = []
    for i, line in enumerate(lines):
        if at is None:
            if line.strip() == "RECOMP_PREEMPT();":
                at = i
            continue
        for m in _LOCAL_REG_DECL_RE.finditer(line):
            if m.group(1) not in names:
                names.append(m.group(1))
    if not names:
        return lines, []
    undef = [f"#undef {n}" for n in names]
    restore = [f"#define {n} (g_recomp_cpu.r_{n[2:]})" for n in names]
    return lines[:at + 1] + undef + lines[at + 1:], restore


def _fixup_icall_esp_save(lines):
    """
    Post-process generated C lines to insert _icall_esp save points.

    When RECOMP_ICALL_SAFE is used, we need to save g_esp BEFORE any
    args are pushed so the macro can restore it on lookup failure.

    Scans backwards from each RECOMP_ICALL_SAFE line to find consecutive
    PUSH32 lines (the arg pushes), then inserts a save before the first.

    A push of a callee-saved register can be either the function saving it or
    an argument that happens to live in it, and the two need telling apart:
    absorbing a save makes the failure path rewind g_esp over the function's
    own frame, and the epilogue then pops its registers from too high -- silent
    caller corruption. Leaving an argument behind is the mirror image, and
    shifts the epilogue the other way.

    Push and pop counts separate them. A register popped at least as often as
    it is pushed is restored on every path out, so a push of it is a save and
    the argument run ends there -- "at least", not "exactly", because a
    function with several epilogues pops once per return path. A register
    pushed more often than it is popped has a push nobody restores -- an
    argument -- and the run absorbs it as before.

    Where that is still ambiguous, stopping early is the safer error: it
    under-rewinds, which surfaces as the detectable "epilogue never ran" leak,
    rather than as a caller silently carrying a wrong register.
    """
    import re
    saves = tuple(
        "PUSH32(esp, %s)" % reg
        for reg in ("ebx", "esi", "edi", "ebp")
        if 0 < sum("PUSH32(esp, %s)" % reg in line for line in lines)
        <= sum("POP32(esp, %s)" % reg in line for line in lines)
    )
    result = []
    # Find indices of all ICALL_SAFE lines
    icall_indices = []
    for i, line in enumerate(lines):
        if 'RECOMP_ICALL_SAFE(' in line or 'RECOMP_ICALL_SAFE_AT(' in line:
            icall_indices.append(i)

    if not icall_indices:
        return lines  # nothing to do

    # For each ICALL, determine where to insert the save
    insert_before = set()  # map: line_index → True (insert save before this line)
    for icall_idx in icall_indices:
        # The ICALL line itself is "PUSH32(esp, <retva>); RECOMP_ICALL_SAFE(...)"
        # Look backwards for consecutive lines containing PUSH32(esp,
        first_push_idx = icall_idx
        j = icall_idx - 1
        while j >= 0:
            stripped = lines[j].strip()
            # Skip blank lines
            if not stripped:
                j -= 1
                continue
            # A completed direct call ends the argument run, and must be tested
            # before the generic PUSH32 check below: a direct call is emitted as
            # "PUSH32(esp, <retva>); name();" on one line, so it also looks like
            # an argument push. Treating it as one put the _icall_esp save
            # *before* the direct call, and an ICALL that then failed rewound
            # g_esp over a call that had already returned.
            if '/* call 0x' in stripped:
                break
            # A saved callee-saved register belongs to this function's frame,
            # not to the call's arguments; the run ends here.
            if any(stripped.startswith(save) for save in saves):
                break
            # Check if this is a PUSH32 line (arg push)
            if stripped.startswith('PUSH32(esp,'):
                first_push_idx = j
                j -= 1
                continue
            # Check if this is a non-push instruction that could be part of
            # arg evaluation (e.g., "eax = MEM32(...);") - these are interleaved
            # with pushes in the x86 code. We need to look past them.
            # Stop at labels, gotos, other control flow, or other ICALL lines.
            if (re.match(r'^loc_[0-9A-Fa-f]+:', stripped) or
                'goto ' in stripped or
                'RECOMP_ICALL' in stripped or
                'return;' in stripped or
                stripped.startswith('if (') or
                stripped.startswith('POP32(')):
                break
            # It's an interleaved computation - skip past it
            j -= 1
            continue

        insert_before.add(first_push_idx)

    # Build result with saves inserted
    for i, line in enumerate(lines):
        if i in insert_before:
            # Determine indentation from the current line
            indent = line[:len(line) - len(line.lstrip())]
            result.append(f"{indent}{{ uint32_t _icall_esp = g_esp;")
        result.append(line)
        if 'RECOMP_ICALL_SAFE(' in line or 'RECOMP_ICALL_SAFE_AT(' in line:
            indent = line[:len(line) - len(line.lstrip())]
            result.append(f"{indent}}}")

    return result


# The x87 stack accessors the lifter's output is written against. Module-level
# so tools/conformance emits byte-identical macros: a harness with its own copy
# would still pass after these changed, which is the dangerous direction.
FP_STACK_MACROS = [
    "    #define fp_push(v) do { double _fp_value = (v); \\",
    "        g_fp_top = (g_fp_top + 7u) & 7u; \\",
    "        g_fp_stack[g_fp_top] = _fp_value; } while (0)",
    "    #define fp_pop() (g_fp_top = (g_fp_top + 1u) & 7u)",
    "    #define fp_top() g_fp_stack[g_fp_top]",
    "    #define fp_st(i) g_fp_stack[(g_fp_top + (i)) & 7u]",
    "    #define fp_st1() fp_st(1)",
]

FP_STACK_UNDEFS = [
    "    #undef fp_push",
    "    #undef fp_pop",
    "    #undef fp_top",
    "    #undef fp_st",
    "    #undef fp_st1",
]



def xbe_title(xbe_data, xbe_path):
    """Human-readable title for generated-file banners.

    Read from the XBE certificate so the output names the game it came from.
    These banners used to be hardcoded to "Burnout 3: Takedown" -- the toolkit
    grew out of that title -- so every other game's generated C claimed to be
    Burnout 3. Falls back to the file's basename if the certificate cannot be
    read; a banner is cosmetic and must never fail a build.
    """
    try:
        base = struct.unpack_from("<I", xbe_data, 0x104)[0]
        cert_va = struct.unpack_from("<I", xbe_data, 0x118)[0]
        off = cert_va - base + 0x0C
        name = xbe_data[off:off + 80].decode("utf-16-le").partition(chr(0))[0].strip()
        if name:
            return name
    except Exception:
        pass
    return os.path.splitext(os.path.basename(xbe_path))[0]


def _seh_prologs_of(lifter):
    """Every __SEH_prolog address a lifter knows about, as a set.

    Reads SEH_PROLOGS when present and falls back to the scalar SEH_PROLOG,
    so a lifter stub that only sets the old attribute still works -- the test
    suite builds exactly such a stub, and so may callers outside this repo.
    """
    prologs = getattr(lifter, "SEH_PROLOGS", None)
    if prologs:
        return set(prologs)
    one = getattr(lifter, "SEH_PROLOG", None)
    return {one} if one is not None else set()


def load_coalescences(path):
    """Read explicit, title-local owner bounds; never guess omitted starts."""
    with open(path, encoding="utf-8") as stream:
        entries = json.load(stream)
    fields = {"start", "end", "coalesce_starts"}

    def address(value):
        if not isinstance(value, str) or not value.startswith("0x"):
            raise ValueError(f"{path}: expected a hexadecimal address string")
        number = int(value, 16)
        if not 0 <= number <= 0xFFFFFFFF:
            raise ValueError(f"{path}: address is outside the 32-bit range")
        return number

    if not isinstance(entries, list):
        raise ValueError(f"{path}: expected an array of coalescence entries")
    parsed = []
    for entry in entries:
        if (not isinstance(entry, dict) or set(entry) != fields
                or not isinstance(entry["coalesce_starts"], list)):
            raise ValueError(f"{path}: expected start, end and coalesce_starts")
        parsed.append({
            "start": address(entry["start"]),
            "end": address(entry["end"]),
            "coalesce_starts": [address(item) for item in entry["coalesce_starts"]],
        })
    return parsed


# Instructions that read or define EFLAGS, for checking what a recovered
# entry expects from its caller. Anything unlisted is treated as neither.
_FLAG_READERS = frozenset({
    "adc", "sbb", "rcl", "rcr", "pushf", "pushfd", "lahf", "into", "salc",
})
_FLAG_WRITERS = frozenset({
    "add", "sub", "cmp", "test", "and", "or", "xor", "inc", "dec", "neg",
    "shl", "sal", "shr", "sar", "mul", "imul", "bsf", "bsr", "bt", "bts",
    "btr", "btc", "cmpxchg", "xadd", "popf", "popfd", "sahf", "comiss",
    "ucomiss", "comisd", "ucomisd", "fcomi", "fcomip", "fucomi", "fucomip",
})


class FunctionTranslator:
    """Translates individual x86 functions to C source code."""

    STRONG_ENTRY_METHODS = frozenset({
        "entry_point", "call_target", "indirect_call_slot",
        "seed_vtable_thunk", "static_indirect_table",
        "prologue", "prologue_alt",
        "tail_jump_target", "tail_jump_alias",
        "imm_ref_target", "data_ptr_target",
        "external_coalescence",
    })

    def __init__(self, xbe_data, func_db, label_db=None, classification_db=None,
                 abi_db=None, seh_prolog=None, seh_epilog=None,
                 setjmp_fn=None, longjmp_fn=None,
                 trace_functions=None, force_returns=None, icall_sites=None):
        """
        xbe_data: bytes - raw XBE file contents
        icall_sites: dict - call-site VA -> [target VAs] a recorded run saw
                     that site reach (tools.recomp.icall_feedback merge)
        func_db: dict - addr → function info from functions.json
        label_db: dict - addr → name from labels.json
        classification_db: dict - addr → classification from identified_functions.json
        abi_db: dict - addr → ABI info from abi_functions.json
        seh_prolog/seh_epilog: override the detected SEH helper addresses
        """
        self.xbe_data = xbe_data
        self.func_db = func_db
        self.icall_sites = dict(icall_sites or {})
        self.label_db = label_db or {}
        self.classification_db = classification_db or {}
        self.abi_db = abi_db or {}
        self.trace_functions = set(trace_functions or ())
        self.force_returns = dict(force_returns or {})
        self.disasm = Disassembler()
        # Join consumers left on the `_flags` fallback (one line each), and
        # the count of other fallbacks (no flag state at all).
        self.flag_join_warnings = []
        self.flag_fallbacks = 0
        # Shifts/rotates by CL that keep the previous setter's flags for a count of 0, and the ones that cannot.
        self.shift_zero_kept = 0
        self.shift_zero_misses = []
        self._call_flags = None     # (flag_in, exporters): _plan_call_flags
        self.lifter = Lifter(func_db=func_db, label_db=label_db, abi_db=abi_db,
                             xbe_data=xbe_data, seh_prolog=seh_prolog,
                             setjmp_fn=setjmp_fn, longjmp_fn=longjmp_fn,
                             seh_epilog=seh_epilog)
        self.owned_function_starts = set()
        self.recovered_function_starts = set()
        self.coalesced_function_starts = set()
        self.protected_function_starts = set()
        self.jump_table_entry_starts = set()
        self.switch_extent_starts = set()
        self._recovered_cfg = {}
        self._ownership_ready = False

    def discover_static_indirect_targets(self, *, coalescing=False):
        """Recover function entries from bounded static callback tables."""
        original_starts = sorted(self.func_db)
        recovered_callers = {}

        for caller, func_info in list(self.func_db.items()):
            end = func_info.get("end", caller)
            recovered = self._recovered_cfg.get(caller)
            if recovered and recovered.get("instructions"):
                end = recovered.get("end", end)
                instructions = recovered["instructions"]
            else:
                raw_bytes = self._read_func_bytes(caller, end)
                if not raw_bytes:
                    continue
                instructions = self.disasm.disassemble_function(
                    raw_bytes, caller, end)
            for lower, upper in self._find_static_indirect_ranges(instructions):
                targets = self._read_static_callback_table(
                    lower, upper, original_starts)
                if targets is None:
                    continue
                for target in targets:
                    if target in self.func_db:
                        if coalescing:
                            callers = {
                                int(value, 16) if isinstance(value, str) else value
                                for value in self.func_db[target].get("called_by") or []
                            }
                            callers.add(caller)
                            self.func_db[target]["called_by"] = [
                                f"0x{value:08X}" for value in sorted(callers)]
                        continue
                    if coalescing:
                        index = bisect.bisect_right(original_starts, target)
                        if index:
                            owner = original_starts[index - 1]
                            if (owner in self.coalesced_function_starts
                                    and target < self.func_db[owner]["end"]):
                                raise ValueError(
                                    f"Static callback 0x{target:08X} lies inside "
                                    f"coalesced function 0x{owner:08X}")
                    recovered_callers.setdefault(target, set()).add(caller)

        for target, callers in sorted(recovered_callers.items()):
            next_index = bisect.bisect_right(original_starts, target)
            if next_index == 0 or next_index >= len(original_starts):
                continue
            previous = self.func_db[original_starts[next_index - 1]]
            next_start = original_starts[next_index]
            next_func = self.func_db[next_start]
            if previous.get("end", previous["_addr"]) > target:
                continue
            section = next_func.get("section", "")
            if section in (".rdata", ".data"):
                continue

            raw_bytes = self._read_func_bytes(target, next_start)
            if not raw_bytes:
                continue
            instructions = self.disasm.disassemble_function(
                raw_bytes, target, next_start)
            if not instructions or not any(insn.is_ret for insn in instructions):
                continue

            self.func_db[target] = {
                "_addr": target,
                "start": f"0x{target:08X}",
                "end": next_start,
                "size": next_start - target,
                "name": self.label_db.get(target, f"sub_{target:08X}"),
                "section": section,
                "confidence": 0.9,
                "detection_method": "static_indirect_table",
                "num_instructions": len(instructions),
                "has_prologue": self._func_has_prologue(instructions),
                "calls_to": [],
                "called_by": sorted(callers),
            }
            self.recovered_function_starts.add(target)

        return self.recovered_function_starts

    def coalesce_function(self, target, end, expected_starts):
        """Merge an explicitly named set of false interior function starts.

        A false split can lose flags or turn a back-edge into host recursion.
        Require the exact interior-start census, no independent entry evidence,
        and a decoded CFG covering the requested extent without gaps. Reject
        mismatches before changing any function metadata.
        """
        self._call_flags = None     # the bodies change: plan again
        def reject(reason):
            raise ValueError(
                f"Invalid recovery coalescence "
                f"0x{target:08X}->0x{end:08X}: {reason}")

        if self._ownership_ready:
            reject("coalesce before discovering CFG ownership")
        if target not in self.func_db:
            reject("start is not a detected function")
        if end <= target:
            reject("end does not follow start")

        if self.func_db[target].get("end", target) > end:
            reject("requested end shrinks the existing owner")
        if any(start < target and info.get("end", start) > target
               for start, info in self.func_db.items()):
            reject("preceding function overlaps the requested owner")
        sections = [section for section in _config._SECTIONS
                    if section.is_code and section.va <= target
                    and end <= section.va + section.va_size
                    and end <= section.va + section.raw_size]
        if not sections:
            reject("extent is not backed by one code section")

        expected = list(expected_starts)
        if (not expected or expected != sorted(set(expected))
                or any(start <= target or start >= end
                       for start in expected)):
            reject("coalesce_starts must be sorted unique interior starts")
        actual = sorted(
            start for start in self.func_db if target < start < end)
        if actual != expected:
            formatted = ", ".join(f"0x{start:08X}" for start in actual)
            reject(f"current interior starts are [{formatted}]")
        protected = [start for start in actual
                     if start in self.protected_function_starts]
        if protected:
            reject(
                f"interior start 0x{protected[0]:08X} is protected by manual code")
        strong = [start for start in actual
                  if self._is_strong_entry(self.func_db[start], start)]
        if strong:
            reject(
                f"interior start 0x{strong[0]:08X} has independent evidence")
        overruns = [
            start for start in actual
            if self.func_db[start].get("end", start) > end
        ]
        if overruns:
            reject(f"interior function 0x{overruns[0]:08X} crosses end")

        # Decode through the gap before the next detected function. A local
        # jump table may begin exactly at ``end``; its entries are analysis
        # input, not bytes owned by the coalesced function. The exact tiling
        # checks below still fail closed if decoded code reaches past ``end``.
        current_starts = sorted(self.func_db)
        next_index = bisect.bisect_left(current_starts, end)
        analysis_end = min(sections[0].va + sections[0].raw_size,
                           sections[0].va + sections[0].va_size)
        if next_index < len(current_starts):
            analysis_end = min(analysis_end, current_starts[next_index])
        recovered = self._recover_cfg(
            target, analysis_end, set(), set(), coalescing=True)
        if recovered is None:
            reject("could not decode CFG")
        instructions, jump_tables, _ = recovered
        # Padding can close coverage gaps, but must not become an executable
        # predecessor that discards flags at the following real block.
        padding = self._alignment_padding_gaps(target, end, instructions)
        for lower, upper in self._find_static_indirect_ranges(instructions):
            callbacks = self._read_static_callback_table(
                lower, upper, current_starts)
            if callbacks and any(target < callback < end for callback in callbacks):
                reject("interior start is a callback from the requested owner")
        if any(instruction.is_call and instruction.call_target in actual
               for instruction in instructions):
            reject("interior start is called from the requested owner")
        if any(instruction.mnemonic == "jmp" and not instruction.jump_target
               and instruction.operands
               and instruction.operands[0].type == "mem"
               and instruction.operands[0].mem_seg == "fs"
               for instruction in instructions):
            reject("segmented indirect jump cannot prove local ownership")
        computed_jump_edges = self._computed_jump_edges(
            instructions, target, end, jump_table_targets=jump_tables)
        _, indirect_calls = self._indirect_code_refs(
            instructions, target, end, proof_mode=True,
            return_call_refs=True, computed_jump_edges=computed_jump_edges)
        if indirect_calls.intersection(actual):
            reject("interior start is called from the requested owner")
        if not instructions or instructions[0].address != target:
            reject("CFG does not start at the requested start")
        covered_end = target
        for instruction in instructions:
            if covered_end in padding and instruction.address > covered_end:
                covered_end = instruction.address
            if instruction.address > covered_end:
                gap = self._read_func_bytes(covered_end, instruction.address)
                for table_va, targets in jump_tables.items():
                    table = b"".join(struct.pack("<I", t) for t in targets)
                    offset = gap.find(table) if gap is not None else -1
                    while offset >= 0:
                        table_start = covered_end + offset
                        table_end = table_start + len(table)
                        before = (table_start == covered_end
                                  or self._is_alignment_padding_range(
                                      covered_end, table_start))
                        after = (table_end == instruction.address
                                 or self._is_alignment_padding_range(
                                     table_end, instruction.address))
                        if (table_start <= table_va < table_end
                                and (table_va - table_start) % 4 == 0
                                and before and after):
                            covered_end = instruction.address
                            break
                        offset = gap.find(table, offset + 1)
                    if covered_end == instruction.address:
                        break
            if instruction.address != covered_end:
                reject(f"CFG gap at 0x{covered_end:08X}")
            if instruction.end_address > end:
                reject(
                    f"CFG reaches 0x{instruction.end_address:08X}, "
                    "past the requested end")
            covered_end = instruction.end_address
        if covered_end != end:
            reject(
                f"CFG covers through 0x{covered_end:08X}, not the requested "
                "end")

        existing = self.func_db[target]
        original_end = existing.get("end", target)
        for start in actual:
            del self.func_db[start]
            self._recovered_cfg.pop(start, None)
            self.owned_function_starts.discard(start)
            self.recovered_function_starts.discard(start)
        existing["end"] = end
        existing["size"] = end - target
        existing["num_instructions"] = len(instructions)
        existing["detection_method"] = "external_coalescence"
        existing["calls_to"] = sorted({
            f"0x{instruction.call_target:08X}"
            for instruction in instructions
            if instruction.is_call and instruction.call_target is not None
        })
        self._recovered_cfg[target] = {
            "end": end,
            "instructions": instructions,
            "jump_tables": jump_tables,
        }
        self.coalesced_function_starts.add(target)
        print(
            f"Coalesced detected function 0x{target:08X} from "
            f"0x{original_end:08X} to 0x{end:08X}, removing "
            f"{len(actual)} false interior starts "
            f"({len(instructions)} instructions)",
            file=sys.stderr)

    @staticmethod
    def _is_multi_byte_nop(instruction):
        """Return whether one instruction is wide alignment padding.

        An assembler aligns the next branch target with a single wide
        instruction that has no effect: an explicit multi-byte ``nop``, the
        classic ``lea reg, [reg]`` form, which reloads a register with its
        own address, or a register self-move such as MSVC's two-byte
        ``mov edi, edi``.
        """
        if instruction.size < 2:
            return False
        if instruction.mnemonic == "nop":
            return True
        if instruction.mnemonic == "mov" and len(instruction.operands) == 2:
            destination, source = instruction.operands
            return (destination.type == "reg" and source.type == "reg"
                    and destination.reg == source.reg)
        if instruction.mnemonic != "lea" or len(instruction.operands) != 2:
            return False
        destination, source = instruction.operands
        return (destination.type == "reg" and source.type == "mem"
                and source.mem_base == destination.reg
                and not source.mem_index and source.mem_disp == 0)

    def _alignment_padding_gaps(self, target, end, instructions):
        """Return gap starts that hold a wide alignment no-op sequence.

        A decode gap is only treated as padding when the bytes at the coverage
        stop must start with a multi-byte no-op, contain only no-ops, and end
        precisely where the decode picks up again. Real unreached code fails
        that test, so this cannot invent a body: it only identifies padding
        the assembler inserted before an already reachable branch target.
        """
        covered = {}
        for instruction in instructions:
            covered[instruction.address] = instruction.end_address
        addresses = sorted(covered)
        resume = set(addresses)
        gaps = set()
        cursor = target
        for address in addresses:
            if address > cursor:
                if cursor >= end:
                    break
                raw_gap = self._read_func_bytes(cursor, end)
                decoded = (
                    self.disasm.disassemble_function(raw_gap, cursor, end)
                    if raw_gap else None)
                if decoded and self._is_multi_byte_nop(decoded[0]):
                    padding_end = cursor
                    for instruction in decoded:
                        if (instruction.address != padding_end
                                or instruction.end_address > address
                                or (instruction.mnemonic != "nop"
                                    and not self._is_multi_byte_nop(
                                        instruction))):
                            break
                        padding_end = instruction.end_address
                        if padding_end == address:
                            if address in resume:
                                gaps.add(cursor)
                            break
            cursor = max(cursor, covered[address])
        return gaps

    def _is_alignment_padding_range(self, start, end):
        """Return whether an exact byte range is proven alignment padding."""
        raw = self._read_func_bytes(start, end)
        if not raw:
            return False
        decoded = self.disasm.disassemble_function(raw, start, end)
        if not decoded or not self._is_multi_byte_nop(decoded[0]):
            return False
        cursor = start
        for instruction in decoded:
            if (instruction.address != cursor or instruction.end_address > end
                    or (instruction.mnemonic != "nop"
                        and not self._is_multi_byte_nop(instruction))):
                return False
            cursor = instruction.end_address
        return cursor == end

    @staticmethod
    def _find_static_indirect_ranges(instructions, max_bytes=0x10000):
        """Find immediate-backed ranges in functions that call a register."""
        constants = {}
        ranges = set()
        has_indirect_call = False

        for insn in instructions:
            operands = insn.operands
            if (insn.mnemonic == "mov" and len(operands) >= 2
                    and operands[0].type == "reg"):
                destination = operands[0].reg
                source = operands[1]
                if source.type == "imm":
                    constants[destination] = source.imm
                elif source.type == "reg" and source.reg in constants:
                    constants[destination] = constants[source.reg]
                else:
                    constants.pop(destination, None)
            elif (insn.mnemonic == "cmp" and len(operands) >= 2
                    and operands[0].type == "reg"
                    and operands[1].type == "reg"):
                lower = constants.get(operands[0].reg)
                upper = constants.get(operands[1].reg)
                if (lower is not None and upper is not None
                        and lower < upper and lower % 4 == 0
                        and upper % 4 == 0 and upper - lower <= max_bytes):
                    ranges.add((lower, upper))
            elif (insn.is_call and insn.call_target is None
                    and operands and operands[0].type in ("reg", "mem")):
                has_indirect_call = True

        return sorted(ranges) if has_indirect_call else []

    def _read_static_callback_table(self, lower, upper, original_starts):
        """Validate and return a bounded table of static code pointers."""
        targets = []
        for entry_va in range(lower, upper, 4):
            offset = va_to_file_offset(entry_va)
            if offset is None or offset + 4 > len(self.xbe_data):
                return None
            target = struct.unpack_from('<I', self.xbe_data, offset)[0]
            if target in (0, 0xFFFFFFFF):
                continue

            index = bisect.bisect_right(original_starts, target)
            if index and self.func_db[original_starts[index - 1]].get(
                    "end", original_starts[index - 1]) > target:
                targets.append(target)
                continue
            if index == 0 or index >= len(original_starts):
                return None
            previous = self.func_db[original_starts[index - 1]]
            following = self.func_db[original_starts[index]]
            if (previous.get("section") != following.get("section")
                    or following.get("section") in (".rdata", ".data")
                    or va_to_file_offset(target) is None):
                return None
            targets.append(target)

        return targets if targets else None

    def _is_strong_entry(self, func_info, addr=None):
        """Return whether an entry has evidence independent of seed recovery."""
        if addr is None:
            addr = func_info.get("_addr")
        return bool(
            func_info.get("has_prologue")
            or func_info.get("called_by")
            or func_info.get("external_entry")
            or func_info.get("detection_method") in self.STRONG_ENTRY_METHODS
            or addr in self.coalesced_function_starts
        )

    def discover_cfg_ownership(self):
        """Reassign weak seeds reached through a split computed-jump CFG."""
        if self._ownership_ready:
            return
        self._ownership_ready = True
        self._call_flags = None     # bodies may change: plan again

        by_section = {}
        weak_by_section = {}
        for addr, info in self.func_db.items():
            section = info.get("section", "")
            if self._is_strong_entry(info, addr):
                by_section.setdefault(section, []).append(addr)
            else:
                weak_by_section.setdefault(section, []).append(addr)

        for section, strong_starts in by_section.items():
            strong_starts.sort()
            weak_starts = sorted(weak_by_section.get(section, []))
            for index, start in enumerate(strong_starts[:-1]):
                # Explicit coalescence already established this owner's exact
                # extent. Keep it as a strong boundary for neighboring owners,
                # but never use it as a seed for heuristic re-expansion.
                if start in self.coalesced_function_starts:
                    continue
                original_end = self.func_db[start].get("end", start)
                upper = strong_starts[index + 1]
                if original_end >= upper:
                    continue

                weak_index = bisect.bisect_left(weak_starts, original_end)
                if (weak_index >= len(weak_starts)
                        or weak_starts[weak_index] >= upper):
                    continue

                raw_prefix = self._read_func_bytes(start, original_end)
                if not raw_prefix:
                    continue
                prefix = self.disasm.disassemble_function(
                    raw_prefix, start, original_end)
                bridges = {
                    insn.jump_target
                    for insn in prefix
                    if (insn.is_cond_jump and insn.jump_target is not None
                        and original_end <= insn.jump_target < upper)
                }
                has_indexed_jump = any(
                    insn.is_jump and insn.jump_target is None
                    and insn.operands and insn.operands[0].type == "mem"
                    and insn.operands[0].mem_index
                    for insn in prefix)
                if not bridges or not has_indexed_jump:
                    continue

                stop_addresses = {
                    addr for addr in self.func_db if start < addr < upper
                }
                recovered = self._recover_cfg(
                    start, upper, bridges, stop_addresses)
                if recovered is None:
                    continue
                instructions, jump_tables, cfg_targets = recovered
                owned = {
                    addr for addr in weak_starts[weak_index:]
                    if addr < upper and addr in cfg_targets
                }
                if not owned:
                    continue

                self.owned_function_starts.update(owned)
                self._recovered_cfg[start] = {
                    "end": max(insn.end_address for insn in instructions),
                    "instructions": instructions,
                    "jump_tables": jump_tables,
                }

    @staticmethod
    def _indexed_jumps(instructions):
        """`jmp [reg*4 + table]` dispatches (no base register): insn list."""
        jumps = []
        for insn in instructions:
            if (insn.mnemonic != "jmp" or insn.jump_target is not None
                    or not insn.operands or insn.operands[0].type != "mem"):
                continue
            operand = insn.operands[0]
            if (operand.mem_index and not operand.mem_base
                    and operand.mem_scale == 4 and operand.mem_seg != "fs"
                    and operand.mem_disp):
                jumps.append(insn)
        return jumps

    def _switch_bounds(self, instructions):
        """{table VA: slots its range check allows} for this body's indexed
        jumps (the largest, when several dispatch through one table)."""
        by_end = {insn.end_address: insn for insn in instructions}
        bounds = {}
        for jump in self._indexed_jumps(instructions):
            count = self._switch_bound(by_end, jump)
            if count:
                table = jump.operands[0].mem_disp
                bounds[table] = max(count, bounds.get(table, 0))
        return bounds

    def _switch_bound(self, by_end, jump):
        """Entries the dispatch's own range check allows, or None.

        Walks back from the jump through straight-line code: an optional
        `movzx idx, byte [reg + map]` (a byte map: the bound is its largest
        byte plus one), a `ja`/`jae` and the `cmp reg, K` before it.
        """
        index = jump.operands[0].mem_index
        byte_map = None
        branch = None
        insn = by_end.get(jump.address)
        for _ in range(8):
            if insn is None or insn.is_terminator or insn.is_call:
                return None
            ops = insn.operands
            if (insn.mnemonic == "movzx" and len(ops) == 2 and byte_map is None
                    and branch is None and ops[0].type == "reg"
                    and ops[0].reg == index and ops[1].type == "mem"
                    and ops[1].mem_size == 1 and ops[1].mem_disp
                    and bool(ops[1].mem_base) != bool(ops[1].mem_index)):
                byte_map = ops[1].mem_disp
                index = ops[1].mem_base or ops[1].mem_index
            elif insn.mnemonic in ("ja", "jae") and branch is None:
                branch = insn.mnemonic
            elif insn.is_cond_jump:
                return None
            elif (insn.mnemonic == "cmp" and branch is not None
                    and len(ops) == 2 and ops[0].type == "reg"
                    and ops[0].reg == index and ops[1].type == "imm"):
                count = ops[1].imm + (1 if branch == "ja" else 0)
                if not 0 < count <= 4096:
                    return None
                if byte_map is None:
                    return count
                offset = va_to_file_offset(byte_map)
                if offset is None or offset + count > len(self.xbe_data):
                    return None
                return max(self.xbe_data[offset:offset + count]) + 1
            elif branch is not None and not _keeps_flags(insn.mnemonic):
                return None     # the branch reads these flags, not a cmp's
            elif insn.regs_written and index in insn.regs_written:
                return None
            insn = by_end.get(insn.address)
        return None

    def _read_switch_arms(self, table, lower, upper, count, limit):
        """Arms of a table: `count` slots when the range check gives one (all
        must land in [lower, upper), else None), otherwise the slots up to the
        first that does not (slot 0 may be an unused zero)."""
        targets = []
        slots = count if count is not None else (limit - table) // 4
        for slot in range(max(slots, 0)):
            offset = va_to_file_offset(table + 4 * slot)
            if offset is None or offset + 4 > len(self.xbe_data):
                return None if count is not None else targets
            target = struct.unpack_from('<I', self.xbe_data, offset)[0]
            if lower <= target < upper:
                targets.append(target)
            elif count is not None:
                return None
            elif not (slot == 0 and target == 0):
                break
        return targets

    def discover_switch_extents(self):
        """Extend a dispatcher over the switch arms past its detected end.

        MSVC emits a switch as dispatch, arms, shared epilogue, then the dword
        table. The function list can end the dispatcher before its table: a
        gap-prologue start after an arm's `ret`, a seed on the shared
        epilogue, or an end at the first `ret` when the table was too short to
        measure. The lifter then ends the switch at the first arm outside the
        range, and an arm that is only code inside another piece (it jumps back
        into a sibling arm) has no body to dispatch to.

        For each table placed after the dispatcher's end in the same code
        section, decode the code reachable from its arms, up to the table, and
        lift it as part of the dispatcher, with an exact table census: the
        dispatch's own range check bounds each table when it has one. An arm
        that is a manual or protected entry, or another function's real start
        (not an alias), keeps its own body and is reached through the indirect
        tail, so a replacement still applies. Nothing is removed. Fails closed
        (the function is unchanged) when an arm or a branch lands on an
        address the decode did not produce, decodes overlap, the arms run into
        the table, or the code reaches a protected entry. Returns the extended
        starts.

        Run after discover_cfg_ownership and before
        discover_jump_table_entries.
        """
        extended = set()
        for start, info in sorted(self.func_db.items()):
            end = info.get("end", start)
            if (end <= start or start in self.owned_function_starts
                    or start in self._recovered_cfg
                    or start in self.coalesced_function_starts):
                continue
            section = next((
                s for s in _config._SECTIONS
                if s.is_code and s.va <= start < s.va + s.raw_size), None)
            if section is None:
                continue
            section_end = section.va + min(section.raw_size, section.va_size)
            raw_bytes = self._read_func_bytes(start, end)
            if not raw_bytes:
                continue
            linear = self.disasm.disassemble_function(raw_bytes, start, end)
            jumps = [j for j in self._indexed_jumps(linear)
                     if end <= j.operands[0].mem_disp < section_end]
            if not jumps:
                continue
            tables = sorted({j.operands[0].mem_disp for j in jumps})
            by_end = {insn.end_address: insn for insn in linear}
            census = {}
            for jump in jumps:
                table = jump.operands[0].mem_disp
                following = [t for t in tables if t > table]
                limit = min([table + 4 * 256, section_end] + following[:1])
                arms = self._read_switch_arms(
                    table, start, table,
                    self._switch_bound(by_end, jump), limit)
                if arms:
                    census[table] = arms
            if not any(t >= end for arms in census.values() for t in arms):
                continue
            body, _ = self.decode_function(start, end)
            if not body:
                continue
            recovered = self._decode_switch_tail(
                start, end, tables[-1], body, census)
            if recovered is None:
                continue
            instructions, census = recovered
            self._recovered_cfg[start] = {
                "end": max(insn.end_address for insn in instructions),
                "instructions": instructions,
                "jump_tables": self._full_census(
                    start, end, instructions, census),
            }
            extended.add(start)
        self.switch_extent_starts |= extended
        return extended

    def _own_entries(self, start, lower, upper):
        """Entries in [lower, upper) that keep their own body: manual or
        protected entries and other functions' real starts (not aliases)."""
        own = {addr for addr in self.protected_function_starts
               if lower <= addr < upper}
        for addr, info in self.func_db.items():
            if (addr != start and lower <= addr < upper
                    and info.get("detection_method") != "tail_jump_alias"
                    and self._is_strong_entry(info, addr)):
                own.add(addr)
        return own

    def _full_census(self, start, end, instructions, census):
        """Targets for every memory-indirect jmp of the widened body.

        The widened tables use their bounded arms; any other jump keeps what
        the lifter reads for it against the original extent, so the census
        changes nothing but the widened switches.
        """
        full = {}
        saved = (self.lifter.func_start, self.lifter.func_end,
                 self.lifter.jump_table_targets, self.lifter.switch_bounds)
        self.lifter.func_start, self.lifter.func_end = start, end
        self.lifter.jump_table_targets = {}
        self.lifter.switch_bounds = self._switch_bounds(instructions)
        try:
            for insn in instructions:
                if (insn.mnemonic != "jmp" or insn.jump_target is not None
                        or not insn.operands
                        or insn.operands[0].type != "mem"):
                    continue
                table = insn.operands[0].mem_disp
                if table in census:
                    full[table] = list(census[table])
                elif table:
                    full[table] = self.lifter._analyze_switch_table(
                        insn.operands)
        finally:
            (self.lifter.func_start, self.lifter.func_end,
             self.lifter.jump_table_targets,
             self.lifter.switch_bounds) = saved
        return full

    def _decode_switch_tail(self, start, end, upper, body, census):
        """Body plus the code reachable from the census arms in [end, upper),
        and the census for every table the result dispatches through, or None.
        """
        own = self._own_entries(start, end, upper)
        protected = {a for a in self.protected_function_starts
                     if end <= a < upper}
        # The body's last instruction runs on into the tail unless it leaves,
        # traps, or is padding nothing reaches.
        last = body[-1]
        index = len(body) - 1
        while index >= 0 and (body[index].mnemonic == "nop"
                              or self._is_multi_byte_nop(body[index])):
            index -= 1
        padding_start = body[index + 1].address if index + 1 < len(body) \
            else end
        reached = any(insn.is_branch and insn.jump_target is not None
                      and padding_start <= insn.jump_target < end
                      for insn in body)
        before = body[index] if index >= 0 else None
        if last.is_terminator or last.mnemonic == "int3":
            falls_through = False
        elif padding_start < end:      # trailing nops
            falls_through = reached or (
                before is not None and not before.is_terminator
                and before.mnemonic != "int3")
        else:
            falls_through = True

        census = {t: [a for a in arms] for t, arms in census.items()}
        entries = set()
        tail = []
        while True:
            entries.update(a for arms in census.values() for a in arms
                           if end <= a < upper and a not in own)
            if falls_through:
                entries.add(last.end_address)
            entries.update(
                insn.jump_target for insn in body + tail
                if insn.is_branch and insn.jump_target is not None
                and end <= insn.jump_target < upper)
            raw_tail = self._read_func_bytes(end, upper)
            if not raw_tail:
                return None
            tail = self.disasm.disassemble_cfg(raw_tail, end, upper, entries)
            # A dispatch met in the tail: its arms (wherever its table is)
            # belong to this body too.
            by_end = {insn.end_address: insn for insn in body + tail}
            grown = False
            for jump in self._indexed_jumps(tail):
                table = jump.operands[0].mem_disp
                if table in census:
                    continue
                arms = self._read_switch_arms(
                    table, start, upper, self._switch_bound(by_end, jump),
                    table + 4 * 256)
                if arms is None or len(arms) < 2:
                    return None
                census[table] = arms
                grown = True
            if not grown and entries >= {
                    insn.jump_target for insn in tail
                    if insn.is_branch and insn.jump_target is not None
                    and end <= insn.jump_target < upper}:
                break

        # The census drops arms that keep their own body; those dispatch
        # through the indirect tail to it.
        census = {t: [a for a in arms if a not in own]
                  for t, arms in census.items()}
        merged = sorted(body + tail, key=lambda insn: insn.address)
        decoded = {insn.address for insn in merged}
        if not tail or protected & decoded:
            return None
        for previous, insn in zip(merged, merged[1:]):
            if insn.address < previous.end_address:
                return None     # overlapping decodes: one of them is data
        if any(a not in decoded for arms in census.values() for a in arms):
            return None
        # A branch from the arms back into the body, or from either into the
        # tail, needs a label: a missing one would silently drop the jump.
        for insn in merged:
            lower = start if insn.address >= end else end
            if (insn.is_branch and insn.jump_target is not None
                    and lower <= insn.jump_target < upper
                    and insn.jump_target not in decoded):
                return None
        for insn in (tail + [last]) if falls_through else tail:
            if (not insn.is_terminator
                    and insn.mnemonic not in ("int3", "ud2", "hlt", "iret",
                                              "iretd")
                    and insn.end_address not in decoded):
                return None     # runs into the table or undecodable bytes
        return merged, census

    def discover_jump_table_entries(self):
        """Give a callable entry to each switch arm the lifter cannot inline.

        A function list can cut one function at its own switch, so some arms
        land past the dispatching entry's end. The lifter then emits the
        indexed jump as an indirect tail call and the runtime dispatches the
        selected arm by address. An arm at a known function start resolves;
        any other arm has no generated body. Recover each such arm's
        reachable code, up to its table, as a function of its own. Existing
        bodies are unchanged.

        Run after discover_cfg_ownership, which settles translated bounds.
        """
        sites = []
        for start, info in self.func_db.items():
            if start in self.owned_function_starts:
                continue
            recovered = self._recovered_cfg.get(start)
            if recovered:
                end = recovered["end"]
                instructions = recovered["instructions"]
                if start in self.switch_extent_starts:
                    # The dispatcher lifts these arms inline now, but other
                    # pieces of the split body still jump to them by address.
                    end = info.get("end", start)
            else:
                end = info.get("end", start)
                raw_bytes = self._read_func_bytes(start, end)
                instructions = (
                    self.disasm.disassemble_function(raw_bytes, start, end)
                    if raw_bytes else [])
            bounds = self._switch_bounds(instructions)
            for insn in instructions:
                if (insn.mnemonic != "jmp" or insn.jump_target
                        or not insn.operands
                        or insn.operands[0].type != "mem"):
                    continue
                operand = insn.operands[0]
                if operand.mem_index and not operand.mem_base:
                    table = operand.mem_disp
                    sites.append((start, end, table, table_slots(bounds, table)))

        # A table ends where the next indexed jump's table begins.
        tables = sorted({table for _, _, table, _ in sites})
        arms = {}
        for start, end, table, slots in sites:
            following = bisect.bisect_right(tables, table)
            limit = table + 4 * slots
            if following < len(tables):
                limit = min(limit, tables[following])
            # MSVC places a switch table after the code it indexes.
            targets = self._read_bounded_jump_table(table, start, limit)
            if all(start <= target < end for target in targets):
                continue  # lifted as in-function gotos
            for target in targets:
                if target not in self.func_db:
                    callers, upper = arms.get(target, (set(), table))
                    callers.add(start)
                    arms[target] = (callers, min(upper, table))

        for target, (callers, upper) in sorted(arms.items()):
            recovered = self._recover_cfg(target, upper, set(), set())
            if recovered is None or not recovered[0]:
                continue
            instructions, jump_tables, _ = recovered
            end = max(insn.end_address for insn in instructions)
            if not self._arm_is_whole(target, instructions):
                # A partial arm would misbehave silently; an unresolved
                # dispatch at least stops.
                continue
            enclosing = self.func_db[max(
                start for start in callers)]
            self.func_db[target] = {
                "_addr": target,
                "start": f"0x{target:08X}",
                "end": end,
                "size": end - target,
                "name": self.label_db.get(target, f"sub_{target:08X}"),
                "section": enclosing.get("section", ""),
                "confidence": 0.9,
                "detection_method": "jump_table_arm",
                "num_instructions": len(instructions),
                "has_prologue": False,
                "calls_to": [],
                "called_by": sorted(callers),
            }
            self._recovered_cfg[target] = {
                "end": end,
                "instructions": instructions,
                "jump_tables": jump_tables,
            }
            self.jump_table_entry_starts.add(target)

        return self.jump_table_entry_starts

    def _arm_is_whole(self, target, instructions):
        """Return whether a recovered arm can run as a function of its own.

        Every path must end in a return or jump, reach only decoded code or
        generated bodies, and the entry must not read flags the dispatcher
        set: a new C function starts with its flags cleared.
        """
        by_address = {insn.address: insn for insn in instructions}

        def has_body(address):
            info = self.func_db.get(address)
            return (info is not None
                    and address not in self.owned_function_starts
                    and info.get("end", address) > address)

        for insn in instructions:
            destination = (insn.call_target if insn.is_call
                           else insn.jump_target)
            if destination is not None and not (
                    (insn.is_branch and destination in by_address)
                    or has_body(destination)):
                return False
            if not insn.is_terminator and insn.end_address not in by_address:
                return False

        insn = by_address.get(target)
        while insn is not None:
            reads = (insn.mnemonic in _FLAG_READERS
                     or insn.mnemonic.startswith(("set", "cmov", "fcmov"))
                     or (insn.is_cond_jump and insn.mnemonic not in (
                         "loop", "jecxz", "jcxz")))
            if reads:
                return False
            if (insn.mnemonic in _FLAG_WRITERS or insn.is_call
                    or insn.is_branch or insn.is_ret):
                break
            insn = by_address.get(insn.end_address)
        return True

    def _read_bounded_jump_table(self, table_va, lower, limit):
        """Read table entries in [table_va, limit) that point into
        [lower, table_va). Slot zero may be an unreachable biased slot."""
        targets = []
        for entry_va in range(table_va, limit, 4):
            offset = va_to_file_offset(entry_va)
            if offset is None or offset + 4 > len(self.xbe_data):
                break
            target = struct.unpack_from('<I', self.xbe_data, offset)[0]
            if not (lower <= target < table_va):
                if entry_va == table_va:
                    continue
                break
            targets.append(target)
        return targets

    def _recover_cfg(self, start, upper, bridge_targets, stop_addresses,
                     *, coalescing=False):
        """Decode direct CFG edges and local indexed-table destinations."""
        raw_bytes = self._read_func_bytes(start, upper)
        if not raw_bytes:
            return None

        entry_points = {start, *bridge_targets}
        jump_tables = {}
        while True:
            stop_mnemonics = (("int3", "ud2", "hlt", "iret", "iretd")
                              if coalescing else ("iret", "iretd"))
            instructions = self.disasm.disassemble_cfg(
                raw_bytes, start, upper, entry_points,
                stop_addresses=stop_addresses,
                stop_mnemonics=stop_mnemonics)
            changed = False
            if coalescing:
                computed_jump_edges = self._computed_jump_edges(
                    instructions, start, upper,
                    jump_table_targets=jump_tables)
                refs = self._indirect_code_refs(
                    instructions, start, upper, proof_mode=coalescing,
                    computed_jump_edges=computed_jump_edges)
                if refs - entry_points:
                    entry_points.update(refs)
                    changed = True
                debug_slides = self._debug_slide_int3s(
                    instructions, include_direct_targets=True)
                slide_continuations = {
                    insn.end_address for insn in instructions
                    if (insn.address in debug_slides
                        and insn.end_address < upper)
                }
                if slide_continuations - entry_points:
                    entry_points.update(slide_continuations)
                    changed = True
            bounds = self._switch_bounds(instructions)
            for insn in instructions:
                if not insn.is_jump or insn.jump_target is not None:
                    continue
                if not insn.operands or insn.operands[0].type != "mem":
                    continue
                operand = insn.operands[0]
                if operand.mem_seg == "fs":
                    # Segment-relative memory does not use mem_disp as a linear
                    # Xbox VA because fs: adds XBOX_FS_BASE at runtime. Never
                    # use the raw displacement as destructive table evidence.
                    continue
                if not (operand.mem_index or operand.mem_base):
                    continue
                if operand.mem_index and operand.mem_base:
                    continue
                if operand.mem_base and not coalescing:
                    continue
                if operand.mem_index and operand.mem_scale != 4:
                    # Destructive ownership proof only understands a dword
                    # pointer table indexed by entry number. Other SIB scales
                    # can skip/interleave dwords, so scanning every 4 bytes
                    # would invent case targets that runtime cannot select.
                    continue
                table_va = operand.mem_disp
                if va_to_file_offset(table_va) is None:
                    continue
                embedded = start <= table_va < upper
                if not embedded:
                    table_section = next((
                        section for section in _config._SECTIONS
                        if (section.va <= table_va
                            and table_va + 4 <= section.va + section.raw_size)
                    ), None)
                    # Outside the owner's analysis extent, only accept a
                    # mapped data-section table. Arbitrary bytes in another
                    # code region are not strong enough deletion evidence.
                    if table_section is None or table_section.is_code:
                        continue
                # Embedded tables must not absorb the jump's own displacement
                # (or other decoded code) when scanning backward from the base.
                minimum = (max((i.end_address for i in instructions
                                if i.end_address <= table_va), default=start)
                           if embedded else table_va)
                targets = self._read_local_jump_table(
                    table_va, start, upper,
                    max_entries=table_slots(bounds, table_va),
                    min_entry_va=minimum if coalescing else None)
                if not targets:
                    continue
                jump_tables[table_va] = targets
                for target in targets:
                    if target not in entry_points:
                        entry_points.add(target)
                        changed = True
            if not changed:
                cfg_targets = {
                    insn.jump_target
                    for insn in instructions
                    if insn.jump_target is not None
                    and start <= insn.jump_target < upper
                }
                for targets in jump_tables.values():
                    cfg_targets.update(targets)
                return instructions, jump_tables, cfg_targets

    def _stub_ret_bytes(self, addr, max_insns=48):
        """Bytes the code at `addr` would have popped beyond the return address.

        Returns the immediate of the first `ret N` reachable by walking
        straight-line from addr, or 0 if the walk finds a plain `ret`, runs into
        a call or an unconditional jump, or finds nothing at all.

        Conditional branches are walked through rather than followed: the block
        this is used on is a switch arm whose arms all share one epilogue, so
        the not-taken path reaches the same ret. A call or a jmp means control
        genuinely leaves, and guessing past that is how you get a wrong answer
        that looks right.
        """
        offset = va_to_file_offset(addr)
        if offset is None or not self.xbe_data:
            return 0
        window = self.xbe_data[offset:offset + max_insns * 8]
        if not window:
            return 0
        try:
            decoded = self.disasm._cs.disasm(window, addr)
        except Exception:
            return 0
        for count, insn in enumerate(decoded):
            if count >= max_insns:
                break
            mnemonic = insn.mnemonic.lower()
            if mnemonic in ("call", "jmp"):
                return 0
            if mnemonic in ("ret", "retn"):
                try:
                    return int(insn.op_str, 0) if insn.op_str else 0
                except ValueError:
                    return 0
        return 0

    def _read_local_jump_table(self, table_va, lower, upper,
                               max_entries=256, min_entry_va=None):
        """Read the contiguous pointer cluster around an indexed-jump base:
        up to max_entries from the base on, up to 256 before it."""
        def scan(step, first, count):
            targets = []
            for index in range(first, count + first):
                entry_va = table_va + step * index * 4
                if min_entry_va is not None and entry_va < min_entry_va:
                    break
                offset = va_to_file_offset(entry_va)
                if offset is None or offset + 4 > len(self.xbe_data):
                    break
                target = struct.unpack_from('<I', self.xbe_data, offset)[0]
                if index == 0 and target == 0:
                    continue     # slot 0 unused (its index is branched around)
                if not (lower <= target < upper):
                    break
                targets.append(target)
            return targets

        backward = scan(-1, 1, 256)
        forward = scan(1, 0, max_entries)
        if len(backward) + len(forward) < 2:
            return []
        backward.reverse()
        return backward + forward

    def _read_func_bytes(self, start_va, end_va):
        """Read raw bytes for a function from the XBE."""
        offset = va_to_file_offset(start_va)
        if offset is None:
            return None
        size = end_va - start_va
        if offset + size > len(self.xbe_data):
            return None
        return self.xbe_data[offset:offset + size]

    def _determine_calling_convention(self, func_info):
        """Guess calling convention from function properties."""
        name = func_info.get("name", "")
        # thiscall methods have ecx = this
        if "thiscall" in name or func_info.get("calling_convention") == "thiscall":
            return "thiscall"
        return "cdecl"

    def _plan_flag_edges(self, blocks, preds, incoming, out, reads):
        """{block: flags it writes at its end} for joins that materialize.

        A block hands its flags over when a successor inherits the
        materialized state and the block itself has real flags (one that
        already holds the materialized state has them in _e*f). Only the flags
        some consumer reads from that state are written.
        """
        plan = {}
        for bb in blocks:
            state = incoming.get(bb.start)
            if not state or state[0] != EFLAGS_STATE:
                continue
            for p in preds[bb.start]:
                own = out.get(p)
                if own and own[0] != EFLAGS_STATE:
                    plan.setdefault(p, set()).update(
                        set(flag_bit_exprs(*own)) & set(reads))
        return {p: "".join(b for b in "ZCSOP" if b in bits)
                for p, bits in plan.items() if bits}

    def _plan_call_flags(self):
        """Which flags cross a call, over every function (see CALL_FLAG_VARS).

        An entry whose straight-line code reads a flag before setting one
        takes it from its caller (flag_in). A callee whose caller reads a
        flag after the call, before setting one -- directly, or by calling
        such an entry next -- hands its flags over at its rets (exporters),
        and so does each body it leaves to by a tail jump or by running off
        its end. Linear decodes are enough: both shapes are straight-line
        code next to the call. Each hand-over is checked at run time
        (g_call_sp); what is not certain here is a warning, and the reader
        keeps the old lift's flags.

        Returns (flag_in, exporters, cf_users, doubts, import_sites):
        cf_users are the functions that must compute _cf for a hand-over;
        import_sites, the calls after which the callee's flags are loaded.
        """
        # Replaced and wrapped bodies: what runs is not (only) their bytes.
        manual = set(getattr(self.lifter, "manual_functions", ()))
        bodies = {}
        for start, info in self.func_db.items():
            if start in manual:
                continue        # replaced by hand: its bytes are not what runs
            end = info.get("end")
            if isinstance(end, str):
                end = int(end, 16)
            if not end:
                end = start + info.get("size", 0)
            raw = self._read_func_bytes(start, end) if end > start else None
            if raw:
                bodies[start] = self.disasm.disassemble_function(raw, start, end) or []

        def leaves(start, insn):
            """Where `insn` leaves its body for another one (call excluded)."""
            if insn.mnemonic == "jmp" or insn.is_cond_jump:
                t = insn.jump_target
                end = bodies[start][-1].end_address if bodies[start] else start
                if t is not None and not (start <= t < end):
                    return t
            return None

        # Only an entry some code in the lift calls, jumps or falls into gets
        # its flags handed over; the others keep the fallback, with a warning.
        sites = set()
        falls_into = {}
        for start, insns in bodies.items():
            for insn in insns:
                if insn.is_call and insn.call_target is not None:
                    sites.add(insn.call_target)
                elif leaves(start, insn) is not None:
                    sites.add(insn.jump_target)
            if insns and not (insns[-1].is_terminator
                              or insns[-1].mnemonic in ("int3", "ud2", "hlt")):
                sites.add(insns[-1].end_address)
                falls_into[start] = insns[-1].end_address
        inexact = _has_unsure_flag_writer

        # An entry with flags the lifter does not model exactly takes none
        # (its fallback stays, with a warning).
        flag_in = {}
        for start, insns in bodies.items():
            bits = _entry_flag_reads(insns)
            # lahf reads AF too, which no hand-over carries: no flags in.
            if (bits and start in sites and not inexact(insns)
                    and not any(i.mnemonic == "lahf" for i in insns)):
                flag_in[start] = bits

        # Every function in a hand-over computes _cf: an export or a fallback
        # may read it (OF after shl, CF from an add).
        doubts = []
        exporters = {}
        import_sites = set()
        for start, insns in bodies.items():
            for k, insn in enumerate(insns):
                target = (insn.call_target if insn.is_call else leaves(start, insn))
                if target in flag_in and insn.mnemonic in (
                        "jecxz", "jcxz", "loop", "loope", "loopne", "loopz", "loopnz"):
                    doubts.append(
                        f"WARNING flag join: 0x{insn.address:08X}"
                        f" {insn.mnemonic} enters 0x{target:08X}, which"
                        f" reads flags, without handing them over")
                if not insn.is_call:
                    continue
                read, maybe = _flags_read_ahead(insns, k + 1)
                reads = set(read)
                # A call into an entry that reads flags, next, reads them too.
                for n in insns[k + 1:k + 33]:
                    if n.is_call or n.mnemonic == "jmp":
                        t = n.call_target if n.is_call else n.jump_target
                        reads.update(flag_in.get(t, ""))
                        break
                    if not (_keeps_flags(n.mnemonic) or n.is_cond_jump
                            or n.mnemonic.startswith(("set", "cmov"))):
                        break
                if not reads and not maybe:
                    continue
                bits = "".join(b for b in "ZCSOP" if b in reads)
                callee = insn.call_target
                if inexact(insns):
                    if reads:
                        doubts.append(
                            f"WARNING flag join: 0x{insn.address:08X} call: the"
                            f" flags read after it ({bits}) are not handed over"
                            f" (this function has flags the lift does not model"
                            f" exactly); kept from before the call")
                    continue
                if callee in bodies and _sets_all_flags_at_every_ret(bodies[callee]):
                    # Its flags at every ret are its own: all of them go back
                    # (also where the code after the call only may read them),
                    # loaded at this call.
                    exporters[callee] = "ZCSOP"
                    import_sites.add((start, insn.address))
                    continue
                if not reads:
                    continue        # nothing is known to read them: as before
                what = ("a replaced or wrapped function" if callee in manual
                        else "an indirect call" if callee is None
                        else "not lifted from its bytes" if callee not in bodies
                        else "it does not set all its flags itself on every"
                             " path to its ret")
                doubts.append(
                    f"WARNING flag join: 0x{insn.address:08X} call: the flags"
                    f" read after it ({bits}) cannot be handed over ({what});"
                    f" kept from before the call")
        # Every function in a hand-over computes _cf: an export or an import
        # may read or write it.
        cf_users = set(flag_in) | set(exporters)
        cf_users |= {s for s, t in falls_into.items() if t in flag_in}
        for start, insns in bodies.items():
            if any((start, i.address) in import_sites
                   or (i.call_target if i.is_call else leaves(start, i)) in flag_in
                   for i in insns):
                cf_users.add(start)
        return flag_in, exporters, cf_users, doubts, import_sites

    def _warn_flag_misses(self, name, misses, preds, incoming, out):
        """Warn, loudly, of each consumer left on the `_flags` fallback.

        Every one lifts to `_flags` -- a never-taken branch or a 0 -- so each
        gets a line, with why: a join that cannot answer it, a path with
        unknown flags, or an entry that reads flags nobody hands over (an
        alias entry inside a flag test, data decoded as code). Blocks no path
        enters are not lifted and give none.
        """
        starts = sorted(incoming)
        for addr, mnemonic, setter in misses:
            k = bisect.bisect_right(starts, addr) - 1
            b = starts[k] if k >= 0 else None
            if setter == EFLAGS_STATE:
                reason = "a path cannot give the flag it reads"
            elif setter in _JOIN_MARKERS:
                reason = f"the join marker {setter} cannot answer it"
            elif setter is not None:
                reason = f"{setter} does not give the flag it reads"
            elif b is not None and not preds.get(b):
                # A real entry reached by a call gets its caller's flags
                # (_plan_call_flags); this one has no caller in the lift.
                reason = ("an entry reads flags no code in the lift hands"
                          " over (an alias or data entry?)")
            else:
                states = [out.get(p) for p in preds.get(b, ())]
                reason = ("a path into the join has unknown flags"
                          if any(states) else
                          "no path into it sets the flags (a call before it?)")
            msg = (f"WARNING flag join: {name} 0x{addr:08X} {mnemonic}:"
                   f" {reason}; lifted to the _flags fallback")
            self.flag_join_warnings.append(msg)
            self.flag_fallbacks += 1
            print("  " + msg, file=sys.stderr)

    _CARRY_CC = frozenset({
        "b", "nae", "c", "ae", "nb", "nc", "be", "na", "a", "nbe",
    })

    @staticmethod
    def _flags_read_after(instructions, k, reads, of_live=False, at=None):
        """Whether some path from instruction k reads the flags before a new setter: the instructions are followed
        (fall-through and jump targets inside the function). reads(insn, of_live) says whether insn reads them. A
        return or an indirect jump ends a path unread. A shift or rotate by CL does not end it: with a count that
        masks to 0 it leaves every flag as it was (x86)."""
        from .lifter import (FLAG_SETTERS, _EFLAGS_SETTERS, _FLAGS_UNDEFINED, FCOMI_SETTERS, _is_rep_compare,
                             _is_zero_count_shift, _is_cl_count_shift)

        if at is None:
            at = {insn.address: j for j, insn in enumerate(instructions)}
        seen = set()
        todo = [(k, of_live)]                          # a work list, not recursion: jump chains can be long
        while todo:
            k, of_live = todo.pop()
            while k < len(instructions):
                if (k, of_live) in seen:
                    break
                seen.add((k, of_live))
                insn = instructions[k]
                m = insn.mnemonic
                if reads(insn, of_live):
                    return True
                if insn.is_ret:
                    break
                if insn.is_branch:
                    t = at.get(insn.jump_target) if insn.jump_target is not None else None
                    if t is not None:
                        todo.append((t, of_live))
                    if insn.is_jump:
                        break                          # an indirect or outside target ends the path
                    k += 1
                    continue
                if _is_zero_count_shift(insn):
                    k += 1
                    continue                           # changes nothing, flags included
                if _is_cl_count_shift(insn):
                    # Its flags, or (count 0) the ones before it: a reader after it may read either.
                    k += 1
                    continue
                if m in ("inc", "dec"):
                    of_live = False                    # they set OF and keep CF
                elif (m in ("mul", "imul", "rol", "ror") or m in FLAG_SETTERS or m in _EFLAGS_SETTERS
                      or m in _FLAGS_UNDEFINED or m in FCOMI_SETTERS or m in ("popfd", "popf")
                      or _is_rep_compare(insn)):
                    break
                k += 1
        return False

    @staticmethod
    def _cc_of(m):
        if m.startswith("j") and len(m) > 1:
            return m[1:]
        if m.startswith("set"):
            return m[3:]
        if m.startswith("cmov") and len(m) > 4:
            return m[4:]
        if m.startswith("fcmov") and len(m) > 5:
            return m[5:]
        return None

    @staticmethod
    def _mul_flag_sites(instructions):
        """Addresses of the mul/imul (CF and OF) and rol/ror (CF) whose flags some path reads: from each, the
        instructions are followed (fall-through and jump targets inside the function) until a reader or a new
        setter. Only these compute them (a wider multiply and a compare, the bit that went round); the lift
        answers a branch from such a setter only at these sites (lifter setter "__cf_not_kept" otherwise), so a
        branch never reads a _cf that was not set. A return or an indirect jump ends a path unread."""
        at = {insn.address: k for k, insn in enumerate(instructions)}
        cc_of = FunctionTranslator._cc_of

        def reads(insn, of_live):
            m = insn.mnemonic
            cc = cc_of(m)
            return (m in ("adc", "sbb", "rcl", "rcr") or cc in FunctionTranslator._CARRY_CC
                    or (of_live and cc in ("o", "no")))

        return {insn.address for k, insn in enumerate(instructions)
                if insn.mnemonic in ("mul", "imul", "rol", "ror")
                and FunctionTranslator._flags_read_after(instructions, k + 1, reads,
                                                         insn.mnemonic in ("mul", "imul"), at)}

    @staticmethod
    def _shift_zero_sites(instructions, flag_in=None, exports=False, start=0, end=0):
        """Addresses of the shifts and rotates by CL whose flags some path reads (a jcc, setcc, cmovcc, lahf,
        loope/ne, adc/sbb/rcl/rcr, pushf, a REPE/REPNE compare's ZF in, a call or jump to an entry that reads
        flags, the ret of a function that hands its flags back). With a count that masks to 0 at run time the
        shift leaves every flag as the instruction before left it, so the lift writes those into the shift's own
        snapshot there (Lifter._shift_zero_keep)."""
        from .lifter import flags_read_by, _is_cl_count_shift, _is_rep_compare

        flag_in = flag_in or {}
        at = {insn.address: k for k, insn in enumerate(instructions)}

        def reads(insn, all_live):
            # After an inc or dec (all_live False) only CF is still the shift's (or the one before it).
            m = insn.mnemonic
            if m in ("adc", "sbb", "rcl", "rcr", "pushf", "pushfd", "lahf"):
                return True
            if flags_read_by(m) or _is_rep_compare(insn):
                return all_live or "C" in flags_read_by(m)
            if insn.is_ret:
                return exports
            if insn.is_call:
                return insn.call_target in flag_in
            if m == "jmp" or insn.is_cond_jump:
                t = insn.jump_target or 0
                return not (start <= t < end) and t in flag_in
            return False

        return {insn.address for k, insn in enumerate(instructions)
                if _is_cl_count_shift(insn)
                and FunctionTranslator._flags_read_after(instructions, k + 1, reads, True, at)}

    @staticmethod
    def _function_needs_cf(instructions):
        """True when something in the function reads CF."""
        from .lifter import (FLAG_SETTERS, CF_TRACKED, BT_MODIFY, FCOMI_SETTERS,
                             _EFLAGS_SETTERS, _FLAGS_UNDEFINED,
                             _is_rep_compare, _is_zero_count_shift)

        if FunctionTranslator._mul_flag_sites(instructions):
            return True             # a mul/imul/rol/ror whose CF the lift keeps (also one read past a jump)
        last_setter = None
        for insn in instructions:
            m = insn.mnemonic
            if m in ("adc", "sbb", "stc", "clc", "cmc", "rcl", "rcr"):
                return True
            cc = None
            if m.startswith("j") and len(m) > 1:
                cc = m[1:]
            elif m.startswith("set"):
                cc = m[3:]
            elif m.startswith("cmov") and len(m) > 4:
                cc = m[4:]
            elif m.startswith("fcmov") and len(m) > 5:
                cc = m[5:]          # fcmovb/nb/be/nbe test CF as jb/jae/jbe/ja do
            if (cc in ("o", "no") or cc in FunctionTranslator._CARRY_CC) and last_setter in ("mul", "imul"):
                return True         # the lift puts mul/imul's CF = OF into _cf
            if (cc in FunctionTranslator._CARRY_CC
                    and (last_setter in ("rol", "ror")
                         or last_setter in CF_TRACKED
                         or last_setter in ("inc", "dec")
                         or last_setter in BT_MODIFY
                         or last_setter == "rep-compare")):
                return True
            if _is_zero_count_shift(insn):
                continue            # changes nothing, flags included
            if m in FLAG_SETTERS or m in _EFLAGS_SETTERS or m == "mul":
                last_setter = m
            elif m in FCOMI_SETTERS and last_setter in ("mul", "imul"):
                last_setter = None  # a jb after fcomi reads the FPU compare, not the product's carry
            elif _is_rep_compare(insn):
                # A REPE/REPNE CMPS/SCAS produces CF into _cf, so a jb/ja
                # after one needs it declared. Anything else starting "rep"
                # (movs/stos) leaves the flags and the setter alone.
                last_setter = "rep-compare"
            elif m in _FLAGS_UNDEFINED:
                last_setter = None
        return False

    def _func_has_prologue(self, instructions):
        """Check if function starts with push ebp; mov ebp, esp."""
        if len(instructions) < 2:
            return False
        return (instructions[0].mnemonic == "push" and
                instructions[0].op_str == "ebp" and
                instructions[1].mnemonic == "mov" and
                instructions[1].op_str == "ebp, esp")

    def _func_owns_a_frame(self, instructions):
        """True when the function has a frame, however it got one.

        __SEH_prolog builds its caller's frame for it -- "lea ebp, [esp+0x10]"
        inside the helper, after stashing the old ebp in the new frame -- so a
        function that calls it owns a real frame without ever writing ebp
        itself. Judging only on "push ebp; mov ebp, esp" calls those frameless,
        and then the frame is never re-published across their calls: any
        callee with a frame overwrites g_seh_ebp on entry and nothing puts it
        back, so the next frameless callee inherits a dead frame.

        Half-Life 2 hits this on its __finally funclets, which are ordinary
        calls into a shared tail that reads the parent's locals through
        g_seh_ebp. One of them leaves a critical section via
        [[ebp-0x2c]+0x580]; with a stale frame that read a KeyValues string as
        a pointer.
        """
        if self._func_has_prologue(instructions):
            return True
        seh_prologs = _seh_prologs_of(self.lifter)
        if not seh_prologs:
            return False
        return any(getattr(insn, "call_target", None) in seh_prologs
                   for insn in instructions)

    def _indirect_code_refs(self, instructions, start, end, proof_mode=False,
                            return_call_refs=False, return_jump_edges=False,
                            computed_jump_edges=None):
        """Immediate continuations used by register-jump dispatch.

        Track constants along reachable CFG paths in both modes. Normal
        translation conservatively unions targets proven on incoming edges so
        unreachable bytes cannot erase a real local label. ``proof_mode`` is
        stricter: a jump target must survive the merged incoming state before
        it can justify deleting an interior function entry.
        """
        refs = set()
        call_refs = set()
        jump_edges = {}
        computed_jump_edges = computed_jump_edges or {}

        # Ordinary translation is non-destructive and historically kept every
        # local immediate loaded into a GPR when the function contained a
        # register-indirect jump. Keep that conservative candidate census in
        # addition to the path-sensitive proof below. It preserves local labels
        # across spill/reload sequences that this register-only dataflow cannot
        # prove, while coalescence proof mode remains strict.
        if not proof_mode:
            has_register_jump = any(
                insn.mnemonic == "jmp" and not insn.jump_target
                and insn.operands and insn.operands[0].type == "reg"
                for insn in instructions)
            if has_register_jump:
                full_gprs = {"eax", "ebx", "ecx", "edx",
                             "esi", "edi", "ebp", "esp"}
                for insn in instructions:
                    operands = insn.operands
                    candidate = None
                    if (insn.mnemonic == "mov" and len(operands) >= 2
                            and operands[0].type == "reg"
                            and operands[0].reg in full_gprs
                            and operands[1].type == "imm"):
                        candidate = operands[1].imm
                    elif (insn.mnemonic == "lea" and len(operands) >= 2
                          and operands[0].type == "reg"
                          and operands[0].reg in full_gprs
                          and operands[1].type == "mem"
                          and not operands[1].mem_base
                          and not operands[1].mem_index):
                        candidate = operands[1].mem_disp & 0xFFFFFFFF
                    if candidate is not None and start <= candidate < end:
                        refs.add(candidate)

        def pack_result():
            if return_call_refs and return_jump_edges:
                return refs, call_refs, jump_edges
            if return_call_refs:
                return refs, call_refs
            if return_jump_edges:
                return refs, jump_edges
            return refs
        aliases = {
            "eax": "eax", "ax": "eax", "al": "eax", "ah": "eax",
            "ebx": "ebx", "bx": "ebx", "bl": "ebx", "bh": "ebx",
            "ecx": "ecx", "cx": "ecx", "cl": "ecx", "ch": "ecx",
            "edx": "edx", "dx": "edx", "dl": "edx", "dh": "edx",
            "esi": "esi", "si": "esi", "edi": "edi", "di": "edi",
            "ebp": "ebp", "bp": "ebp", "esp": "esp", "sp": "esp",
        }
        non_writers = {
            "cmp", "test", "push", "jmp", "bt",
            "prefetchnta", "prefetcht0", "prefetcht1", "prefetcht2",
        }
        implicit_clobbers = {
            "cbw": {"eax"}, "cwde": {"eax"}, "cdq": {"edx"},
            "cwd": {"edx"}, "cpuid": {"eax", "ebx", "ecx", "edx"},
            "rdtsc": {"eax", "edx"}, "lahf": {"eax"},
            "lodsb": {"eax", "esi"}, "lodsw": {"eax", "esi"},
            "lodsd": {"eax", "esi"},
            "movsb": {"esi", "edi"}, "movsw": {"esi", "edi"},
            "stosb": {"edi"}, "stosw": {"edi"}, "stosd": {"edi"},
            "scasb": {"edi"}, "scasw": {"edi"}, "scasd": {"edi"},
            "cmpsb": {"esi", "edi"}, "cmpsw": {"esi", "edi"},
            "loop": {"ecx"}, "loope": {"ecx"}, "loopne": {"ecx"},
            "leave": {"esp", "ebp"},
            "xlat": {"eax"}, "xlatb": {"eax"},
        }
        implicit_clobbers.update(
            {m: set(_GENERAL_REGISTERS) for m in _RELOADS_EVERY_REGISTER})

        def memory_key(operand):
            if operand.type != "mem":
                return None
            return ("mem", operand.mem_seg, operand.mem_base,
                    operand.mem_index, operand.mem_scale,
                    operand.mem_disp, operand.mem_size)

        def memory_keys(constants):
            return [key for key in constants
                    if isinstance(key, tuple) and key[:1] == ("mem",)]

        def clear_memory(constants):
            for key in memory_keys(constants):
                constants.pop(key, None)

        def clear_memory_using_register(constants, register):
            for key in memory_keys(constants):
                if register in key[2:4]:
                    constants.pop(key, None)

        def pushed_value_from(operands, constants):
            if not operands:
                return None
            source = operands[0]
            if source.type == "imm":
                return source.imm
            if source.type == "reg" and source.reg in _GENERAL_REGISTERS:
                return constants.get(source.reg)
            if source.type == "mem" and source.mem_size == 4:
                return constants.get(memory_key(source))
            return None

        def transfer(insn, incoming):
            constants = dict(incoming)
            operands = insn.operands
            preserved_writes = set()
            pushed_value = (pushed_value_from(operands, constants)
                            if insn.mnemonic == "push" else None)
            popped_value = None
            pop_destination = None
            if (insn.mnemonic == "pop" and operands
                    and operands[0].type == "reg"
                    and operands[0].reg in _GENERAL_REGISTERS):
                pop_destination = aliases.get(
                    operands[0].reg, operands[0].reg)
                popped_value = constants.get(
                    ("mem", None, "esp", None, 1, 0, 4))
            if (insn.mnemonic == "mov" and len(operands) >= 2
                    and operands[0].type == "reg"):
                raw_destination = operands[0].reg
                destination = aliases.get(raw_destination, raw_destination)
                source = operands[1]
                if raw_destination not in _GENERAL_REGISTERS:
                    constants.pop(destination, None)
                elif source.type == "imm":
                    constants[destination] = source.imm
                    preserved_writes.add(destination)
                elif (source.type == "reg" and source.reg in _GENERAL_REGISTERS
                      and source.reg in constants):
                    constants[destination] = constants[source.reg]
                    preserved_writes.add(destination)
                elif (source.type == "mem" and source.mem_size == 4
                      and memory_key(source) in constants):
                    constants[destination] = constants[memory_key(source)]
                    preserved_writes.add(destination)
                else:
                    constants.pop(destination, None)
            elif (insn.mnemonic == "mov" and len(operands) >= 2
                  and operands[0].type == "mem"):
                # Exact spill slots are useful independent-entry evidence for
                # memory-indirect calls. Treat every other memory write as a
                # possible alias, then remember only the value written by this
                # instruction when it is itself provable.
                destination = memory_key(operands[0])
                source = operands[1]
                clear_memory(constants)
                if destination is not None:
                    if source.type == "imm":
                        constants[destination] = source.imm
                    elif source.type == "reg" and source.reg in constants:
                        constants[destination] = constants[source.reg]
            elif (insn.mnemonic == "lea" and len(operands) >= 2
                  and operands[0].type == "reg"
                  and operands[1].type == "mem"):
                raw_destination = operands[0].reg
                destination = aliases.get(raw_destination, raw_destination)
                source = operands[1]
                if (raw_destination in _GENERAL_REGISTERS
                        and not source.mem_base and not source.mem_index):
                    constants[destination] = source.mem_disp & 0xFFFFFFFF
                    preserved_writes.add(destination)
                else:
                    constants.pop(destination, None)

            for written in getattr(insn, "regs_written", ()):
                register = aliases.get(written, written)
                if register in _GENERAL_REGISTERS:
                    # A tracked symbolic slot [reg+...] names a different
                    # address after *any* assignment to that register, even
                    # when the new register value itself remains provable.
                    clear_memory_using_register(constants, register)
                if register in _GENERAL_REGISTERS and register not in preserved_writes:
                    constants.pop(register, None)

            if insn.mnemonic == "push":
                # PUSH writes the guest stack through the newly decremented ESP.
                # Without concrete alias analysis, conservatively forget every
                # prior spill fact, then model only the new dword at [esp].
                clear_memory(constants)
                if pushed_value is not None:
                    constants[("mem", None, "esp", None, 1, 0, 4)] = pushed_value

            if pop_destination is not None and popped_value is not None:
                constants[pop_destination] = popped_value

            if (operands and operands[0].type == "mem"
                    and insn.mnemonic not in non_writers
                    and insn.mnemonic not in ("mov", "lea", "call")):
                clear_memory(constants)

            mnemonic = insn.mnemonic.removeprefix("lock ")
            if mnemonic in ("cmpxchg", "cmpxchg8b"):
                constants.pop("eax", None)
                if mnemonic == "cmpxchg8b":
                    constants.pop("edx", None)

            if insn.is_call:
                # Generated callees execute their actual guest register writes;
                # the translator does not enforce a host ABI that restores
                # ebx/esi/edi/ebp. Unless preservation is proven, no tracked
                # register or spill value is valid across a call.
                constants.clear()
            elif insn.mnemonic == "xchg":
                for operand in operands[:2]:
                    if operand.type == "reg":
                        constants.pop(aliases.get(operand.reg, operand.reg), None)
            elif (insn.mnemonic in ("mul", "div", "idiv")
                  or (insn.mnemonic == "imul" and len(operands) == 1)):
                constants.pop("eax", None)
                constants.pop("edx", None)

            clobbers = implicit_clobbers.get(insn.mnemonic, ())
            if insn.mnemonic in ("movsd", "cmpsd"):
                mem_bases = {operand.mem_base for operand in operands
                             if operand.type == "mem"}
                if {"esi", "edi"}.issubset(mem_bases):
                    clobbers = {"esi", "edi"}
            for register in clobbers:
                constants.pop(register, None)
            return constants

        def jump_target_from(insn, constants):
            operands = insn.operands
            if (insn.mnemonic == "jmp" and not insn.jump_target and operands
                    and operands[0].type == "reg"):
                target = constants.get(aliases.get(
                    operands[0].reg, operands[0].reg))
                if target is not None and start <= target < end:
                    return target
            return None

        def call_target_from(insn, constants):
            operands = insn.operands
            if (insn.is_call and not getattr(insn, "call_target", None)
                    and operands):
                if operands[0].type == "reg":
                    target = constants.get(aliases.get(
                        operands[0].reg, operands[0].reg))
                elif operands[0].type == "mem":
                    target = constants.get(memory_key(operands[0]))
                else:
                    target = None
                if target is not None and start <= target < end:
                    return target
            return None

        def retained_memory_jump_target_from(insn, constants):
            operands = insn.operands
            if (insn.mnemonic == "jmp" and not insn.jump_target and operands
                    and operands[0].type == "mem"):
                target = constants.get(memory_key(operands[0]))
                if target is not None and start <= target < end:
                    return target
            return None

        # Track constants along actual CFG edges. Destructive coalescence keeps
        # a jump target only when every incoming path agrees; ordinary
        # translation may keep the union of per-edge targets for dispatch labels.
        ordered = sorted(instructions, key=lambda insn: insn.address)
        if not ordered or ordered[0].address != start:
            return pack_result()
        by_address = {insn.address: insn for insn in ordered}
        fallthrough = {}
        for current, following in zip(ordered, ordered[1:]):
            if current.end_address == following.address:
                fallthrough[current.address] = following.address
        debug_slides = FunctionTranslator._debug_slide_int3s(ordered)

        def static_successors(insn):
            if (insn.is_ret or insn.mnemonic in ("ud2", "hlt", "iret", "iretd")
                    or (insn.mnemonic == "int3"
                        and insn.address not in debug_slides)):
                return ()
            if insn.is_jump:
                out = []
                if insn.jump_target in by_address:
                    out.append(insn.jump_target)
                out.extend(
                    target for target in computed_jump_edges.get(insn.address, ())
                    if target in by_address)
                return tuple(dict.fromkeys(out))

            out = []
            if insn.is_cond_jump and insn.jump_target in by_address:
                out.append(insn.jump_target)
            next_address = fallthrough.get(insn.address)
            if next_address is not None:
                out.append(next_address)
            return tuple(dict.fromkeys(out))

        def merge_contributions(contributions):
            states = list(contributions.values())
            if not states:
                return None
            first = states[0]
            return {
                register: value
                for register, value in first.items()
                if all(state.get(register) == value for state in states[1:])
            }

        incoming_states = {start: {None: {}}}
        entry_states = {start: {}}
        dynamic_edges = {}
        observed_entry_refs = set()
        worklist = [start]
        while worklist:
            address = worklist.pop()
            if address not in entry_states:
                continue
            insn = by_address[address]
            incoming = entry_states[address]
            if return_call_refs:
                # Entry-retention evidence is monotonic. A later loop join can
                # weaken a contribution, but it must not erase a call/jump path
                # that was proven on an earlier iteration.
                for contribution in incoming_states.get(address, {}).values():
                    target = call_target_from(insn, contribution)
                    if target is None:
                        target = retained_memory_jump_target_from(
                            insn, contribution)
                    if target is not None:
                        observed_entry_refs.add(target)
            outgoing = transfer(insn, incoming)
            static = set(static_successors(insn))
            dynamic_target = jump_target_from(insn, incoming)
            observed = dynamic_edges.setdefault(address, set())
            if dynamic_target in by_address:
                observed.add(dynamic_target)

            # Dynamic edges are monotonic. Once a register jump has been proven
            # to reach a local block, a later loop/join may weaken the register
            # state so that exact target is no longer known. Removing the edge
            # in that situation can make the worklist alternate forever between
            # "edge present" and "edge absent". Keep the edge as a possible
            # predecessor instead, but feed it unknown state unless it is still
            # proven on this iteration. That can only discard constants and the
            # finite dataflow therefore converges conservatively.
            successors = static | observed
            for successor in successors:
                contributions = incoming_states.setdefault(successor, {})
                if successor in static or successor == dynamic_target:
                    contribution = dict(outgoing)
                else:
                    contribution = {}
                if contributions.get(address) == contribution:
                    continue
                contributions[address] = contribution
                merged = merge_contributions(contributions)
                previous = entry_states.get(successor)
                if previous != merged:
                    entry_states[successor] = merged
                    worklist.append(successor)

        for address, incoming in entry_states.items():
            insn = by_address[address]
            if proof_mode:
                target = jump_target_from(insn, incoming)
                if target is not None:
                    refs.add(target)
                    jump_edges.setdefault(address, set()).add(target)
            else:
                # Translation only needs a conservative target census. Keep
                # every target proven on an incoming CFG edge so unreachable
                # bytes in address order cannot erase a real continuation.
                for contribution in incoming_states.get(address, {}).values():
                    target = jump_target_from(insn, contribution)
                    if target is not None:
                        refs.add(target)
                        jump_edges.setdefault(address, set()).add(target)

            if return_call_refs:
                # A single proven path to an indirect call, or an exact
                # memory-held indirect jump that the current lifter would emit
                # as RECOMP_ITAIL, requires retaining a standalone entry.
                for contribution in incoming_states.get(address, {}).values():
                    target = call_target_from(insn, contribution)
                    if target is None:
                        target = retained_memory_jump_target_from(
                            insn, contribution)
                    if target is not None:
                        call_refs.add(target)

        if return_call_refs:
            call_refs.update(observed_entry_refs)

        return pack_result()

    @staticmethod
    def _debug_slide_int3s(instructions, include_direct_targets=False,
                           extra_entry_targets=()):
        """Return INT3 bytes that are unambiguous Xbox INT 2D slide bytes."""
        slides = set()
        direct_targets = set(extra_entry_targets)
        direct_targets.update({
            insn.jump_target for insn in instructions
            if insn.jump_target is not None
        })
        previous = None
        for instruction in instructions:
            if (instruction.mnemonic == "int3" and previous is not None
                    and previous.end_address == instruction.address
                    and previous.mnemonic == "int" and previous.operands
                    and previous.operands[0].type == "imm"
                    and previous.operands[0].imm == 0x2D
                    and (include_direct_targets
                         or instruction.address not in direct_targets)):
                slides.add(instruction.address)
            previous = instruction
        return slides

    @staticmethod
    def _debug_slide_bypasses(instructions, extra_entry_targets=()):
        """Map INT 2D instructions to post-INT3 targets when INT3 has another entry."""
        direct_targets = set(extra_entry_targets)
        direct_targets.update({
            insn.jump_target for insn in instructions
            if insn.jump_target is not None
        })
        bypasses = {}
        previous = None
        for instruction in instructions:
            if (instruction.mnemonic == "int3" and previous is not None
                    and instruction.address in direct_targets
                    and previous.end_address == instruction.address
                    and previous.mnemonic == "int" and previous.operands
                    and previous.operands[0].type == "imm"
                    and previous.operands[0].imm == 0x2D):
                bypasses[previous.address] = instruction.end_address
            previous = instruction
        return bypasses

    def _computed_jump_edges(self, instructions, start, end,
                             jump_table_targets=None):
        """Return validated local targets for memory-indirect jumps.

        ``jump_table_targets`` is an optional table census already validated by
        CFG recovery. When supplied, only those tables are trusted. Otherwise
        the normal lifter switch-table analysis is used.
        """
        edges = {}
        for insn in instructions:
            if (insn.mnemonic != "jmp" or insn.jump_target is not None
                    or not insn.operands or insn.operands[0].type != "mem"):
                continue
            operand = insn.operands[0]
            if jump_table_targets is None:
                targets = self.lifter._analyze_switch_table(insn.operands)
            else:
                targets = jump_table_targets.get(operand.mem_disp, ())
            local = {target for target in targets if start <= target < end}
            if local:
                edges[insn.address] = local
        return edges

    @staticmethod
    def _authoritative_jump_tables(instructions, jump_table_targets):
        """Keep a recovered jump-table decision authoritative during lifting.

        The lifter normally falls back to reading a table when its address is
        absent from ``jump_table_targets``. For recovered CFGs, absence means
        the recovery deliberately did not validate that memory-indirect jump as
        a local switch. Record an explicit empty entry so later emission cannot
        silently rediscover targets that the CFG census rejected.
        """
        if jump_table_targets is None:
            return None
        census = {table: list(targets)
                  for table, targets in jump_table_targets.items()}
        for insn in instructions:
            if (insn.mnemonic != "jmp" or insn.jump_target is not None
                    or not insn.operands or insn.operands[0].type != "mem"):
                continue
            table_va = insn.operands[0].mem_disp
            if table_va:
                census.setdefault(table_va, [])
        return census

    def _control_flow_census(self, instructions, start, end, coalesced=False,
                             jump_table_targets=None):
        """Build the shared census of computed CFG edges and entry leaders."""
        table_edges = self._computed_jump_edges(
            instructions, start, end, jump_table_targets=jump_table_targets)
        imm_refs, register_edges = self._indirect_code_refs(
            instructions, start, end, return_jump_edges=True,
            computed_jump_edges=table_edges)

        computed_jump_edges = {
            address: set(targets) for address, targets in table_edges.items()
        }
        for address, targets in register_edges.items():
            computed_jump_edges.setdefault(address, set()).update(targets)

        computed_entries = set(imm_refs)
        for targets in computed_jump_edges.values():
            computed_entries.update(targets)

        extra_entries = computed_entries if coalesced else ()
        debug_slide_int3s = self._debug_slide_int3s(
            instructions, extra_entry_targets=extra_entries)
        debug_slide_bypasses = (
            self._debug_slide_bypasses(
                instructions, extra_entry_targets=extra_entries)
            if coalesced else {})

        switch_leaders = set(computed_entries)
        switch_leaders.update(debug_slide_bypasses.values())
        if coalesced:
            instruction_starts = {insn.address for insn in instructions}
            switch_leaders.update(
                insn.end_address for insn in instructions
                if (insn.mnemonic == "int3"
                    and insn.end_address in instruction_starts))

        return (imm_refs, computed_jump_edges, debug_slide_int3s,
                debug_slide_bypasses, switch_leaders)

    def decode_function(self, start, end):
        """Recover instructions and blocks, including indirect-entry leaders."""
        recovered = self._recovered_cfg.get(start)
        if recovered:
            end = recovered["end"]
        if end <= start:
            return [], []

        # Read bytes from XBE
        raw_bytes = self._read_func_bytes(start, end)
        if not raw_bytes:
            return [], []

        # Set function bounds for the lifter
        self.lifter.func_start = start
        self.lifter.func_end = end
        validated_jump_tables = recovered["jump_tables"] if recovered else None
        self.lifter.icall_site_targets = self.icall_sites

        # Disassemble
        instructions = (recovered["instructions"] if recovered else
                        self.disasm.disassemble_function(raw_bytes, start, end))
        if not instructions:
            return [], []
        self.lifter.switch_bounds = self._switch_bounds(instructions)
        authoritative_jump_tables = self._authoritative_jump_tables(
            instructions, validated_jump_tables)
        self.lifter.jump_table_targets = (
            authoritative_jump_tables
            if authoritative_jump_tables is not None else {})
        coalesced = start in self.coalesced_function_starts
        (imm_refs, computed_jump_edges, debug_slide_int3s,
         debug_slide_bypasses, switch_leaders) = self._control_flow_census(
             instructions, start, end, coalesced,
             jump_table_targets=authoritative_jump_tables)

        # A switch target the decode never produced an instruction for cannot
        # become a block leader, so it gets no label and its `goto` is dropped
        # as dead code. Re-decode at every newly discovered leader and refresh
        # the computed-edge census until both describe the same instruction set.
        if recovered is None:
            resync = set()
            while True:
                missing = switch_leaders - {
                    insn.address for insn in instructions}
                new_missing = missing - resync
                if not new_missing:
                    break
                resync.update(new_missing)
                instructions = self.disasm.disassemble_function(
                    raw_bytes, start, end, resync=resync)
                if not instructions:
                    return [], []
                self.lifter.switch_bounds = self._switch_bounds(instructions)
                (imm_refs, computed_jump_edges, debug_slide_int3s,
                 debug_slide_bypasses,
                 switch_leaders) = self._control_flow_census(
                     instructions, start, end, coalesced)

        self.lifter.imm_code_refs = imm_refs

        # Build basic blocks
        blocks = self.disasm.build_basic_blocks(
            instructions, start, end,
            extra_leaders=switch_leaders if switch_leaders else None,
            stop_mnemonics=("ud2", "hlt", "iret", "iretd")
            if coalesced else ("iret", "iretd"))
        block_starts = {block.start for block in blocks}
        for block in blocks:
            last = block.last_insn
            if last is None:
                continue
            for target in computed_jump_edges.get(last.address, ()):
                if target in block_starts and target not in block.successors:
                    block.successors.append(target)
        if coalesced:
            for block in blocks:
                bypass = (debug_slide_bypasses.get(block.last_insn.address)
                          if block.last_insn is not None else None)
                if bypass is not None:
                    slide = block.last_insn.end_address
                    block.successors = [
                        bypass if successor == slide else successor
                        for successor in block.successors
                    ]
                    if bypass not in block.successors:
                        block.successors.append(bypass)
                if (block.last_insn is not None
                        and block.last_insn.mnemonic == "int3"
                        and block.last_insn.address not in debug_slide_int3s):
                    block.successors = []
        return instructions, blocks

    def translate_function(self, func_addr, func_info):
        """
        Translate a single function to C code.
        Returns a string of C source code, or None on failure.
        """
        start = func_addr
        recovered = self._recovered_cfg.get(start)
        end = recovered["end"] if recovered else func_info.get("end")
        if not end:
            end = start + func_info.get("size", 0)
        if end <= start:
            return None

        name = _func_ident(start, func_info.get("name", f"sub_{start:08X}"))
        size = end - start
        if self._call_flags is None:
            self._call_flags = self._plan_call_flags()
            self.lifter.flag_in, self.lifter.flag_exporters = self._call_flags[:2]
            self.lifter.flag_import_sites = self._call_flags[4]
            for msg in self._call_flags[3]:
                self.flag_join_warnings.append(msg)
                print("  " + msg, file=sys.stderr)
        self.lifter.uses_eflag_vars = False
        instructions, blocks = self.decode_function(start, end)
        self.lifter.flags_inexact = _has_unsure_flag_writer(instructions)
        self.lifter.flags_incdec = any(i.mnemonic in ("inc", "dec")
                                       for i in instructions)
        if not blocks:
            return None

        # Get classification and ABI info
        cls_info = self.classification_db.get(start, {})
        category = cls_info.get("category", "unknown")
        module = cls_info.get("module", "")
        source_file = cls_info.get("source_file", "")
        abi_info = self.abi_db.get(start, {})

        # ABI-derived info (kept for comments)
        cc = abi_info.get("calling_convention", "cdecl")
        num_params = abi_info.get("estimated_params", 0)
        return_hint = abi_info.get("return_hint", "int_or_void")
        frame_type = abi_info.get("frame_type", "fpo_leaf")
        stack_frame_size = abi_info.get("stack_frame_size", 0)

        # Determine which registers are used
        used_regs = self._find_used_registers(instructions)
        used_xmm = self._find_used_xmm(instructions)
        has_prologue = self._func_has_prologue(instructions)
        has_fpu = any(insn.mnemonic.startswith("f") for insn in instructions)

        # Volatile registers (eax, ecx, edx, esp) are globals - don't declare
        # them as locals. The RECOMP_GENERATED_CODE #define maps register names
        # to the global variables via preprocessor macros.
        volatile_regs = {"eax", "ecx", "edx", "esp"}

        # Ensure ebp tracked if function uses 'leave' (implicit ebp)
        if any(insn.mnemonic == "leave" for insn in instructions):
            used_regs.add("ebp")
        # The scan above reads operands only. An instruction whose register
        # effect is implicit names none of the registers it touches, so those
        # are added from its effect definition.
        if any(insn.mnemonic in _TOUCHES_EVERY_REGISTER for insn in instructions):
            used_regs.update(_GENERAL_REGISTERS)

        # Guest control leaves the bottom of this function when its last
        # instruction neither returns, jumps, nor traps. A function the lifter
        # split into consecutive pieces continues into the next piece exactly
        # as an unconditional tail jump would, so bridge to it the same way.
        # Only an address that is itself a translated function start is a
        # usable target; anything else is an analysis boundary gap with no
        # callable symbol.
        last_insn = instructions[-1]
        coalesced = start in self.coalesced_function_starts
        (_, _, debug_slide_int3s,
         debug_slide_bypasses, switch_leaders) = self._control_flow_census(
             instructions, start, end, coalesced,
             jump_table_targets=(self.lifter.jump_table_targets
                                 if coalesced and start in self._recovered_cfg
                                 else None))
        last_is_debug_slide = (coalesced
                               and last_insn.address in debug_slide_int3s)
        continues_past_end = last_is_debug_slide or not (
            last_insn.is_terminator
            or last_insn.mnemonic in ("int3", "ud2", "hlt", "iret", "iretd"))
        fallthrough_target = None
        bypasses_to_end = end in debug_slide_bypasses.values()
        if ((continues_past_end or bypasses_to_end) and end in self.func_db
                and end not in self.owned_function_starts):
            fallthrough_target = end

        # Ensure ebp tracked if function has tail jumps (lifter emits
        # g_seh_ebp = ebp before external jmp, external jcc, and indirect jmp,
        # and translate_function emits it before a fallthrough tail call).
        has_tail_jump = any(
            (insn.mnemonic == "jmp" and (
                (insn.jump_target and not (start <= insn.jump_target < end))
                or not insn.jump_target  # indirect jmp
            ))
            or (insn.is_cond_jump and insn.jump_target
                and not (start <= insn.jump_target < end))
            for insn in instructions
        )
        if has_tail_jump or fallthrough_target is not None:
            used_regs.add("ebp")


        # Ensure ebp is declared if the function talks to the SEH helpers: the
        # lifter emits a publish before and a read-back after those calls, both
        # of which name ebp even in a function that otherwise never touches it.
        #
        # These addresses are per-title and detected at startup. They used to be
        # hardcoded to one game's CRT here, so for every other title the forcing
        # silently never fired and the generated C failed to compile with
        # "'ebp': undeclared identifier".
        seh_funcs = _seh_prologs_of(self.lifter)
        epilog = getattr(self.lifter, "SEH_EPILOG", None)
        if epilog is not None:
            seh_funcs = seh_funcs | {epilog}
        if seh_funcs and any(insn.call_target in seh_funcs
                             for insn in instructions):
            used_regs.add("ebp")

        # Build call targets list
        call_targets = set()
        for insn in instructions:
            if insn.call_target and is_code_address(insn.call_target):
                call_targets.add(insn.call_target)

        # All translated functions are void(void).
        # Arguments pass via the global simulated stack (push instructions).
        # Return values pass via g_eax (the global eax register).
        ret_type = "void"
        param_str = "void"

        # Generate C code
        lines = []

        # Header comment
        lines.append(f"/**")
        lines.append(f" * {name}")
        lines.append(f" * Original: 0x{start:08X} - 0x{end:08X} ({size} bytes, {len(instructions)} insns)")
        if category != "unknown":
            lines.append(f" * Category: {category}")
        if source_file:
            lines.append(f" * Source: {source_file}")
        lines.append(f" * CC: {cc}, {num_params} params, returns {return_hint}")
        if frame_type == "ebp_frame":
            lines.append(f" * Frame: EBP-based ({stack_frame_size} bytes locals)")
        else:
            lines.append(f" * Frame: {frame_type}")
        lines.append(f" */")

        # Function signature
        lines.append(f"{ret_type} {name}({param_str})")
        lines.append(f"{{")

        # Optional entry trace. Bring-up is mostly "which of these ten init
        # calls does it not come back from", and answering that by overriding
        # a function loses the body you were trying to observe.
        if start in self.trace_functions:
            lines.append(
                f'    RECOMP_TRACE_ENTER("{name}", 0x{start:08X});')
        # Entry tracing shows what went in; it cannot show what came back, and
        # "this function returns with esi wrong" is exactly the question that
        # kept coming up. The lifter emits the matching exit trace at each ret.
        self.lifter.trace_exit_name = name if start in self.trace_functions else None

        # --force-return: hand this function's callers a constant.
        #
        # Bring-up keeps arriving at the same shape. A title waits on a
        # service the runtime does not implement yet; the function that
        # reports "is it finished" answers no for ever; everything past it is
        # unreachable and therefore untestable. Shin Megami Tensei: Nine does
        # exactly this -- its title screen asks whether the intro movie has
        # ended, and its XMV decoder never reaches end of stream.
        #
        # What people resort to instead is editing the generated C by hand,
        # which buries the shortcut in hundreds of megabytes of output where
        # nothing names it and nobody else can reproduce the run. As a
        # generation option it is on the command line, it lands in the
        # title's build script, and the emitted code is inert unless
        # RECOMP_FORCE_RETURN is set at run time.
        #
        # It is a probe, not a fix: the body still runs and its side effects
        # still happen, only the answer changes.
        self.lifter.force_return_value = self.force_returns.get(start)

        # ebp is the only callee-saved register declared as a local.
        # ebx, esi, edi are global via #define macros (g_ebx, g_esi, g_edi)
        # and must NOT be declared locally, otherwise the local shadows
        # the global and cross-function register passing breaks.
        # Volatile registers (eax, ecx, edx, esp) are also global via macros.
        reg_decls = []
        if "ebp" in used_regs:
            reg_decls.append("ebp")
        if reg_decls:
            # Initialised, not just declared. A function with a real
            # "push ebp; mov ebp, esp" prologue pushes ebp before it ever
            # assigns one, so its first statement reads this local while the
            # value is still indeterminate. At -O0 that is whatever the host
            # stack happened to hold; from -O1 up it is poison the compiler is
            # free to propagate, and the pushed word is a frame pointer the
            # epilogue pops back and callers may walk.
            decls = ", ".join(f"{r} = 0" for r in reg_decls)
            lines.append(f"    uint32_t {decls};")

        # A function with no `push ebp; mov ebp, esp` prologue that still reads
        # ebp is addressing its *caller's* frame. MSVC emits these for shared
        # tails and helpers; Halo's CRT float formatting (sub_001DEC07) opens
        # with `cmp byte ptr [edx+0xe], 5` and goes straight to [ebp-0xa4].
        #
        # ebp is a per-function local, so without this it starts as garbage and
        # every [ebp-N] store lands wherever that points. In Halo that was the
        # fake TIB at Xbox VA 0: `mov [ebp-0xa2], bx` destroyed fs:[4], and the
        # next TLS lookup faulted, thousands of calls away from the cause.
        #
        # Inherit it instead. Frame-establishing functions publish g_ebp when
        # they execute `mov ebp, esp` (see the lifter), so the value is the
        # nearest enclosing frame -- which is exactly what the hardware ebp
        # would still hold. Deliberately not the same as making ebp global:
        # that also changes save/restore, and a callee that fails to restore
        # then corrupts its caller (tried; esp underflowed inside XapiStartup).
        if "ebp" in used_regs and self._func_has_prologue(instructions):
            # The prologue's first PUSH saves the incoming register before
            # MOV establishes this function's frame. It must not push an
            # uninitialized C local into the guest's saved-frame chain.
            lines.append("    ebp = g_ebp;  /* prologue saves caller's frame */")
        elif "ebp" in used_regs:
            lines.append("    ebp = g_ebp;  /* frameless: caller's frame */")

        # The index is taken before the marker line is appended, so it names
        # that line: the register-local passes keep lines[:body_start + 1]
        # (the prologue lines and this marker) as they are and put their own
        # declarations directly after it. At run time RECOMP_PREEMPT() may
        # hand the guest lock to a thread waiting for it.
        body_start = len(lines)
        lines.append("    RECOMP_PREEMPT();")

        # Add _flags variable if function has conditional instructions
        has_conditionals = any(
            insn.is_cond_jump or insn.mnemonic.startswith("set")
            or insn.mnemonic.startswith("cmov")
            for insn in instructions)
        if has_conditionals:
            lines.append(f"    int _flags = 0; /* fallback flag var */")

        # Flag snapshot temporaries: a cmp/test records its operands here,
        # zero- and sign-extended to the compare's own width, so the branch
        # tests what the compare actually saw. Declared whenever a cmp/test
        # exists - the consuming jcc can be in a later basic block, or absent.
        # bsf/bsr publish ZF through the same pair (the source, against 0), so
        # a function whose only flag-setter is a bit scan still needs them --
        # sub_000EEA10 in Wreckless is exactly `bsf eax, ecx; ret`.
        # cmpxchg belongs here too: it snapshots the compare it performed,
        # because eax may be replaced before the branch reads the result.
        if any(insn.mnemonic in ("cmp", "test", "bsf", "bsr", "cmpxchg",
                                 "lock cmpxchg", "inc", "dec", "xadd", "lock xadd")
               or insn.mnemonic in _RESULT_SNAPSHOT_SETTERS
               for insn in instructions):
            lines.append("    uint32_t _fa = 0, _fb = 0;")
            lines.append("    int32_t _fas = 0, _fbs = 0;")
            lines.append("    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;")
            # Flag snapshot: a cmp/test that is not fused with its jcc records
            # its operands here, zero- and sign-extended to the compare's own
            # width, so the branch tests what the compare saw.


        # Float compare snapshot, same reasoning as the integer one above and
        # for a sharper reason: an SSE compare is routinely followed by a `lea`
        # that overwrites the very register the address was built from. MSVC
        # emits exactly that in Half-Life 2's displacement collision builder --
        #
        #   comiss xmm5, [esi + eax*4]     ; compare with the old eax
        #   lea    eax, [esi + eax*4]      ; then eax becomes the pointer
        #
        # -- so reconstructing the comparison at the jcc read `esi + eax*4`
        # with eax already holding a pointer. The address wrapped to guest
        # 0x651BCD20 and the level load died in CDispCollTree.
        if any(insn.mnemonic in ("comiss", "comisd", "ucomiss", "ucomisd")
               for insn in instructions):
            lines.append("    double _fca = 0.0, _fcb = 0.0;")
            lines.append("    (void)_fca; (void)_fcb;")

        # Add _cf for carry-dependent instructions.
        #
        # adc/sbb read CF directly, and so does a jb/jae whose flags came from
        # arithmetic rather than a cmp -- the bit-stream decoders in the Xbox
        # XCompress code are nothing but "add reg,reg" followed by jae, and a
        # cmovb/cmovae after an add reads the same carry. Which setter a branch
        # reads is the lifter's tracking rule, mirrored here so only the
        # functions that consume CF declare it: computing it beside every add
        # in the image would be a line per add in 48,000 functions.
        has_carry = (self._function_needs_cf(instructions)
                     or start in self._call_flags[2])
        if has_carry:
            lines.append(f"    int _cf = 0; /* carry flag */")
        # Only functions that consume CF pay for producing it: an adc/sbb
        # reading a never-written _cf silently drops every carry, which
        # corrupts multi-word arithmetic (add/adc pairs) and the shr/adc
        # idiom MSVC emits for odd trailing elements.
        self.lifter.needs_cf = has_carry
        self.lifter.mul_flag_sites = self._mul_flag_sites(instructions)
        self.lifter.shift_zero_sites = frozenset(self._shift_zero_sites(
            instructions, self.lifter.flag_in, start in self.lifter.flag_exporters, start, end))
        # Whether a jb/jae with no flag state reads _cf: decided here, so a
        # join that switches _cf on later does not change those branches.
        self.lifter.cf_fallback = has_carry
        # A join that materializes its flags declares its _e*f here, and _cf
        # when a path hands over a carry (both decided after the flag pass).
        flag_decl_at = len(lines)
        self.lifter.publishes_ebp = self._func_owns_a_frame(instructions)

        # SSE and MMX are architectural state, declared globally by the
        # runtime exactly like the GPRs and the x87 stack. Declaring either
        # here would shadow the global with a fresh zeroed local, so a value
        # produced in one block and read in the next -- a return value in
        # xmm0, an mm register carried across a branch -- would be lost.
        #
        # MMX used to get `uint64_t mm0, mm1, ...` here, from before the
        # instructions were implemented and the registers were only ever
        # written. With mm0..mm7 now real globals, that declaration expands
        # through the `#define mm0 g_mm0` alias into a local named g_mm0 that
        # shadows the register it is meant to be.

        # The x87 stack is architectural state and survives guest calls. Some
        # detector boundaries also split one original CRT helper into several
        # generated C functions, so function-local storage loses live ST values.
        if has_fpu:
            lines.extend(FP_STACK_MACROS)

        # For fpo_leaf functions that use ebp: initialize from g_seh_ebp.
        # In x86, these functions inherit EBP from their caller (typically
        # via a tail jump that shares the caller's frame). In our C translation,
        # ebp is a local variable that would start uninitialized, causing
        # crashes when the function reads MEM32(ebp + offset). The g_seh_ebp
        # global bridges ebp across function boundaries.
        if frame_type == "fpo_leaf" and "ebp" in used_regs and not has_prologue:
            lines.append(f"    ebp = g_seh_ebp; /* fpo_leaf: inherit caller's frame */")

        lines.append(f"")

        # Generate code for each basic block
        # Create a set of addresses that need labels
        label_addrs = set()
        for bb in blocks:
            for succ in bb.successors:
                label_addrs.add(succ)
        # Also add any jump targets within the function
        for insn in instructions:
            if insn.jump_target and start <= insn.jump_target < end:
                label_addrs.add(insn.jump_target)
        label_addrs |= self.lifter.imm_code_refs
        label_addrs.update(debug_slide_bypasses.values())
        label_addrs.update(switch_leaders)

        # Which blocks can reach each block. Flag state has to follow control
        # flow, not address order: an optimising compiler routinely lets a jcc
        # consume a `cmp` from a block that is not its immediate predecessor in
        # memory. Threading the state linearly then hands that jcc the flags of
        # whatever instruction happens to sit above it -- silently, and with a
        # perfectly plausible-looking condition.
        preds = {bb.start: set() for bb in blocks}
        for i, bb in enumerate(blocks):
            last = bb.instructions[-1] if bb.instructions else None
            if last is None:
                continue
            bypass = debug_slide_bypasses.get(last.address)
            if bypass in preds:
                preds[bypass].add(bb.start)
                continue
            for successor in bb.successors:
                if successor in preds:
                    preds[successor].add(bb.start)
            if last.jump_target in preds:
                preds[last.jump_target].add(bb.start)
            # A conditional jump also falls through; ret and an unconditional
            # jmp do not.
            leaves = (last.is_ret or last.mnemonic in (
                "jmp", "ud2", "hlt", "iret", "iretd")
                      or (last.mnemonic == "int3"
                          and last.address not in debug_slide_int3s))
            if not leaves and i + 1 < len(blocks):
                preds[blocks[i + 1].start].add(bb.start)

        # A block that nothing enters -- the `lea esi, [esi]` padding after an
        # unconditional jmp, which falls through into the next block -- is not
        # a path into anything. Counted as one, its unknown flags turned the
        # next block's jcc into the never-taken `_flags` fallback (FlatOut 2
        # 0x15FE94: the jne after `jge` + padding). A block reached only from
        # dead blocks is dead too. Entered from outside the graph means the
        # entry, a referenced address, or a switch arm.
        entered = {start} | (set(self.lifter.imm_code_refs) & set(preds)) | (
            set(switch_leaders) & set(preds))
        # Live is what a path from an entered block reaches; the rest is dead,
        # a cycle no path enters (`L: je L`) included.
        succs = {}
        for b, ps in preds.items():
            for p in ps:
                succs.setdefault(p, set()).add(b)
        live = set(entered & set(preds))
        work = list(live)
        while work:
            for n in succs.get(work.pop(), ()):
                if n not in live:
                    live.add(n)
                    work.append(n)
        dead = set(preds) - live
        if dead:
            for b in preds:
                preds[b] -= dead

        # Settle the flag state before emitting anything.
        #
        # Blocks are walked in address order, so the predecessor on a back
        # edge sits *after* the block it reaches and has no out-state on a
        # first pass. The join then sees an unknown predecessor and gives up,
        # which is safe but costly: the jcc at the top of a counted loop is
        # exactly that shape, and it lifts to the `_flags` fallback -- a
        # variable nothing assigns, so the branch compiles as never taken and
        # the loop has no exit.
        #
        # Iterating to a fixed point fixes it. A block's out-state depends on
        # its own instructions unless it has no flag setter at all, in which
        # case it passes its incoming state through, so the pass converges;
        # three rounds is more than any real loop nest needs. The lines are
        # discarded here, only the out-states are kept.
        #
        # lift_basic_block accumulates two things on the Lifter across calls.
        # referenced_calls is a dict keyed by address, so re-lifting a block
        # rewrites the same entries. unimplemented appends, and its counts are
        # a report about the title rather than about how many times the lifter
        # ran, so they are saved and restored around the probe.
        # Without a back edge, address order already visits every predecessor
        # before the block it reaches, so the emit pass settles the state as
        # it goes and the probe would only repeat its work. Aliasing
        # settled_state onto the dict that pass fills is what makes the two
        # cases one loop: it then reads exactly the states it has computed
        # itself, which is what this function did before the probe existed.
        #
        # The pass also always runs once without a back edge now: a join
        # whose paths set the flags differently (`sub` on one, `cmp` on the
        # other) has each of those paths write its flags at its end, and that
        # must be known before the first of them is emitted.
        has_back_edge = any(p >= bb.start for bb in blocks
                            for p in preds[bb.start])
        saved_unimplemented = {
            k: list(v) for k, v in self.lifter.unimplemented.items()
        }

        # An entry that reads its caller's flags loads them (_plan_call_flags).
        entry_bits = (None if self.lifter.flags_inexact
                      else self.lifter.flag_in.get(start))
        entry_state = (EFLAGS_STATE, tuple(entry_bits)) if entry_bits else None

        def settle(markers):
            states = {}
            for _ in range(8 if has_back_edge else 1):
                self.lifter.flag_misses = []
                self.lifter.eflags_reads = set()
                self.lifter.export_marker_miss = False
                changed = False
                for bb in blocks:
                    incoming = _incoming_flag_state(
                        preds[bb.start], states, bb.start == start, markers,
                        entry_state)
                    _, new_out = lift_basic_block(
                        self.lifter, bb, flag_state=incoming)
                    if states.get(bb.start) != new_out:
                        states[bb.start] = new_out
                        changed = True
                if not changed:
                    break
            return states

        markers = True
        settled_state = settle(markers)
        # The cheap join markers (one _fa/_fb pair for compares of different
        # widths, ZF from a shared target register) answer only some conditions.
        # When a consumer asks one of them something it cannot answer, the
        # function's joins materialize their flags instead.
        # A miss on the materialized state retries too: a marker merged at
        # an earlier join may have hidden a flag every path could give.
        # A hand-over (at a call, a ret or the fall-through) a marker cannot
        # give retries the same way.
        ft_need = (self.lifter.flag_in.get(fallthrough_target)
                   if fallthrough_target else None)
        last_live = [bb for bb in blocks if bb.start not in dead]
        ft_state = settled_state.get(last_live[-1].start) if last_live else None
        ft_marker_miss = bool(
            ft_need and ft_state and ft_state[0] in _JOIN_MARKERS
            and any(b not in flag_bit_exprs(*ft_state) for b in ft_need))
        if (self.lifter.export_marker_miss or ft_marker_miss
                or any(setter in _JOIN_MARKERS or setter == EFLAGS_STATE
                       for _, _, setter in self.lifter.flag_misses)):
            markers = False
            settled_state = settle(markers)

        # The states emission will use, and the reads and misses collected
        # from exactly those (the settle rounds may stop before a fixed point).
        incoming_state = {
            bb.start: _incoming_flag_state(preds[bb.start], settled_state,
                                           bb.start == start, markers,
                                           entry_state)
            for bb in blocks}
        self.lifter.flag_misses = []
        self.lifter.eflags_reads = set()
        for bb in blocks:
            if bb.start in dead:
                continue
            lift_basic_block(self.lifter, bb,
                             flag_state=incoming_state[bb.start])
        flag_misses = list(self.lifter.flag_misses)
        eflags_reads = set(self.lifter.eflags_reads)
        self.lifter.unimplemented.clear()
        self.lifter.unimplemented.update(saved_unimplemented)
        # Falling through into an entry that reads the flags hands them over
        # (emitted after the last block): its reads count for the join plan.
        live_blocks = [bb for bb in blocks if bb.start not in dead]
        ft_bits = (self.lifter.flag_in.get(fallthrough_target)
                   if live_blocks and live_blocks[-1].instructions else None)
        if ft_bits:
            own = settled_state.get(live_blocks[-1].start)
            if own and own[0] == EFLAGS_STATE:
                eflags_reads.update(ft_bits)
        edge_bits = self._plan_flag_edges(blocks, preds, incoming_state,
                                          settled_state, eflags_reads)
        if edge_bits or entry_state or self.lifter.uses_eflag_vars or ft_bits:
            decls = ["    int _ezf = 0, _ecf = 0, _esf = 0, _eof = 0, _epf = 0;"
                     " /* flags a join's paths hand over */",
                     "    (void)_ezf; (void)_ecf; (void)_esf; (void)_eof; (void)_epf;"]
            if (not self.lifter.needs_cf
                    and any("_cf" in (_edge_flag_stmt(*settled_state[p], bits) or "")
                            for p, bits in edge_bits.items())):
                self.lifter.needs_cf = True
                decls.append("    int _cf = 0; /* carry flag, handed to a join */")
            lines[flag_decl_at:flag_decl_at] = decls
            joins = sorted(b for b, st in incoming_state.items()
                           if st and st[0] == EFLAGS_STATE
                           and any(p in edge_bits for p in preds[b]))
            if joins:
                print(f"  [flag-join] {name}: "
                      + ", ".join(f"0x{b:08X}" for b in joins)
                      + f" materialized ({''.join(sorted(eflags_reads)) or '-'})")
        if (entry_state or self.lifter.uses_eflag_vars
                or start in self.lifter.flag_exporters):
            print(f"  [flag-call] {name}:"
                  + (f" entry reads {entry_bits} from its caller" if entry_bits else "")
                  + (f" hands {self.lifter.flag_exporters[start]} to its caller"
                     if start in self.lifter.flag_exporters else "")
                  + (" loads a callee's flags" if self.lifter.uses_eflag_vars else ""))
        self._warn_flag_misses(name, flag_misses, preds, incoming_state,
                               settled_state)
        out_state = {}

        # Blocks no path enters are not lifted: from this entry they cannot
        # run, and their flags have no source, so each jcc in them lifted to
        # the never-set `_flags` (Chamber of Secrets: 131 of 140 such
        # conditions were in the tails of bodies that run past their last ret
        # into another function's code; the owner's body lifts that code).
        # Nothing live jumps into them, or they would not be dead.
        unlifted = None     # [start, end) of the dead run being skipped

        def note_unlifted():
            if unlifted:
                lines.append(f"    /* 0x{unlifted[0]:08X}..0x{unlifted[1]:08X}:"
                             f" no path enters this code; not lifted */")
                lines.append("")

        if entry_state:
            lines.append("    " + call_flag_import(entry_bits,
                                                   self.lifter.needs_cf,
                                                   "g_call_in_sp", start))
        elif start not in dead and _entry_flag_reads(instructions):
            # Kept for a pointer that may enter it (a seed, a data word, a mov
            # or push immediate), but no code hands it flags: if it ever runs,
            # the log says so (the lift-time warning names it too).
            lines.append(f'    RECOMP_UNIMPL("flag read on entry, no flags handed'
                         f' over", 0x{start:08X}u);')
        self.lifter.handoff_misses = []
        self.lifter.shift_zero_kept = set()
        self.lifter.shift_zero_misses = {}
        for bb in blocks:
            if bb.start in dead:
                unlifted = [unlifted[0] if unlifted else bb.start, bb.end]
                continue
            note_unlifted()
            unlifted = None
            # Emit label if this block is a branch target
            if bb.start in label_addrs or bb.start == start:
                # The trailing ';' is load-bearing: C requires a statement after
                # a label, and a block whose instructions all emit comments only
                # (a lone `cmp`, which just sets flags for the next jcc) would
                # otherwise produce `loc_X:` immediately before `}` and fail to
                # compile. The null statement costs nothing and is always valid.
                lines.append(f"loc_{bb.start:08X}: ;")

            # Inherit agreed state, including compatible CMP/TEST snapshots
            # whose source operands differ between predecessor paths. The
            # states come from the pre-pass above, so a back edge's
            # predecessor is known here even though it sits later in address
            # order.
            stmts, out_state[bb.start] = lift_basic_block(
                self.lifter, bb, flag_state=incoming_state[bb.start],
                edge_bits=edge_bits.get(bb.start))
            for stmt in stmts:
                lines.append(f"    {stmt}")
            bypass = debug_slide_bypasses.get(bb.last_insn.address)
            if bypass is not None:
                lines.append(
                    f"    goto loc_{bypass:08X}; /* int 0x2d skips slide int3 */")
            if (start in self.coalesced_function_starts
                    and (bb.last_insn.mnemonic in ("ud2", "hlt")
                         or (bb.last_insn.mnemonic == "int3"
                             and bb.last_insn.address not in debug_slide_int3s))):
                lines.append("    return; /* trap ends recovered control flow */")

            lines.append(f"")

        note_unlifted()

        # Falling through into an entry that reads the flags hands them over.
        if ft_bits:
            own = out_state.get(live_blocks[-1].start)
            stmt = _call_flag_export(
                self.lifter, live_blocks[-1].instructions[-1],
                own[0] if own else None, own[1] if own else [],
                ft_bits, f"0x{fallthrough_target:08X} reads them", "esp",
                "g_call_in_sp")
            if stmt:
                lines.append(f"    {stmt}")
        self.shift_zero_kept += len(self.lifter.shift_zero_kept)
        for addr, (setter, missing) in sorted(self.lifter.shift_zero_misses.items()):
            msg = (f"WARNING shift zero: {name} 0x{addr:08X}: a count of 0 keeps the flags before it, and"
                   f" {setter or 'nothing tracked'} gives no {missing} there")
            self.shift_zero_misses.append(msg)
            print("  " + msg, file=sys.stderr)
        for addr, what in self.lifter.handoff_misses:
            msg = (f"WARNING flag join: {name} 0x{addr:08X}: flags handed"
                   f" across a call ({what})")
            self.flag_join_warnings.append(msg)
            print("  " + msg, file=sys.stderr)

        # The flag pass did not settle: a join may have been planned from
        # states the emitted blocks do not have. Say so.
        if any(out_state.get(b) != settled_state.get(b) for b in out_state):
            msg = (f"WARNING flag join: {name}: flag states did not settle;"
                   f" a join's flags may be wrong")
            self.flag_join_warnings.append(msg)
            print("  " + msg, file=sys.stderr)

        # Continue into the next function when control runs off the bottom.
        if fallthrough_target is not None:
            if fallthrough_target in debug_slide_bypasses.values():
                lines.append(f"loc_{fallthrough_target:08X}: ;")
            ft_name = self.lifter._call_target_name(fallthrough_target)
            lines.append(f"    g_seh_ebp = ebp; {ft_name}(); return;"
                         f" /* fallthrough 0x{fallthrough_target:08X} */")
            lines.append(f"")

        # Insert _icall_esp save points before RECOMP_ICALL_SAFE arg pushes.
        # The pattern is: optional PUSH32 args, then
        # PUSH32(esp, <retva>); RECOMP_ICALL_SAFE(...).
        # We insert "uint32_t _icall_esp = g_esp;" before the first arg push.
        lines = _fixup_icall_esp_save(lines)

        lines = _cache_registers_in_locals(lines, body_start, instructions, start, end)
        lines, cpu_restore = _unmacro_localized(lines)

        # Validate: comment out goto targets that reference missing labels
        # (dead code after unconditional jumps may reference non-existent labels)
        import re
        defined_labels = set()
        goto_lines = []
        for idx, line in enumerate(lines):
            lbl_match = re.match(r'^(loc_[0-9A-Fa-f]+):', line)
            if lbl_match:
                defined_labels.add(lbl_match.group(1))
            goto_match = re.search(r'goto (loc_[0-9A-Fa-f]+);', line)
            if goto_match:
                goto_lines.append((idx, goto_match.group(1)))
        for idx, target in goto_lines:
            if target not in defined_labels:
                lines[idx] = lines[idx].replace(
                    f"goto {target};",
                    f"(void)0; /* goto {target} - dead code, label not in function */")

        # Ensure labels at end of function have a statement after them.
        # In C, a label must be followed by a statement; a comment alone is not
        # enough.  Walk backwards from the end and if the last real content is a
        # label (with only blank lines / comments after it), insert "(void)0;".
        _last_label_idx = None
        _has_stmt_after = False
        for _ri in range(len(lines) - 1, -1, -1):
            _s = lines[_ri].strip()
            if not _s:
                continue
            if _s.startswith("/*") and _s.endswith("*/"):
                continue
            if re.match(r'^loc_[0-9A-Fa-f]+:', _s):
                _last_label_idx = _ri
                break
            _has_stmt_after = True
            break
        if _last_label_idx is not None and not _has_stmt_after:
            lines.insert(_last_label_idx + 1, "    (void)0;")

        # Undefine FPU macros
        if has_fpu:
            lines.extend(FP_STACK_UNDEFS)
        lines.extend(cpu_restore)

        lines.append(f"}}")
        lines.append(f"")

        return "\n".join(lines)

    def _find_used_registers(self, instructions):
        """Find which 32-bit registers are referenced by any instruction."""
        regs = set()
        reg_map = {
            "eax": "eax", "ax": "eax", "al": "eax", "ah": "eax",
            "ebx": "ebx", "bx": "ebx", "bl": "ebx", "bh": "ebx",
            "ecx": "ecx", "cx": "ecx", "cl": "ecx", "ch": "ecx",
            "edx": "edx", "dx": "edx", "dl": "edx", "dh": "edx",
            "esi": "esi", "si": "esi",
            "edi": "edi", "di": "edi",
            "ebp": "ebp", "bp": "ebp",
            "esp": "esp", "sp": "esp",
        }
        for insn in instructions:
            for op in insn.operands:
                if op.type == "reg" and op.reg in reg_map:
                    regs.add(reg_map[op.reg])
                elif op.type == "mem":
                    if op.mem_base and op.mem_base in reg_map:
                        regs.add(reg_map[op.mem_base])
                    if op.mem_index and op.mem_index in reg_map:
                        regs.add(reg_map[op.mem_index])
        return regs

    def _find_used_xmm(self, instructions):
        """Find which XMM and MMX registers are used."""
        regs = set()
        for insn in instructions:
            for op in insn.operands:
                if op.type == "reg" and op.reg:
                    if op.reg.startswith("xmm") or op.reg.startswith("mm"):
                        regs.add(op.reg)
        return regs


class BatchTranslator:
    """Translates multiple functions and writes C source files."""

    def __init__(self, xbe_path, func_json_path, labels_json_path=None,
                 identified_json_path=None, abi_json_path=None,
                 output_dir=None, seh_prolog=None, seh_epilog=None,
                 trace_functions=None, force_returns=None,
                 coalesce_json_paths=None, protected_function_starts=None,
                 icall_sites_json_path=None):
        self.xbe_path = xbe_path
        # Per-site indirect-call targets. A saturated site reached more
        # targets than the runtime records, so it is never guarded.
        self.icall_sites = {}
        if icall_sites_json_path and os.path.exists(icall_sites_json_path):
            with open(icall_sites_json_path, "r") as f:
                for key, rec in json.load(f).items():
                    if rec.get("saturated"):
                        continue
                    self.icall_sites[int(key, 16)] = [
                        int(t, 16) for t in rec.get("targets", [])]
        self.output_dir = output_dir or os.path.join(
            os.path.dirname(__file__), "output")

        # Load XBE
        with open(xbe_path, "rb") as f:
            self.xbe_data = f.read()

        self.title = xbe_title(self.xbe_data, xbe_path)

        # Load function database
        with open(func_json_path, "r") as f:
            func_list = json.load(f)

        self.func_db = {}
        for func in func_list:
            addr = int(func["start"], 16)
            func["_addr"] = addr
            if "end" in func:
                func["end"] = int(func["end"], 16)
            self.func_db[addr] = func

        # Load labels
        self.label_db = {}
        if labels_json_path and os.path.exists(labels_json_path):
            with open(labels_json_path, "r") as f:
                labels = json.load(f)
            for lbl in labels:
                addr = int(lbl["address"], 16)
                self.label_db[addr] = lbl["name"]

        # Load classifications
        self.classification_db = {}
        if identified_json_path and os.path.exists(identified_json_path):
            with open(identified_json_path, "r") as f:
                identified = json.load(f)
            for entry in identified:
                addr = int(entry["start"], 16)
                self.classification_db[addr] = entry

        # Load ABI data
        self.abi_db = {}
        if abi_json_path and os.path.exists(abi_json_path):
            with open(abi_json_path, "r") as f:
                abi_list = json.load(f)
            for entry in abi_list:
                addr = int(entry["address"], 16)
                self.abi_db[addr] = entry

        # Recover boundaries before identifying helpers from complete bodies.
        self.translator = FunctionTranslator(
            self.xbe_data, self.func_db, self.label_db,
            self.classification_db, self.abi_db,
            seh_prolog=0, seh_epilog=0,
            trace_functions=trace_functions,
            force_returns=force_returns, icall_sites=self.icall_sites)
        self.translator.protected_function_starts = set(
            protected_function_starts or ())
        for explicit_helper in (seh_prolog, seh_epilog):
            if explicit_helper not in (None, 0):
                self.translator.protected_function_starts.add(explicit_helper)
        if coalesce_json_paths:
            self.translator.discover_static_indirect_targets(coalescing=True)
            for path in coalesce_json_paths:
                for entry in load_coalescences(path):
                    self.translator.coalesce_function(
                        entry["start"], entry["end"], entry["coalesce_starts"])
                    self.translator.discover_static_indirect_targets(
                        coalescing=True)

        helper_func_db = {
            addr: info for addr, info in self.func_db.items()
            if info.get("detection_method") != "static_indirect_table"
        }

        # Detect once here so the result can be reported and overridden from
        # the command line without retaining an address of a removed fragment.
        if seh_prolog is None or seh_epilog is None:
            found_prologs, found_epilog = detect_seh_helpers(
                helper_func_db, self.xbe_data, verbose=True)
            seh_prolog = seh_prolog if seh_prolog is not None else found_prologs
            seh_epilog = seh_epilog if seh_epilog is not None else found_epilog
        seh_prologs = tuple(sorted(_as_addr_set(seh_prolog)))
        self.seh_prolog = (None if not seh_prologs else
                           seh_prologs[0] if len(seh_prologs) == 1 else
                           seh_prologs)
        self.seh_epilog = seh_epilog

        setjmp_fn, longjmp_fn = detect_setjmp_helpers(
            helper_func_db, self.xbe_data, verbose=True)

        seh_prologs = frozenset(seh_prologs)
        self.translator.lifter.SEH_PROLOGS = seh_prologs
        self.translator.lifter.SEH_PROLOG = min(seh_prologs) if seh_prologs else None
        self.translator.lifter.SEH_EPILOG = seh_epilog
        self.translator.lifter.SEH_HELPERS = seh_prologs | (
            {seh_epilog} if seh_epilog is not None else set())
        self.translator.lifter.SETJMP_FN = setjmp_fn
        self.translator.lifter.LONGJMP_FN = longjmp_fn
        if not coalesce_json_paths:
            self.translator.discover_static_indirect_targets()
        self.translator.discover_cfg_ownership()
        self.translator.discover_switch_extents()
        self.translator.discover_jump_table_entries()

    def get_functions_by_category(self, categories=None, exclude_categories=None):
        """
        Get function addresses filtered by category.
        Returns list of (addr, func_info) tuples.
        """
        result = []
        for addr, func_info in sorted(self.func_db.items()):
            if addr in self.translator.owned_function_starts:
                continue
            cls_info = self.classification_db.get(addr, {})
            cat = cls_info.get("category", "unknown")

            if categories and cat not in categories:
                continue
            if exclude_categories and cat in exclude_categories:
                continue

            result.append((addr, func_info))
        return result

    def _make_declaration(self, addr, name):
        """Generate a function declaration string.
        All translated functions are void(void) - args pass via stack,
        return values via g_eax."""
        return f"void {name}(void)"

    def translate_single(self, addr):
        """Translate a single function by address. Returns C code string."""
        func_info = self.func_db.get(addr)
        if not func_info:
            return None
        return self.translator.translate_function(addr, func_info)

    def translate_batch(self, func_list, output_file=None, max_funcs=None,
                        verbose=False):
        """
        Translate a batch of functions.

        func_list: list of (addr, func_info) tuples
        output_file: path to write combined C output
        max_funcs: limit number of functions
        verbose: print progress

        Returns dict with statistics.
        """
        os.makedirs(self.output_dir, exist_ok=True)

        func_list = [item for item in func_list
                     if item[0] not in self.translator.owned_function_starts]

        if max_funcs:
            func_list = func_list[:max_funcs]

        stats = {
            "total": len(func_list),
            "translated": 0,
            "failed": 0,
            "total_lines": 0,
            "total_insns": 0,
        }

        c_chunks = []
        c_chunks.append("/**")
        c_chunks.append(f" * {_config.banner_name(getattr(self, 'title', None))}"
                        f" - Mechanically Translated Game Code")
        c_chunks.append(f" * Generated by tools/recomp from original Xbox x86 code.")
        c_chunks.append(f" * Functions: {len(func_list)}")
        c_chunks.append(" */")
        c_chunks.append("")
        c_chunks.append('#define RECOMP_GENERATED_CODE')
        c_chunks.append('#include "recomp_types.h"')
        c_chunks.append('#include <math.h>')
        c_chunks.append("")
        c_chunks.append("/* Forward declarations */")

        # Forward declarations
        for addr, func_info in func_list:
            name = _func_ident(addr, func_info.get("name", f"sub_{addr:08X}"))
            decl = self._make_declaration(addr, name)
            c_chunks.append(f"{decl};")
        c_chunks.append("")
        c_chunks.append("/* ═══════════════════════════════════════════════════ */")
        c_chunks.append("")

        # Translate each function
        for i, (addr, func_info) in enumerate(func_list):
            name = _func_ident(addr, func_info.get("name", f"sub_{addr:08X}"))
            if verbose and (i % 100 == 0 or i == len(func_list) - 1):
                print(f"  [{i+1}/{len(func_list)}] Translating {name} at 0x{addr:08X}...")

            code = self.translator.translate_function(addr, func_info)
            if code:
                c_chunks.append(code)
                stats["translated"] += 1
                stats["total_lines"] += code.count("\n")

                # Count instructions
                num_insns = func_info.get("num_instructions", 0)
                stats["total_insns"] += num_insns
            else:
                c_chunks.append(f"/* FAILED to translate {name} at 0x{addr:08X} */")
                c_chunks.append(f"void {name}(void) {{ /* translation failed */ }}")
                c_chunks.append("")
                stats["failed"] += 1

        # Write output
        if output_file is None:
            output_file = os.path.join(self.output_dir, "recompiled.c")

        output_text = "\n".join(c_chunks)
        with open(output_file, "w", encoding="utf-8") as f:
            f.write(output_text)

        stats["output_file"] = output_file
        stats["output_size"] = len(output_text)

        return stats

    def translate_by_category(self, categories, output_prefix=None,
                              max_per_file=500, verbose=False):
        """
        Translate functions grouped by category, one file per category.
        Returns dict with per-category stats.
        """
        os.makedirs(self.output_dir, exist_ok=True)
        all_stats = {}

        for cat in categories:
            funcs = self.get_functions_by_category(categories={cat})
            if not funcs:
                continue

            prefix = output_prefix or cat
            out_file = os.path.join(self.output_dir, f"{prefix}.c")

            if verbose:
                print(f"\nCategory: {cat} ({len(funcs)} functions)")

            stats = self.translate_batch(
                funcs, output_file=out_file,
                max_funcs=max_per_file, verbose=verbose)
            all_stats[cat] = stats

        return all_stats

    def translate_batch_split(self, func_list, output_dir, chunk_size=1000,
                              header_name="recomp_funcs.h",
                              prefix="recomp", verbose=False, manual=None,
                              wrapped=None, mmio_sections=None):
        """
        Translate functions into multiple .c files + a shared header.

        Generates:
          output_dir/recomp_funcs.h       - forward declarations for all functions
          output_dir/recomp_0000.c        - chunk 0
          output_dir/recomp_0001.c        - chunk 1
          ...
          output_dir/recomp_dispatch.c    - address -> function pointer table

        manual: addresses the project implements by hand. Their bodies are not
        emitted, so the hand-written definition is the one that links, but they
        are still declared and still count as defined for stub purposes. This
        is how a game replaces a recompiled XDK routine (a D3D8 entry point,
        say) with one that drives the host runtime instead of the hardware.

        wrapped: addresses whose entry symbol belongs to the project. The
        project's own sub_X is the function's entry; the generated body is
        still emitted, under the name sub_X_gen, for that code to call. Calls,
        the header and the dispatch table all name the project's sub_X.

        mmio_sections: names of XBE sections that opt into checked memory
        access. Each function of such a section gets its 8/16/32-bit accesses
        turned into the MMIO_RDn/MMIO_WRn accessors (mmio_rewrite.py).

        Returns dict with stats and list of generated files.
        """
        import sys
        from . import mmio_rewrite, spin_hint

        os.makedirs(output_dir, exist_ok=True)
        mmio_sections = set(mmio_sections or ())

        func_list = [item for item in func_list
                     if item[0] not in self.translator.owned_function_starts]
        manual = set(manual or ())
        wrapped = set(wrapped or ()) - manual
        # The project's entry symbol of each wrapped address, shared by the
        # definition set, the header and the dispatch table.
        wrapper_symbols = {addr: f"sub_{addr:08X}" for addr in wrapped}
        # Hand the set to the lifter so a *direct* call to a replaced
        # function routes through recomp_lookup_manual too. Without this
        # the override only took effect through a function pointer.
        # The lifter decides the entry kind per call target by address: an
        # address in both sets is a project entry and is called by its own
        # symbol; one only in manual_functions goes through the dispatcher.
        self.translator.lifter.manual_functions = manual | wrapped
        self.translator.lifter.wrapper_entry_addrs = wrapped
        manual_decls = {}

        # Translate all functions first, collecting results
        translations = []
        stats = {
            "total": len(func_list),
            "translated": 0,
            "failed": 0,
            "total_lines": 0,
            "mmio_functions": 0,
        }

        for i, (addr, func_info) in enumerate(func_list):
            name = _func_ident(addr, func_info.get("name", f"sub_{addr:08X}"))
            if verbose and (i % 500 == 0 or i == len(func_list) - 1):
                print(f"  [{i+1}/{len(func_list)}] Translating {name}...",
                      file=sys.stderr)

            if addr in manual:
                # Hand-written elsewhere: declare it, emit nothing.
                manual_decls[addr] = name
                continue

            code = self.translator.translate_function(addr, func_info)
            if code:
                # Text passes over the finished function, in this order.
                if func_info.get("section") in mmio_sections:
                    code = mmio_rewrite.rewrite(code)
                    stats["mmio_functions"] += 1
                code, loops = spin_hint.rewrite(code)
                if loops:
                    stats["spin_loops"] = stats.get("spin_loops", 0) + loops
                translations.append((addr, name, code))
                stats["translated"] += 1
                stats["total_lines"] += code.count("\n")
            else:
                # Stub for failed translations
                stub = f"/* FAILED: {name} at 0x{addr:08X} */\n"
                stub += f"void {name}(void) {{ /* translation failed */ }}\n"
                translations.append((addr, name, stub))
                stats["failed"] += 1

        # Any address called but never defined needs a stub, or the link fails.
        # These are almost all mid-function entry points the function detector
        # did not split out: a call lands a few bytes inside (or just past) a
        # function it already found. Emitting an empty stub keeps the build
        # linking; hitting one at runtime is a silent no-op, so they are
        # reported and written to their own file rather than hidden among the
        # translated chunks.
        defined = {name for _, name, _ in translations}
        defined |= set(manual_decls.values())   # hand-written, but defined
        defined |= set(wrapper_symbols.values())
        unresolved = {
            addr: name
            for addr, name in self.translator.lifter.referenced_calls.items()
            if name not in defined
        }
        stats["unresolved_stubs"] = len(unresolved)
        stats["manual_functions"] = len(manual_decls)
        stats["flag_join_warnings"] = len(getattr(self.translator, "flag_join_warnings", ()))
        stats["shift_zero_kept"] = getattr(self.translator, "shift_zero_kept", 0)
        stats["shift_zero_misses"] = len(getattr(self.translator, "shift_zero_misses", ()))
        # Instructions the lifter has no translation for become a comment, and
        # a comment is a silent no-op. Surfacing the tally is the difference
        # between "bsf is unimplemented" being a line of build output and being
        # a week of heap debugging.
        stats["unimplemented"] = {
            m: list(addrs)
            for m, addrs in self.translator.lifter.unimplemented.items()
        }

        # Generate header with all forward declarations
        header_path = os.path.join(output_dir, header_name)
        header_lines = [
            "/**",
            f" * {_config.banner_name(getattr(self, 'title', None))}"
            f" - Recompiled Function Declarations",
            f" * {stats['translated']} functions, auto-generated by tools/recomp",
            " */",
            "",
            "#ifndef RECOMP_FUNCS_H",
            "#define RECOMP_FUNCS_H",
            "",
            '#include "recomp_types.h"',
            "",
        ]
        for addr, name, _ in translations:
            decl = self._make_declaration(addr, name)
            header_lines.append(f"{decl};")

        if manual_decls:
            header_lines.append("")
            header_lines.append("/* Hand-written overrides (defined by the project) */")
            for addr in sorted(manual_decls):
                header_lines.append(
                    f"void {manual_decls[addr]}(void);  /* 0x{addr:08X} */")

        if wrapper_symbols:
            header_lines.append("")
            header_lines.append("/* Project entry points for generated "
                                "sub_X_gen bodies */")
            for addr in sorted(wrapper_symbols):
                header_lines.append(
                    f"void {wrapper_symbols[addr]}(void);  /* 0x{addr:08X} */")

        if unresolved:
            header_lines.append("")
            header_lines.append("/* Unresolved call targets (stubbed) */")
            for addr in sorted(unresolved):
                header_lines.append(f"void {unresolved[addr]}(void);")

        header_lines.extend(["", "#endif /* RECOMP_FUNCS_H */", ""])

        write_if_changed(header_path, "\n".join(header_lines))

        # recomp_types.h goes with it.
        #
        # recomp_funcs.h includes it, and a quoted include searches the
        # including file's own directory first, so putting it here is all it
        # takes for the generated code to compile. It used to live only in
        # templates/runtime/, which every new project discovered the same way:
        # `error C1083: Cannot open include file: 'recomp_types.h'`, then a hunt
        # through the tree. It is the runtime's register model, not something a
        # project writes, so the pipeline should hand it over like everything
        # else it generates.
        #
        # Refreshed every run, not written once.
        #
        # This first said "never overwritten, so a project's edits survive".
        # That was wrong, and the cost is a link error with no obvious cause:
        # the lifter and this header are two halves of one contract, so a
        # lifter that starts emitting RECOMP_ATOMIC_CAS32 against a header
        # from three weeks ago gives
        #
        #     LNK2019: unresolved external symbol RECOMP_ATOMIC_CAS32
        #
        # pointing at generated code that is perfectly correct. The Xbox
        # Dashboard hit exactly that. It is not hypothetical elsewhere either:
        # Bloodwake's and Burnout 3's copies had already drifted from the
        # template by 641 and 983 lines.
        #
        # So it tracks the template, like the .c files do. A project that
        # genuinely needs its own can put one earlier on the include path --
        # gen/ is only found because recomp_funcs.h sits beside it.
        # recomp_cpu.h (the register file) goes with it: recomp_types.h
        # includes it.
        for header in ("recomp_types.h", "recomp_cpu.h"):
            types_dst = os.path.join(output_dir, header)
            types_src = os.path.join(os.path.dirname(__file__), "..", "..",
                                     "templates", "runtime", header)
            try:
                with open(types_src, "r", encoding="utf-8") as src:
                    want = src.read()
                have = None
                if os.path.exists(types_dst):
                    with open(types_dst, "r", encoding="utf-8") as dst:
                        have = dst.read()
                if have != want:
                    with open(types_dst, "w", encoding="utf-8") as dst:
                        dst.write(want)
                    print("  %s %s (runtime register model)"
                          % ("refreshed" if have is not None else "wrote", header),
                          file=sys.stderr)
            except OSError as e:
                print(f"  WARNING: could not write {header} ({e}); copy "
                      f"it from templates/runtime/ by hand or the build will "
                      f"not find it", file=sys.stderr)

        # Split translations into chunks and write .c files
        generated_files = [header_path]
        chunks = [translations[i:i+chunk_size]
                  for i in range(0, len(translations), chunk_size)]

        # Remove chunk files a previous, larger run left behind. Projects glob
        # gen/*.c into their build, so a stale chunk keeps compiling: it still
        # defines the functions it held last time, and the build fails with a
        # wall of "redefinition; different basic types" pointing at generated
        # code that looks perfectly correct. Nothing else cleans them, and the
        # count only has to shrink once -- which it does the first time a
        # detector fix changes how many functions are found.
        for stale in sorted(glob.glob(os.path.join(output_dir,
                                                   f"{prefix}_[0-9][0-9][0-9][0-9].c"))):
            index = int(os.path.basename(stale)[len(prefix) + 1:-2])
            if index >= len(chunks):
                os.remove(stale)
                if verbose:
                    print(f"  removed stale chunk {os.path.basename(stale)}")

        for ci, chunk in enumerate(chunks):
            c_path = os.path.join(output_dir, f"{prefix}_{ci:04d}.c")
            c_lines = [
                "/**",
                f" * {_config.banner_name(getattr(self, 'title', None))}"
                f" - Recompiled code chunk {ci}",
                f" * Functions: {len(chunk)} "
                f"(0x{chunk[0][0]:08X} - 0x{chunk[-1][0]:08X})",
                " */",
                "",
                "#define RECOMP_GENERATED_CODE",
                f'#include "{header_name}"',
                '#include <math.h>',
                "",
            ]
            for addr, name, code in chunk:
                c_lines.append(code)

            write_if_changed(c_path, "\n".join(c_lines))
            generated_files.append(c_path)

            if verbose:
                print(f"  Wrote {c_path} ({len(chunk)} functions)",
                      file=sys.stderr)

        # Emit the stub bodies for call targets with no definition.
        if unresolved:
            stub_path = os.path.join(output_dir, f"{prefix}_stubs_unresolved.c")
            stub_lines = [
                "/**",
                " * Unresolved call target stubs",
                f" * {len(unresolved)} addresses called by translated code but not",
                " * detected as functions - typically mid-function entry points.",
                " * Auto-generated by tools/recomp.",
                " */",
                "",
                "#define RECOMP_GENERATED_CODE",
                f'#include "{header_name}"',
                "",
            ]
            stub_lines.append(
                "/* Each stub consumes the return address its caller pushed,")
            stub_lines.append(
                " * exactly as a real 'ret' would. An empty body leaves esp 4 bytes")
            stub_lines.append(
                " * low, and the caller then reads every subsequent stack slot off by")
            stub_lines.append(
                " * one - which surfaces far from here, as corrupted callee-saved")
            stub_lines.append(
                " * registers or a garbage local. Args are not popped: the callee's")
            stub_lines.append(
                " * stdcall byte count is read from the target's own bytes where")
            stub_lines.append(
                " * they end in a `ret N` -- guessing cdecl there silently walks")
            stub_lines.append(
                " * esp off by N on every call. */")
            stub_lines.append("")
            for addr in sorted(unresolved):
                popped = self.translator._stub_ret_bytes(addr)
                note = (f"ret {popped}" if popped else "not detected")
                stub_lines.append(
                    f"void {unresolved[addr]}(void) {{ g_esp += {4 + popped}; "
                    f"/* 0x{addr:08X}: {note} */ }}"
                )
            stub_lines.append("")

            write_if_changed(stub_path, "\n".join(stub_lines))
            generated_files.append(stub_path)

            if verbose:
                print(f"  Wrote {stub_path} ({len(unresolved)} stubs)",
                      file=sys.stderr)

        # Generate dispatch table.
        #
        # Hand-written functions belong in it too. They are declare-only here,
        # so they never reached `translations` and got no entry -- which means
        # a *direct* call to one linked fine by symbol while an *indirect* call
        # to the same address found nothing in recomp_lookup and was dropped.
        # That is a silent hole, and it grows with every function a project
        # implements natively: on Half-Life 2 it covered memcpy, memmove,
        # _initterm and atexit. The header already declares them.
        # Sorted by address: recomp_lookup binary-searches this array, so an
        # appended entry would silently break every lookup past it.
        dispatch_entries = sorted(
            [(addr, wrapper_symbols.get(addr, name), code)
             for addr, name, code in translations]
            + [(addr, name, None) for addr, name in manual_decls.items()],
            key=lambda e: e[0])
        dispatch_path = os.path.join(output_dir, f"{prefix}_dispatch.c")
        self._write_dispatch_table(dispatch_entries, dispatch_path, header_name)
        generated_files.append(dispatch_path)

        stats["files"] = generated_files
        stats["num_chunks"] = len(chunks)
        stats["chunk_size"] = chunk_size
        return stats

    def _write_dispatch_table(self, translations, output_path, header_name):
        """
        Generate a dispatch table mapping Xbox VA -> function pointer.

        Uses a sorted array + binary search for O(log n) lookup.
        """
        lines = [
            "/**",
            # getattr: the dispatch writer is exercised directly by tests
            # that build no full translator, and a banner is not worth an
            # AttributeError.
            f" * {_config.banner_name(getattr(self, 'title', None))}"
            f" - Recompiled Function Dispatch Table",
            f" * Maps {len(translations)} Xbox VAs to translated function pointers.",
            " * Auto-generated by tools/recomp",
            " */",
            "",
            "#define RECOMP_DISPATCH_H",
            f'#include "{header_name}"',
            '#include <stddef.h>',
            '#include <stdlib.h>',
            "",
            "/* Generic function pointer type */",
            "typedef void (*recomp_func_t)(void);",
            "",
            "typedef struct {",
            "    uint32_t xbox_va;",
            "    recomp_func_t func;",
            "} recomp_entry_t;",
            "",
            f"static const recomp_entry_t g_recomp_table[] = {{",
        ]

        for addr, name, _ in translations:
            lines.append(f"    {{ 0x{addr:08X}u, (recomp_func_t){name} }},")

        addrs = [addr for addr, _, _ in translations]
        flat_base = min(addrs) if addrs else 0
        flat_span = (max(addrs) - flat_base + 1) if addrs else 0

        lines.extend([
            "};",
            "",
            f"static const size_t g_recomp_table_size = "
            f"{len(translations)};",
            "",
            "/* ----------------------------------------------------------------",
            " * Flat, directly-indexed dispatch.",
            " *",
            " * Microsoft's recompiler resolves an indirect branch with a single",
            " * `jmp qword ptr [r9 + r8*8]` -- one indexed load off a table keyed",
            " * by guest address, no compare and no miss path. This is that, in C.",
            " *",
            " * The binary search below is still here and still correct. It runs",
            " * ~log2(n) iterations per indirect call, which for this title is",
            f" * about {max(1, len(translations).bit_length())} branches every time the game calls through a",
            " * vtable. The flat table turns that into a bounds check and a load.",
            " *",
            " * Costs 8 bytes per byte of guest code span. Allocated with calloc so",
            " * the untouched middle stays uncommitted rather than resident.",
            " *",
            " * recomp_dispatch_init() is optional by design: if it is never called,",
            " * or the allocation fails, recomp_lookup silently keeps using the",
            " * binary search. Nothing else in the program has to know. That is also",
            " * why this does not pre-fill manual overrides -- they cannot be",
            " * enumerated portably, so RECOMP_ICALL still consults",
            " * recomp_lookup_manual first and this only replaces the search it used",
            " * to fall through to. Behaviour is identical by construction.",
            " * ---------------------------------------------------------------- */",
            "",
            f"static const uint32_t g_flat_base = 0x{flat_base:08X}u;",
            f"static const uint32_t g_flat_span = 0x{flat_span:08X}u;",
            "static recomp_func_t *g_flat_table = NULL;",
            "",
            "int recomp_dispatch_init(void)",
            "{",
            "    size_t i;",
            "    if (g_flat_table) return 1;          /* already built */",
            "    if (!g_flat_span) return 0;",
            "    g_flat_table = (recomp_func_t *)calloc(g_flat_span,",
            "                                           sizeof(recomp_func_t));",
            "    if (!g_flat_table) return 0;         /* keep the binary search */",
            "    for (i = 0; i < g_recomp_table_size; i++) {",
            "        g_flat_table[g_recomp_table[i].xbox_va - g_flat_base] =",
            "            g_recomp_table[i].func;",
            "    }",
            "    return 1;",
            "}",
            "",
            "size_t recomp_dispatch_flat_bytes(void)",
            "{",
            "    return g_flat_table ? (size_t)g_flat_span * sizeof(recomp_func_t) : 0;",
            "}",
            "",
            "/* Flat index when built, binary search otherwise. */",
            "recomp_func_t recomp_lookup(uint32_t xbox_va)",
            "{",
            "    size_t lo, hi;",
            "    if (g_flat_table) {",
            "        uint32_t off = xbox_va - g_flat_base;",
            "        /* Unsigned: a VA below the base wraps to a huge offset and is",
            "         * rejected by the same compare, so no separate lower bound. */",
            "        return (off < g_flat_span) ? g_flat_table[off] : NULL;",
            "    }",
            "    lo = 0; hi = g_recomp_table_size;",
            "    while (lo < hi) {",
            "        size_t mid = lo + (hi - lo) / 2;",
            "        if (g_recomp_table[mid].xbox_va < xbox_va)",
            "            lo = mid + 1;",
            "        else if (g_recomp_table[mid].xbox_va > xbox_va)",
            "            hi = mid;",
            "        else",
            "            return g_recomp_table[mid].func;",
            "    }",
            "    return NULL;",
            "}",
            "",
            "/* Get the number of registered functions */",
            "size_t recomp_get_count(void)",
            "{",
            "    return g_recomp_table_size;",
            "}",
            "",
            "/* Call all registered functions (for bulk testing) */",
            "size_t recomp_call_all(void)",
            "{",
            "    size_t i;",
            "    for (i = 0; i < g_recomp_table_size; i++) {",
            "        g_recomp_table[i].func();",
            "    }",
            "    return g_recomp_table_size;",
            "}",
            "",
        ])

        write_if_changed(output_path, "\n".join(lines))
