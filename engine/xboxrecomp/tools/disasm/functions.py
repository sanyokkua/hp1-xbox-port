"""
Function boundary detection for the disassembler.

Implements multi-pass function detection with confidence scoring:
1. Known addresses (entry point)
2. Standard prologues (push ebp; mov ebp, esp)
3. CC padding boundaries (CC run after ret)
4. Call targets (destinations of call instructions)
5. Cross-validation and overlap resolution
"""

import bisect
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Set, Tuple

from . import config
from .engine import DisasmEngine, Instruction
from .loader import BinaryImage, SectionInfo
from .xrefs import XRefTracker
from .labels import LabelManager, Label, LabelType

# Instructions whose immediate is a number: it never names code to enter.
_NUMBER_IMMEDIATES = frozenset({
    "test", "and", "or", "xor", "cmp", "add", "sub", "adc", "sbb", "imul"})

# Flag use, for _reads_flags_on_entry (the translator's lists, plus the
# conditional jumps that test a register instead of a flag).
_FLAG_READERS = frozenset({
    "adc", "sbb", "rcl", "rcr", "pushf", "pushfd", "lahf", "into", "salc",
    "cmc",
})
_FLAG_WRITERS = frozenset({
    "add", "sub", "cmp", "test", "and", "or", "xor", "inc", "dec", "neg",
    "shl", "sal", "shr", "sar", "mul", "imul", "bsf", "bsr", "bt", "bts",
    "btr", "btc", "cmpxchg", "xadd", "popf", "popfd", "sahf", "comiss",
    "ucomiss", "comisd", "ucomisd", "fcomi", "fcomip", "fucomi", "fucomip",
    "fcompi", "fucompi",    # capstone's spelling of fcomip/fucomip
    "clc", "stc",
})
_FLAG_FREE_JCC = frozenset({"jecxz", "jcxz", "loop"})


def _union_lookup(ranges):
    """Return a test `addr -> bool` for membership in the union of the
    half-open ranges [lo, hi). Overlapping or touching ranges are merged
    first, so an address in any of them is found."""
    merged: List[List[int]] = []
    for lo, hi in sorted(r for r in ranges if r[0] < r[1]):
        if merged and lo <= merged[-1][1]:
            merged[-1][1] = max(merged[-1][1], hi)
        else:
            merged.append([lo, hi])
    los = [m[0] for m in merged]

    def contains(addr: int) -> bool:
        i = bisect.bisect_right(los, addr) - 1
        return i >= 0 and addr < merged[i][1]
    return contains


@dataclass
class Function:
    """A detected function with boundaries and metadata."""
    start: int
    end: int           # Address after last instruction
    name: str
    section: str = ""
    confidence: float = 0.0
    detection_method: str = ""

    # Call graph data
    calls_to: List[int] = field(default_factory=list)     # Functions this calls
    called_by: List[int] = field(default_factory=list)     # Functions that call this

    # Instruction stats
    num_instructions: int = 0
    has_prologue: bool = False

    @property
    def size(self) -> int:
        return self.end - self.start

    def to_dict(self) -> dict:
        return {
            "start": f"0x{self.start:08X}",
            "end": f"0x{self.end:08X}",
            "size": self.size,
            "name": self.name,
            "section": self.section,
            "confidence": self.confidence,
            "detection_method": self.detection_method,
            "num_instructions": self.num_instructions,
            "has_prologue": self.has_prologue,
            "calls_to": [f"0x{a:08X}" for a in self.calls_to],
            "called_by": [f"0x{a:08X}" for a in self.called_by],
        }


class FunctionDetector:
    """
    Multi-pass function boundary detector.

    Identifies function start addresses through multiple heuristics,
    then determines function boundaries by following instruction flow
    until the next function or a terminal instruction.
    """

    def __init__(self, engine: DisasmEngine, image: BinaryImage,
                 xrefs: XRefTracker, labels: LabelManager,
                 table_entry_own_body: bool = False):
        self.engine = engine
        # Give an entry that only a data table names, in a gap between two
        # functions, the body measured from it (_pass_data_ptr_targets).
        self.table_entry_own_body = table_entry_own_body
        self.image = image
        self.xrefs = xrefs
        self.labels = labels

        # Candidate function starts: address -> (confidence, method)
        self._candidates: Dict[int, Tuple[float, str]] = {}
        # Provisional entries: direct-call destinations that overlap an
        # instruction the sweep already decoded and have no entry shape of
        # their own. Whether they stay is decided only after the first build,
        # when it is known which function owns each caller
        # (_drop_unvouched_overlaps).
        self._overlapping_call_targets: Set[int] = set()

        # Final function list
        self.functions: Dict[int, Function] = {}

        # Call targets _claim_called_starts has tried (claimed or not): each is tried once.
        self._claim_tried: Set[int] = set()

        # Tail-jump targets landing inside another function: addr -> that
        # function's end. Kept out of self._candidates so they cannot truncate
        # the function they land in.
        self._alias_entries: Dict[int, int] = {}

    def detect_all(self, sections: Optional[List[SectionInfo]] = None) -> int:
        """
        Run all detection passes and build the function database.

        Args:
            sections: Sections to analyze. If None, uses all executable sections.

        Returns:
            Number of functions detected.
        """
        if sections is None:
            sections = self.image.get_code_sections()

        # A rel32 call from real code can prove a function start that the passes below lost to a linear-sweep decode
        # of data running into it (_claim_called_starts). That is only knowable once every function is, and the
        # claim changes the instruction stream every pass reads, so the passes then run again from the start.
        # A claim that changes nothing is no claim (claim_code answers None), and a target tried once is not tried
        # again. After the last claim allowed the passes run once more, so the functions always match the stream.
        seeded = dict(self._candidates)
        labels = self.labels.snapshot()
        self._claim_tried = set()
        rounds = 4
        for round_ in range(rounds + 1):
            count = self._detect_once(sections)
            if round_ == rounds:
                print(f"  {rounds} rounds of called-start claims: no more claims")
                break
            claimed = self._claim_called_starts(sections)
            if not claimed:
                break
            print(f"  {len(claimed)} called function start(s) decoded over data: "
                  + ", ".join(f"0x{a:08X}" for a in claimed) + "; detecting again")
            self._candidates = dict(seeded)
            self._overlapping_call_targets = set()
            self._alias_entries = {}
            self._data_ptr_values = set()
            self.functions.clear()
            self.labels.restore(labels)
        return count

    def _detect_once(self, sections: List[SectionInfo]) -> int:
        """One run of every detection pass (see detect_all)."""
        # Pass 1: Known addresses
        self._pass_known_addresses()

        # Pass 2: Prologue patterns
        for sec in sections:
            self._pass_prologues(sec)

        # Pass 3: CC padding boundaries
        for sec in sections:
            self._pass_cc_boundaries(sec)

        # Pass 4: Call targets
        self._pass_call_targets(sections)

        # Pass 4b: Function addresses installed into indirect-call slots
        self._pass_indirect_call_slots()

        # Pass 5: Build functions from candidates
        self._build_functions(sections)
        dropped_any = self._drop_unvouched_overlaps()
        if dropped_any:
            self.functions.clear()
            self._build_functions(sections)

        # Pass 6: Tail-jump targets. A function reached only by "jmp" and never
        # by "call" is invisible to every pass above, so it is emitted as a stub
        # that returns without unwinding the frame its jumping caller built --
        # silently corrupting the simulated stack for everything upstream. Halo
        # had 127 of these; one of them (the CRT two-arg error handler) leaked
        # 0x24 bytes per call and turned a 6-iteration init loop into 21,938
        # allocations that exhausted the heap.
        #
        # Needs the bodies from pass 5 to tell a tail jump from an ordinary
        # intra-function branch, so it runs after and rebuilds. Iterate: a newly
        # found function can itself tail-jump somewhere new.
        for _round in range(8):
            before = len(self._candidates)
            if not self._pass_tail_jump_targets(sections):
                break
            print(f"  tail-jump pass {_round}: "
                  f"+{len(self._candidates) - before} standalone, "
                  f"{len(self._alias_entries)} aliases")
            self.functions.clear()
            self._build_functions(sections)

        # Function addresses taken as an immediate. Runs once, after the
        # bodies exist: the test is whether the target lands in a gap, which
        # needs the gaps to be known. One rebuild picks up what it finds.
        if self._pass_imm_ref_targets(sections):
            self.functions.clear()
            self._build_functions(sections)

        # A function that begins immediately after a ret, with no padding.
        if self._pass_gap_prologues(sections):
            self.functions.clear()
            self._build_functions(sections)

        # Then the same for addresses that only ever exist as table entries.
        # After the immediate pass, so its results narrow the gaps first. These
        # become aliases rather than function starts, so no rebuild: aliases are
        # materialised by _build_alias_entries once boundaries are final.
        self._pass_data_ptr_targets(sections)

        # Seeds that landed inside a function rather than on its start.
        self._pass_seed_aliases()

        self._build_alias_entries()

        # Populate call graph
        self._build_call_graph()

        return len(self.functions)

    def _pass_gap_prologues(self, sections: List[SectionInfo]) -> bool:
        """A function that starts right after a ret, with no padding between.

        _pass_cc_boundaries only recognises a boundary when the compiler left
        int3 padding to the next alignment. It usually does -- but not when the
        next function happens to start on the boundary already, and then a
        clean prologue sits immediately after the previous function's ret with
        nothing to mark it.

        Nothing else covers that case either. Such a function is not a call
        target if it is only ever reached through a vtable, and the prologue
        pass looks for "push ebp; mov ebp, esp", which an FPO function like
        "sub esp, 0x18" does not have.

        Restricted to addresses in an unclaimed gap, which makes it safe by
        construction rather than by judgement: MSVC parks out-of-line tails
        after a ret too, and those look identical from here. The difference is
        that a tail belongs to the function above it, so _find_function_end has
        already walked over it and it is not in a gap. Half-Life 2 has 20 of
        these; 12 are in gaps and 8 are tails, and the gap test separates them.

        The one that mattered was 0x00476EB0, a material-system method reached
        only through a shader's vtable. Unresolved, the call was skipped rather
        than made, so eax kept a stale value that the caller then used as a
        string pointer.
        """
        bounds = sorted((f.start, f.end) for f in self.functions.values())
        starts = [b[0] for b in bounds]

        def in_a_gap(addr: int) -> bool:
            i = bisect.bisect_right(starts, addr) - 1
            return not (i >= 0 and addr < bounds[i][1])

        # One walk over the instructions gives both the ret ends to look at
        # and the destinations of conditional jumps. A block that a
        # conditional jump enters is still reachable from the code before
        # the ret, so the ret did not end anything there: such an address is
        # a label of the function above, not an entry.
        ret_ends = []
        cond_jump_destinations = set()
        for insn in self.engine.instructions.values():
            if insn.is_ret:
                ret_ends.append(insn.end_address)
            if getattr(insn, "is_cond_jump", False):
                destination = getattr(insn, "jump_target", None)
                if destination is not None:
                    cond_jump_destinations.add(destination)

        table_starts = set(getattr(self.engine, "jump_tables", {}))

        added = False
        for nxt in ret_ends:
            if nxt in self._candidates or nxt in self.functions:
                continue
            if nxt in cond_jump_destinations:
                continue
            # MSVC pads a switch table to 4 bytes after the function's last ret, often with "mov edi, edi" (8B FF),
            # which probes as a hot-patch prologue. FlatOut (Xbox) has such padding before the tables at 0x49CFC,
            # 0x4B380 and 0x137B50: each was taken for a start, its pointers decoded as jp/jnp/jl jumps into the
            # function above, and those became stubs on real code. A measured table that starts within the next
            # 4 bytes says this is padding, not a function.
            if any(t in table_starts for t in range(nxt, nxt + 4)):
                continue
            section = self.image.get_section_at_va(nxt)
            if section is None or not section.executable:
                continue
            if not in_a_gap(nxt):
                continue                    # an out-of-line tail, not a start
            # A prologue, or a whole small function.
            #
            # MSVC packs runs of constant-returning accessors -- "mov eax,
            # <address>; ret", six bytes each -- back to back with no padding,
            # and they are reached only through vtables. There is no prologue
            # to recognise because there is no frame; the entire function is
            # two instructions. Half-Life 2 has 3,147 of that exact shape, of
            # which 19 land in a gap and are found by nothing else.
            #
            # The gap restriction is what makes this safe. The same two
            # instructions appear 795 times *inside* larger functions as a
            # return path, and splitting one of those would cut a function in
            # half -- but those are covered, so they are not in a gap.
            if not (self.engine.probes_as_prologue(nxt)
                    or self.engine.probes_as_constant_stub(nxt)):
                continue
            self._add_candidate(nxt, config.CONFIDENCE_CC_BOUNDARY,
                                "gap_prologue")
            added = True

        if added:
            print("  functions recovered that follow a ret with no padding")
        return added

    def _pass_seed_aliases(self) -> None:
        """
        Turn seeded addresses that fell inside a function into alias entries.

        A seed is usually a function start the detector could not reach, but an
        indirect-branch target need not be one: Wreckless's D3DX calls
        0x0010E9C3 and 0x0010EA2D, each in the middle of a function, as
        alternate entry points that share the tail.

        Splitting the enclosing function is not an option -- that truncates the
        code the call wanted to reach. Neither is dropping it, which leaves the
        ICALL unresolved and its stub returning without the epilogue, walking
        esp off by the callee's argument bytes. An alias body, exactly as the
        tail-jump pass builds for the same shape, is callable and keeps the
        original intact.

        Runs after the bodies exist, since "inside a function" is not knowable
        before that.
        """
        seeded = sorted(addr for addr, (_conf, method) in self._candidates.items()
                        if method == "seed_vtable_thunk")
        if not seeded:
            return
        bodies = sorted((f.start, f.end) for f in self.functions.values())
        starts = [b[0] for b in bodies]
        for addr in seeded:
            if addr in self.functions:
                continue
            i = bisect.bisect_right(starts, addr) - 1
            if i < 0:
                continue
            body_start, body_end = bodies[i]
            if not (body_start < addr < body_end):
                continue
            if addr not in self._alias_entries:
                self._alias_entries[addr] = body_end

    def _add_candidate(self, addr: int, confidence: float, method: str) -> None:
        """Add a function start candidate, keeping highest confidence."""
        existing = self._candidates.get(addr)
        if existing is None or confidence > existing[0]:
            self._candidates[addr] = (confidence, method)

    def _pass_known_addresses(self) -> None:
        """Pass 1: Add known function addresses."""
        # Entry point
        self._add_candidate(
            self.image.entry_point,
            config.CONFIDENCE_KNOWN,
            "entry_point"
        )

    def _pass_prologues(self, section: SectionInfo) -> None:
        """
        Pass 2: Scan for standard function prologues.

        Looks for: push ebp (0x55); mov ebp, esp (0x8BEC or 0x89E5)
        """
        data = self.image.get_section_data(section)
        if not data:
            return

        va_start = section.virtual_addr
        i = 0
        while i < len(data) - 2:
            # Check for push ebp; mov ebp, esp
            if data[i] == 0x55:
                if (i + 2 < len(data) and
                        data[i + 1] == 0x8B and data[i + 2] == 0xEC):
                    addr = va_start + i
                    # Verify this address has a decoded instruction
                    if addr in self.engine.instructions:
                        self._add_candidate(
                            addr,
                            config.CONFIDENCE_PROLOGUE,
                            "prologue"
                        )
                    i += 3
                    continue
                elif (i + 2 < len(data) and
                      data[i + 1] == 0x89 and data[i + 2] == 0xE5):
                    addr = va_start + i
                    if addr in self.engine.instructions:
                        self._add_candidate(
                            addr,
                            config.CONFIDENCE_PROLOGUE,
                            "prologue_alt"
                        )
                    i += 3
                    continue
            i += 1

    def _pass_cc_boundaries(self, section: SectionInfo) -> None:
        """
        Pass 3: Find function boundaries at CC padding.

        Pattern: ret instruction, followed by one or more 0xCC bytes,
        followed by the start of the next function.
        """
        data = self.image.get_section_data(section)
        if not data:
            return

        va_start = section.virtual_addr
        i = 0

        while i < len(data):
            # Look for CC padding runs
            if data[i] == config.CC_PADDING:
                cc_start = i
                while i < len(data) and data[i] == config.CC_PADDING:
                    i += 1

                cc_run_length = i - cc_start

                if cc_run_length >= config.MIN_CC_RUN and i < len(data):
                    # Check what the CC run interrupts.
                    #
                    # A `ret` is the obvious terminator, but a tail call ends a
                    # function just as completely: MSVC turns "return f(x)" into
                    # a bare `jmp f` and pads to the next boundary exactly as it
                    # would after a `ret`. Only accepting `ret` left the
                    # function before such a jmp running on through the padding
                    # and swallowing the next function whole -- and a vtable
                    # slot pointing into the middle of that merged range then
                    # has no function to resolve to, so the indirect call is
                    # skipped at runtime rather than made.
                    #
                    # The back-scan has to reach 5 bytes for `jmp rel32`; at 3
                    # it could not have seen one even if it had looked. Only
                    # instructions the sweep actually decoded at that address
                    # are considered, so this cannot invent a misaligned one.
                    before_addr = va_start + cc_start
                    found_ret = False
                    for check_offset in range(1, 8):
                        check_addr = before_addr - check_offset
                        insn = self.engine.get_instruction(check_addr)
                        if (insn and insn.end_address == before_addr
                                and (insn.is_ret or insn.is_jump)):
                            found_ret = True
                            break

                    next_addr = va_start + i
                    # A single int3 is padding only when it aligns the next function (16 bytes). One that does not
                    # is an int3 statement (a __debugbreak after a jmp) inside the function: FlatOut 2's 0x70EBD
                    # sits between a jmp and the next case block of sub_000709E0, and the split cut its switch.
                    if cc_run_length == 1 and next_addr % 16:
                        found_ret = False
                    if found_ret:
                        if next_addr in self.engine.instructions:
                            self._add_candidate(
                                next_addr,
                                config.CONFIDENCE_CC_BOUNDARY,
                                "cc_boundary"
                            )
            else:
                i += 1

    def _pass_call_targets(self, sections: List[SectionInfo]) -> None:
        """
        Pass 4: Add destinations of direct call instructions as function starts.
        """
        # Build set of valid code ranges
        code_ranges = set()
        for sec in sections:
            for addr in range(sec.virtual_addr,
                              sec.virtual_addr + sec.virtual_size):
                code_ranges.add(addr)

        call_targets = self.engine.get_call_targets()
        realigned = unaligned = 0
        for target in call_targets:
            section = self.image.get_section_at_va(target)
            if not (section and section.executable):
                continue
            if (self.engine.instruction_covering(target) is not None
                    and not (self.engine.probes_as_prologue(target)
                             or self.engine.probes_as_constant_stub(target)
                             or self.engine.probes_as_vcall_thunk(target))):
                self._overlapping_call_targets.add(target)
            # A direct call to an executable address is the strongest evidence
            # of a function start there is -- stronger than a prologue match,
            # which is a guess about bytes. It used to be discarded whenever the
            # linear sweep had stepped over that exact address, which happens
            # wherever the sweep passes through data and comes out of phase.
            # Decode there instead of dropping the candidate; see
            # Engine.decode_at. On Halo 2276 this is 46 functions that were
            # becoming `g_esp += 4` no-op stubs.
            if target not in self.engine.instructions:
                # Manufacturing an instruction here is creating evidence, not
                # reading it, so require corroboration: the bytes there have to
                # decode as a function body, reaching a ret or a tail jump
                # without hitting something undecodable. A call operand read
                # out of data usually does not.
                #
                # Alignment used to be the corroboration. It is a weaker test
                # in both directions, and it silently dropped Wreckless's
                # _mtinitlocks at 0x000F211A -- a CRT function packed right
                # after a jump table at no alignment at all. Stubbed out, it
                # left the lock table all zeroes, and _lock(_LOCKTAB_LOCK)
                # recursed into _mtinitlocknum until the stack overflowed.
                # Targets that already decoded are untouched -- pre-existing
                # behaviour.
                if not self.engine.probes_as_function_body(target):
                    unaligned += 1
                    continue
                if self.engine.decode_at(target):
                    realigned += 1
                else:
                    continue  # genuinely undecodable: not code
            self._add_candidate(
                target,
                config.CONFIDENCE_CALL_TARGET,
                "call_target"
            )
        if realigned or unaligned:
            print(f"  Realigned {realigned} call targets the sweep stepped over"
                  f" ({unaligned} rejected: bytes do not decode as a function)")

    def _drop_unvouched_overlaps(self) -> bool:
        """Settle the provisional entries recorded by _pass_call_targets.

        Such an entry overlaps decoded code, so the only evidence that it
        starts a function is the calls that reach it. A call is credible when
        the instruction lies inside a built function whose own standing does
        not rest on calls from unowned bytes alone. An entry with no credible
        call loses its candidate record.

        The result depends on order, on purpose (it is what the shipped
        lifts were made with): entries are settled from the lowest address
        up, against a set of the functions that rest on unowned calls that
        is taken once at the start and then loses each entry as that entry
        is removed. A function whose provisional record was removed thus
        vouches, through the calls inside it, for higher entries settled
        after it, but not for lower ones settled before it.

        Returns True when at least one entry was removed.
        """
        if not self._overlapping_call_targets:
            return False
        bounds = sorted((f.start, f.end) for f in self.functions.values())
        starts = [b[0] for b in bounds]

        def owning_function(addr: int) -> Optional[int]:
            i = bisect.bisect_right(starts, addr) - 1
            if i >= 0 and addr < bounds[i][1]:
                return bounds[i][0]
            return None

        # Call destination -> the owning function of each call to it (None for
        # a call in bytes no built function covers).
        caller_owners: Dict[int, List[Optional[int]]] = {}
        for insn in self.engine.instructions.values():
            destination = getattr(insn, "call_target", None)
            if destination is not None:
                caller_owners.setdefault(destination, []).append(
                    owning_function(insn.address))

        def is_provisional_call_entry(addr: int) -> bool:
            record = self._candidates.get(addr)
            return record is not None and record[1] == "call_target"

        # Functions that make calls but are known only through calls from
        # bytes no built function owns, or through their own call to their
        # start (data does not vouch for itself): a call made inside one is
        # no evidence.
        calling_functions = {o for owners in caller_owners.values()
                             for o in owners if o is not None}
        unowned_only = {f for f in calling_functions
                        if is_provisional_call_entry(f)
                        and all(o is None or o == f
                                for o in caller_owners.get(f, ()))}

        removed = []
        for entry in sorted(self._overlapping_call_targets):
            if not is_provisional_call_entry(entry):
                continue
            if any(o is not None and o not in unowned_only
                   for o in caller_owners.get(entry, ())):
                continue
            del self._candidates[entry]
            unowned_only.discard(entry)
            removed.append(entry)
        if removed:
            print("  Provisional call entries removed (no credible caller): "
                  + ", ".join(f"0x{a:08X}" for a in removed))
        return bool(removed)

    def _claim_called_starts(self, sections: List[SectionInfo]) -> List[int]:
        """
        Direct call targets that a rel32 call from real code proves, decoded over the data decode covering them.

        The linear sweep decodes a byte table as instructions, and the last one can run into the function packed
        right after it. A call to that function then splits a decoded instruction, and _drop_unvouched_overlaps,
        which runs before every function is known, can take its callers for data: Harry Potter GoF's 0x1B2F0 (a
        switch after its neighbour's index table) has three callers, in 0x1B3C0 and in 0x1C270, and 0x1C270 is only
        found later, through a vtable. The function was dropped and its callers called a stub.

        Here every function is known. A rel32 call on the final decode of a function that is not itself a body
        decoded out of data (a call target called only from outside every function) is evidence for a function start
        at its target, and it wins over the decoded instruction covering the target where no such function holds that
        instruction on its final decode: those bytes are not proven to be code. engine.claim_code discards it, decodes
        from the target (its switch arms too) and the caller runs the passes again. A covering instruction that real
        code does hold leaves everything as it was. Returns the targets claimed.
        """
        code = [(s.virtual_addr, s.virtual_addr + s.virtual_size) for s in sections]
        call_sites: Dict[int, List[int]] = {}
        for insn in self.engine.instructions.values():
            t = insn.call_target
            if insn.is_call and t is not None and any(lo <= t < hi for lo, hi in code):
                call_sites.setdefault(t, []).append(insn.address)
        covered = sorted(t for t in call_sites if self.engine.instruction_covering(t) is not None)
        if not covered:
            return []

        funcs = sorted(self.functions.values(), key=lambda f: f.start)
        starts = [f.start for f in funcs]
        reach = []                                  # the furthest end of funcs[0..k]: aliases overlap their body
        for f in funcs:
            reach.append(max(f.end, reach[-1]) if reach else f.end)
        sec_end = {s.name: s.virtual_addr + s.virtual_size for s in sections}
        decoded = sorted(self.engine.instructions)
        streams: Dict[Tuple[int, int], Set[int]] = {}
        evidence: Dict[int, bool] = {}              # target -> a live real caller proves it (cleared on every edit)

        def stream(start: int, end: int) -> Set[int]:
            if (start, end) not in streams:
                streams[(start, end)] = self._final_decode(start, end, decoded)
            return streams[(start, end)]

        def holding(addr: int):
            """The functions whose range holds addr."""
            k = bisect.bisect_right(starts, addr) - 1
            while k >= 0 and reach[k] > addr:
                if funcs[k].end > addr:
                    yield funcs[k]
                k -= 1

        def rests_on_data(f) -> bool:
            """A call target whose every caller lies outside every function, or in itself: a body decoded out of
            data does not vouch for itself with a call to its own start."""
            if f.detection_method != "call_target":
                return False
            return not any(h.start != f.start and not (f.start <= a < f.end)
                           for a in call_sites.get(f.start, []) for h in holding(a))

        def proven(addr: int) -> bool:
            return any(addr in stream(f.start, f.end) and not rests_on_data(f) for f in holding(addr))

        def owner(addr: int):
            """A real body (not an alias, not decoded out of data) that has addr on its final decode past its
            start: addr is a label of that function. Judged on the body as it is without a cut at addr: a call
            target is a candidate start, so the function it is a label of was built ending there."""
            k = bisect.bisect_left(starts, addr) - 1
            before = [funcs[k]] if k >= 0 and funcs[k].end <= addr else []
            for f in list(holding(addr)) + before:
                if f.start == addr or f.detection_method == "tail_jump_alias" or rests_on_data(f):
                    continue
                end = f.end
                if end <= addr:
                    j = bisect.bisect_right(starts, addr)
                    nxt = starts[j] if j < len(starts) else None
                    end = self._find_function_end(f.start, nxt, sec_end.get(f.section))
                if end > addr and addr in stream(f.start, end):
                    return f
            return None

        def proves(target: int) -> bool:
            """A rel32 call to target, on a real function's final decode now, and target no label of another."""
            if target not in evidence:
                insns = self.engine.instructions
                evidence[target] = (owner(target) is None and any(
                    a in insns and insns[a].is_call and insns[a].call_target == target and proven(a)
                    for a in call_sites[target]))
            return evidence[target]

        pointers = getattr(self, "_data_ptr_values", set())

        def real_start(f) -> bool:
            """Not decoded out of data. An alias (a tail-jump or data-pointer target) counts when a word in data
            points at it (a function reached only through a vtable is one: a bogus body decoded over a table may
            hold the bytes before it) or when its first byte lies inside no instruction real code holds."""
            if rests_on_data(f):
                return False
            if f.detection_method == "tail_jump_alias":
                return f.start in pointers or not any(proven(c.address) for c in self.engine._overlapping(f.start, 1))
            return True

        def owned_start(addr: int) -> bool:
            """Starts a claim must not run over: real functions', and the other targets real callers prove."""
            if addr in call_sites and self.engine.instruction_covering(addr) is not None and proves(addr):
                return True
            f = self.functions.get(addr)
            return f is not None and real_start(f)

        def changed(addr: int, added: bool) -> None:
            """Keep `decoded` exact while a claim edits the stream; every cached decode and proof may be stale."""
            k = bisect.bisect_left(decoded, addr)
            if added:
                if k == len(decoded) or decoded[k] != addr:
                    decoded.insert(k, addr)
            elif k < len(decoded) and decoded[k] == addr:
                del decoded[k]
            streams.clear()
            evidence.clear()

        claimed = []
        for target in covered:
            # The evidence is checked against the stream as it is now: an earlier claim may have erased a call.
            if target in self._claim_tried or self.engine.instruction_covering(target) is None or not proves(target):
                continue
            if not self.engine.probes_as_function_body(target):
                continue
            self._claim_tried.add(target)
            if self.engine.claim_code(target, lambda insn: not proven(insn.address),
                                      owned_start=owned_start, on_change=changed) is None:
                continue
            claimed.append(target)
        return claimed

    def _pass_indirect_call_slots(self) -> None:
        """
        Pass 4b: An immediate written into a memory slot that is elsewhere the
        operand of an indirect call is a function address.

        A function whose address is only ever taken -- never the operand of a
        direct call, never the target of a jump -- is invisible to every other
        pass. It gets no dispatch entry, and every indirect call to it lands on
        a target the recompiler cannot resolve.

        Only immediates stored into a slot something actually calls through
        count. That is the whole of the evidence: the value is provably used as
        a call target. Promoting every in-image immediate would drag in string
        and table addresses, and a spurious start inside a real function
        truncates it, which is worse than missing one.

        Wreckless: `mov dword ptr [0x1D1938], 0xF643B` installs the
        InitializeCriticalSectionAndSpinCount fallback thunk, which
        `call dword ptr [0x1D1938]` six instructions later invokes. Unresolved,
        the call returned 0, _mtinitlocks read that as failure and bailed after
        lock 0, and _lock(_LOCKTAB_LOCK) then recursed through _mtinitlocknum
        until the stack overflowed.
        """
        slots = set(self.engine.get_indirect_call_refs())
        if not slots:
            return
        found = 0
        for insn in list(self.engine.instructions.values()):
            if insn.memory_ref not in slots or insn.imm_ref is None:
                continue
            target = insn.imm_ref
            section = self.image.get_section_at_va(target)
            if not (section and section.executable):
                continue
            if target not in self.engine.instructions:
                if not self.engine.probes_as_function_body(target):
                    continue
                if not self.engine.decode_at(target):
                    continue
            self._add_candidate(
                target,
                config.CONFIDENCE_CALL_TARGET,
                "indirect_call_slot"
            )
            found += 1
        if found:
            print(f"  {found} function address(es) installed into"
                  f" indirect-call slots")

    def _pass_imm_ref_targets(self, sections: List[SectionInfo]) -> bool:
        """
        An immediate that points into unclaimed executable bytes and decodes as
        a whole function body is a function whose address was taken.

        _pass_indirect_call_slots already promotes an immediate stored into a
        slot that something calls through by name. That is the strong evidence,
        and it misses the ordinary C++ case entirely: a function pointer written
        into an object field and later invoked as `call dword ptr [reg]` has no
        fixed slot to match against.

        Half-Life 2's CUtlRBTree constructor does exactly that --
        `mov dword ptr [esi], 1D0F8h` installs the comparator, and the tree
        calls it through `this`. Both of its comparators sat in a 42-byte hole
        between two detected functions, so neither existed. Every tree search
        called an address the recompiler could not resolve, got 0 back, and
        descended into a node that was never there.

        The evidence here is weaker than a named slot, so the filter carries the
        weight, and it is the *gap* that does most of the work: the target has
        to land in executable bytes that no function already covers, and decode
        from there to a ret or a tail jump without hitting anything invalid. A
        string or table address fails the decode; an offset into a real function
        fails the gap. A spurious start inside a function would truncate it,
        which is worse than missing one -- hence testing coverage rather than
        just membership.

        Runs after _build_functions for that reason, and returns whether it
        added anything so the caller can rebuild.
        """
        bounds = sorted((f.start, f.end) for f in self.functions.values())
        starts = [b[0] for b in bounds]

        def inside_a_function(addr: int) -> bool:
            i = bisect.bisect_right(starts, addr) - 1
            return i >= 0 and addr < bounds[i][1]

        # Collect distinct targets first. The instruction dict holds millions of
        # entries and the same address is taken over and over, so probing per
        # instruction rather than per address is the difference between seconds
        # and not finishing.
        # Only the sections actually being analysed as code. An XBE marks
        # .rdata and .data executable, so `section.executable` alone lets a
        # string or a vtable through -- and .rdata disassembles happily into
        # bound/popal/arpl, which then fails to compile. The caller's section
        # list is the real answer to "is this code".
        code_ranges = [(sec.virtual_addr, sec.virtual_addr + sec.virtual_size)
                       for sec in sections]

        def in_code_section(addr: int) -> bool:
            return any(lo <= addr < hi for lo, hi in code_ranges)

        # Where the referencing instruction lives decides whether its
        # immediate may name code. In the D3D section immediates are the words
        # of GPU command streams, and those can equal a code address by
        # chance; elsewhere they are taken at face value. A section without a
        # name is not D3D.
        in_command_stream_code = _union_lookup(
            (sec.virtual_addr, sec.virtual_addr + sec.virtual_size)
            for sec in sections
            if (getattr(sec, "name", "") or "").upper() == "D3D")

        targets = set()
        for insn in self.engine.instructions.values():
            target = insn.imm_ref
            if target is None or target in self.functions:
                continue
            if in_command_stream_code(insn.address):
                continue
            if inside_a_function(target) or not in_code_section(target):
                continue
            targets.add(target)

        found = 0
        for target in sorted(targets):
            # An immediate alone cannot justify splitting an instruction the
            # sweep already decoded. It may be an integer constant that happens
            # to fall in an as-yet unclaimed code gap. Keep the same prologue
            # exception as explicit seeds so an out-of-phase sweep can recover.
            if (self.engine.instruction_covering(target) is not None
                    and not (self.engine.probes_as_prologue(target)
                             or self.engine.probes_as_constant_stub(target)
                             or self.engine.probes_as_vcall_thunk(target))):
                continue
            # A ret, not merely a terminator: an immediate is weak evidence,
            # so the probe has to reject data that happens to disassemble. The
            # cap also keeps a wrong guess from walking the rest of the section.
            # ...or a virtual-call thunk, which never reaches a ret: it
            # dispatches through the vtable and is gone. Those are taken by
            # address and passed around as values, so an immediate is exactly
            # how they show up.
            if not (self.engine.probes_as_returning_body(target)
                    or self.engine.probes_as_vcall_thunk(target)):
                continue
            if target not in self.engine.instructions:
                if not self.engine.decode_at(target):
                    continue
            self._add_candidate(target, config.CONFIDENCE_IMM_REF,
                                "imm_ref_target")
            found += 1

        if found:
            print(f"  {found} function address(es) taken as an immediate")
        return found > 0

    def _pass_tail_jump_targets(self, sections: List[SectionInfo]) -> bool:
        """
        Pass 6: Add the target of every unconditional jmp that leaves the body
        of the function containing it.

        Deliberately NOT conditional branches. A jcc is not a terminator, so a
        jcc target past the end of its own function almost always means the
        body was measured short, not that a function starts there -- and
        registering it splits the function instead of extending it. Tried on
        Halo 2276: +15 functions, but two of them landed inside an existing
        body and a third function lost 0xA0 bytes off its end.

                Returns True if any new candidate was added.
        """
        bodies = sorted((f.start, f.end) for f in self.functions.values())
        starts = [b[0] for b in bodies]
        added = False

        for insn in self.engine.instructions.values():
            if not insn.is_jump or insn.is_cond_jump:
                continue
            target = insn.jump_target
            if target is None or target in self._candidates:
                continue
            if target not in self.engine.instructions:
                continue

            # The jump is a tail jump only if it leaves its own function.
            i = bisect.bisect_right(starts, insn.address) - 1
            if i < 0:
                continue
            body_start, body_end = bodies[i]
            if insn.address >= body_end:
                continue            # not inside any known function
            if body_start <= target < body_end:
                continue            # ordinary intra-function branch

            section = self.image.get_section_at_va(target)
            if section is None or not section.executable:
                continue

            # Does the target land inside some *other* function? The CRT does
            # this constantly -- _startOneArgErrorHandling jumps into the middle
            # of _startTwoArgErrorHandling to share its tail. Registering that
            # address as an ordinary candidate would truncate the function it
            # lands in, breaking the very code it wanted to reach. Record it as
            # an alias entry instead: same end address, translated separately.
            j = bisect.bisect_right(starts, target) - 1
            if j >= 0 and bodies[j][0] < target < bodies[j][1]:
                if target not in self._alias_entries:
                    self._alias_entries[target] = bodies[j][1]
                    added = True
                continue

            self._add_candidate(target, config.CONFIDENCE_TAIL_JUMP,
                                "tail_jump_target")
            added = True

        added = self._pass_cond_branch_orphans(bodies, starts) or added
        return added

    def _pass_data_ptr_targets(self, sections: List[SectionInfo]) -> bool:
        """
        A code pointer stored in a data section is a function whose address is
        only ever taken at run time.

        _pass_imm_ref_targets catches an address that appears as an immediate in
        code. It cannot catch one that only ever exists as a *value in a table*
        -- a vtable the compiler emitted into .rdata, a callback array, a
        dispatch table. RTTI recovery covers vtables belonging to polymorphic
        classes; nothing covers the rest.

        Half-Life 2 shows why that matters. Its boot reached module loading and
        then stopped on one unresolved indirect call after another --
        0x00427F80, 0x005AC780, 0x00581CC0 -- each a clean function reached
        through a table, each found only by running the title and reading the
        indirect-call feedback. There are 4,892 of them in this binary.

        Same filter as the immediate pass, and the gap does the same work: the
        target must land in executable bytes no function already covers, and
        must decode to a ret. A data word that happens to fall in a code
        section's range fails the decode; an offset into a real function fails
        the gap.
        """
        code_ranges = [(sec.virtual_addr, sec.virtual_addr + sec.virtual_size)
                       for sec in sections]
        code_names = {sec.name for sec in sections}

        def in_code_section(addr: int) -> bool:
            return any(lo <= addr < hi for lo, hi in code_ranges)

        bounds = sorted((f.start, f.end) for f in self.functions.values())
        starts = [b[0] for b in bounds]

        def inside_a_function(addr: int) -> bool:
            i = bisect.bisect_right(starts, addr) - 1
            return i >= 0 and addr < bounds[i][1]

        # Deliberately NOT filtering out targets inside a function. That guard
        # belongs to the immediate pass, which creates function *starts* and
        # would split whatever it landed in. This pass creates aliases, and
        # inside-a-function is precisely what an alias is for: an alternate
        # entry point sharing the enclosing body.
        #
        # It matters. MSVC merges runs of tiny C++ constructor thunks into one
        # body -- sub_005C10D6 covers 2,246 bytes of them -- so 45 of Half-Life
        # 2's static initialisers are addresses inside another function and
        # nowhere else. Excluding them left those constructors with no body at
        # all, and _initterm silently skipped every one.
        targets = set()
        for sec in self.image.sections:
            if sec.name in code_names:
                continue                    # scan data, not code
            data = self.image.get_section_data(sec)
            if not data:
                continue
            for off in range(0, len(data) - 3, 4):
                value = int.from_bytes(data[off:off + 4], "little")
                if in_code_section(value):
                    targets.add(value)

        # Alias entries, not candidates.
        #
        # Registering these as function starts measurably hurt: Half-Life 2
        # went from 5,305 constructors to 5,260 and from 1 clobbered
        # callee-saved register to 13, and the generated code shrank by 70%.
        # A start inside a gap does not truncate an already-measured body, but
        # it does stop its neighbour *extending* into that gap on the rebuild,
        # and plenty of bodies legitimately reach past their first measurement
        # via an out-of-line tail.
        #
        # An alias is the whole point: a callable entry that shares the
        # enclosing extent, built after every boundary is fixed, so it cannot
        # clamp anyone. Exactly what the tail-jump pass does for the same shape.
        section_end = {}
        for sec in sections:
            section_end[sec.name] = sec.virtual_addr + sec.virtual_size

        self._data_ptr_values = targets     # _build_alias_entries keeps these
        found = 0
        for target in sorted(targets):
            if target in self.functions or target in self._alias_entries:
                continue
            j = bisect.bisect_right(starts, target) - 1
            if j >= 0 and bounds[j][0] < target < bounds[j][1]:
                # Inside a function, so the bytes are known to be code and the
                # only real question is whether the address is an instruction
                # boundary rather than the middle of one. Requiring a ret here
                # would be wrong: MSVC's constructor thunks are
                # `mov ecx, <this>; jmp <ctor>` and end in a tail jump, which
                # is exactly what the strict probe rejects. Share the enclosing
                # end, as the tail-jump pass does.
                if target not in self.engine.instructions:
                    continue
                end = bounds[j][1]
            else:
                # In a gap there is no enclosing body vouching for the bytes,
                # so require two things instead of one: the address is an
                # instruction boundary the sweep already found, and the stream
                # from it reaches a ret *or* a tail jump.
                #
                # Insisting on a ret was too strict. MSVC emits C++ constructor
                # thunks as `mov ecx, <this>; jmp <ctor>`, and a whole run of
                # them can sit between two detected functions -- 45 of Half-Life
                # 2's static initialisers are exactly that, in the gap after
                # sub_005C0FB0. Their `push .. call .. ret` siblings passed the
                # strict probe and they did not, which is a distinction with no
                # meaning: both are entry points named by the same table.
                #
                # Padding is what the boundary check buys: a run of int3 is not
                # an instruction the sweep records a start for, and a table does
                # not point into it anyway.
                if target not in self.engine.instructions:
                    continue
                first = self.engine.instructions[target]
                if first.mnemonic.lower() in ("int3", "nop"):
                    continue
                # A body of its own may be long before its first ret or jmp,
                # so with that setting only decoding decides, not length.
                walk = {} if self.table_entry_own_body else {"max_insns": 64}
                if not self.engine.probes_as_function_body(target, **walk):
                    continue
                i = bisect.bisect_right(starts, target)
                sec = self.image.get_section_at_va(target)
                end = starts[i] if i < len(starts) else section_end.get(
                    sec.name if sec else "", target + 4)
                # Otherwise the entry runs to the next detected function: in a
                # gap full of such entries each gets all the ones after it.
                if self.table_entry_own_body:
                    end = self._find_function_end(target, end, end)
            if end <= target:
                continue
            self._alias_entries[target] = end
            found += 1

        if found:
            print(f"  {found} function address(es) found in data tables")
        return found > 0

    def _pass_cond_branch_orphans(self, bodies, starts) -> bool:
        """
        A conditional branch out of its function into unclaimed bytes.

        The pass above excludes jcc for a good reason -- a jcc target past the
        end of its own function usually means the body was measured short, and
        registering a function start there splits it instead of extending it.
        But the code still has to exist somewhere, and when it does not, the
        branch is lifted as a call to a stub that pops a return address and
        returns.

        That is not a small loss. MSVC parks an out-of-line block of realloc
        (sub_005B2C88) at 0x005B2D38 and reaches it with `jne`. Half-Life 2's
        realloc was truncated at 0x005B2D2A because a helper at 0x005B2D2F is
        separately called, so the block became orphaned and the branch went to
        a stub -- meaning the *common* path of realloc never ran its SEH
        epilogue. esp came back unrestored and ebx/esi/edi were never popped,
        so every CUtlMemory::Grow got a garbage buffer and every growable
        container in the game was quietly corrupt.

        Registering an alias rather than a candidate is what makes this safe:
        aliases are built after the bodies are measured, so they cannot clamp
        anyone's end, which is precisely the failure the jcc exclusion was
        protecting against. A target inside another function's body becomes
        an alias of that body (a decoded instruction is evidence enough). A
        target in a gap must decode to a ret (or a tail jump), so a
        mis-measured body's interior does not qualify on the strength of one
        branch.
        """
        added = False
        decoded = sorted(self.engine.instructions)
        streams = {}

        def final_decode(body):
            if body not in streams:
                streams[body] = self._final_decode(body[0], body[1], decoded)
            return streams[body]

        for insn in list(self.engine.instructions.values()):
            if not insn.is_cond_jump:
                continue
            target = insn.jump_target
            if target is None or target in self._alias_entries:
                continue
            if target in self._candidates or target in self.functions:
                continue

            i = bisect.bisect_right(starts, insn.address) - 1
            if i < 0:
                continue
            body_start, body_end = bodies[i]
            if insn.address >= body_end:
                continue                    # not inside any known function
            if body_start <= target < body_end:
                continue                    # ordinary intra-function branch
            # Only a jcc the body really holds: one on its final decode, not
            # an obsolete stream the sweep decoded out of phase (HP1's `loop`
            # at 0x2EC01, one byte into a mov, made a dead alias).
            if insn.address not in final_decode(bodies[i]):
                continue

            j = bisect.bisect_right(starts, target) - 1
            if j >= 0 and bodies[j][0] <= target < bodies[j][1]:
                # Inside another function's body. The pass above makes an alias
                # for a jmp there, but not for a jcc, so the branch was lifted
                # as a call to a stub that pops its stdcall bytes and returns,
                # skipping the shared tail. HP4 GoF's sub_0008FFD0 was cut in
                # two by a seed on its loop head (0x8FFF0); its `je 0x90013`
                # then skipped the epilogue's four pops, so its caller's caller
                # got esi = 1. An alias cannot clamp a body, so this is as safe
                # as for jmp; the jcc is a branch, so _build_alias_entries keeps
                # it even where the target reads flags first. The target must
                # start an instruction of that body's final decode, not sit
                # inside one.
                if target in final_decode(bodies[j]):
                    self._alias_entries[target] = bodies[j][1]
                    added = True
                continue

            section = self.image.get_section_at_va(target)
            if section is None or not section.executable:
                continue
            # A block that ends in an unconditional jmp instead of a ret is
            # the other half of this shape, and rejecting it left the branch
            # pointing at a stub just the same. Half-Life 2's _lock helper
            # (sub_005BE146) exits its scan loop into two such blocks at
            # 0x005BE244 and 0x005BE250; both were emitted as stubs that
            # returned without running the function's __finally, so _unlock
            # never ran. The CRT lock was taken 15 times and released none,
            # and the next thread to want it waited forever -- a level load
            # that deadlocked two thirds of the way in, with nothing in the
            # log to connect it to a missed function boundary.
            tail = self.engine.block_tail_jump(target)
            if not (self.engine.probes_as_returning_body(target, max_insns=256)
                    or self.engine.probes_as_vcall_thunk(target)
                    or tail is not None):
                continue

            # Run to the next known function start, or the section end.
            k = bisect.bisect_right(starts, target)
            end = starts[k] if k < len(starts) else (section.virtual_addr
                                                    + section.virtual_size)
            self._alias_entries[target] = end
            added = True

            # Where that jump lands has to be addressable too, or the block we
            # just recovered ends in a call to a stub and nothing is gained.
            # Landing inside a function is the ordinary case -- it is the rest
            # of the loop -- and the alias mechanism already exists for it.
            if tail is not None and tail not in self._alias_entries                     and tail not in self._candidates and tail not in self.functions:
                m = bisect.bisect_right(starts, tail) - 1
                # The same rule as for a jcc: the landing must start an
                # instruction of that body's final decode.
                if (m >= 0 and bodies[m][0] < tail < bodies[m][1]
                        and tail in final_decode(bodies[m])):
                    self._alias_entries[tail] = bodies[m][1]

        if added:
            print("  conditional-branch orphans recovered as alias entries")
        return added

    def _final_decode(self, start: int, end: int, decoded) -> set:
        """The instruction starts of a body as the translator decodes it: from
        its start, one instruction after another; where nothing was decoded at
        an instruction's end (data the sweep skipped), from the next decoded
        address. engine.instructions also keeps obsolete decodes that overlap
        these (decode_at leaves the stream it realigned over in place); they
        are not on it. `decoded` is the sorted list of decoded addresses."""
        out = set()
        insns = self.engine.instructions
        addr = start
        while addr < end:
            insn = insns.get(addr)
            if insn is None:
                # The next decoded address; `decoded` may still list one a claim has deleted since: skip those.
                k = bisect.bisect_left(decoded, addr)
                while k < len(decoded) and (decoded[k] <= addr or decoded[k] not in insns):
                    k += 1
                if k == len(decoded) or decoded[k] >= end:
                    break
                addr = decoded[k]
                continue
            out.add(addr)
            addr = insn.end_address
        return out

    def _reads_flags_on_entry(self, addr: int, max_insns: int = 32) -> bool:
        """Whether straight-line code from `addr` reads a flag before setting
        one: a jcc, setcc, cmovcc, adc/sbb and the like."""
        insn = self.engine.instructions.get(addr)
        for _ in range(max_insns):
            if insn is None:
                return False
            mnemonic = insn.mnemonic.lower()
            if ((insn.is_cond_jump and mnemonic not in _FLAG_FREE_JCC)
                    or mnemonic in _FLAG_READERS
                    or mnemonic.startswith(("set", "cmov", "fcmov"))):
                return True
            if (mnemonic in _FLAG_WRITERS or insn.is_call or insn.is_ret
                    or insn.is_jump):
                return False
            insn = self.engine.instructions.get(insn.end_address)
        return False

    def _code_starts_fresh(self, addr: int, by_end, max_insns: int = 32
                           ) -> bool:
        """Whether the code before `addr` ends (a ret, jump, call or padding)
        before any flag setter: an entry there may read flags its caller set
        (a carry in). Code that sets flags and runs straight into `addr`
        makes it the second half of a flag test; no decode ending at `addr`
        means `addr` is inside another instruction. Neither is an entry."""
        insn = by_end.get(addr)
        for _ in range(max_insns):
            if insn is None:
                return False
            mnemonic = insn.mnemonic.lower()
            if mnemonic in _FLAG_WRITERS:
                return False
            if (insn.is_call or insn.is_ret or insn.is_jump
                    or mnemonic in ("int3", "nop") or insn.is_nop):
                return True
            insn = by_end.get(insn.address)
        return False

    def _build_alias_entries(self) -> None:
        """
        Emit a Function for each tail-jump target that lands inside another
        function, running from the target to that function's end.

        The overlap is deliberate: the translator produces a second body for the
        shared tail, which costs a little code size and makes the entry point
        callable. The alternative -- a stub that returns immediately -- silently
        skips the epilogue and leaks the caller's frame.
        """
        # Addresses code reaches: branches, calls, and immediates a mov or
        # push stores (`push offset fn`, `mov reg, offset fn`: a pointer the
        # code may call through). An immediate an arithmetic or test
        # instruction uses is a number, never an address something enters
        # (`test ebx, 0x40400`).
        branched = set()
        by_end = {}
        for insn in self.engine.instructions.values():
            by_end[insn.end_address] = insn
            for target in (insn.jump_target, insn.call_target):
                if target is not None:
                    branched.add(target)
            if (insn.imm_ref is not None
                    and insn.mnemonic.lower() not in _NUMBER_IMMEDIATES):
                branched.add(insn.imm_ref)
        # A seed is an entry by hand; a word in a data table may be a pointer.
        branched |= {a for a, (_c, method) in self._candidates.items()
                     if method.startswith("seed")}
        branched |= getattr(self, "_data_ptr_values", set())
        for addr, end in sorted(self._alias_entries.items()):
            if addr in self.functions:
                continue
            insns = self.engine.get_instructions_in_range(addr, end)
            if not insns:
                continue
            if (addr not in branched and self._reads_flags_on_entry(addr)
                    and not self._code_starts_fresh(addr, by_end)):
                # The second half of a flag test, or a flag read inside
                # another instruction, that nothing reaches: a function
                # starts with its flags unset, so an entry here would take
                # the jcc on a constant. An arithmetic immediate that happens
                # to equal the address (`test ebx, 0x40400`) is the usual
                # source. A real entry reached only through a pointer may read
                # flags its caller set (a carry in), but code before it ends
                # first. A seed, a data word or a mov or push immediate keeps
                # the entry: it may be a pointer; the translator warns when it
                # reads flags no code hands over.
                continue
            section = self.image.get_section_at_va(addr)
            sec_name = section.name if section else ""
            label = self.labels.get(addr)
            name = label.name if label else f"sub_{addr:08X}"
            if not label:
                self.labels.auto_name_function(
                    addr, sec_name, config.CONFIDENCE_TAIL_JUMP)
            self.functions[addr] = Function(
                start=addr,
                end=end,
                name=name,
                section=sec_name,
                confidence=config.CONFIDENCE_TAIL_JUMP,
                detection_method="tail_jump_alias",
                num_instructions=len(insns),
                has_prologue=False,
            )

    def _build_functions(self, sections: List[SectionInfo]) -> None:
        """
        Pass 5: Build Function objects from candidates.

        Determines function boundaries by finding the extent of each
        function (up to the next function start or unreachable point).
        """
        # Sort candidates by address
        sorted_starts = sorted(self._candidates.keys())
        if not sorted_starts:
            return

        # Build section boundary lookup
        sec_ranges = {}
        for sec in sections:
            sec_ranges[sec.name] = (sec.virtual_addr,
                                    sec.virtual_addr + sec.virtual_size)

        # Create functions
        for idx, start_addr in enumerate(sorted_starts):
            confidence, method = self._candidates[start_addr]

            # Determine section
            section = self.image.get_section_at_va(start_addr)
            sec_name = section.name if section else ""

            # Determine end address:
            # Walk instructions until we hit the next function start,
            # leave the section, or reach an unconditional terminator
            # with no fall-through.
            if idx + 1 < len(sorted_starts):
                next_func = sorted_starts[idx + 1]
            else:
                next_func = None

            # Section end boundary
            sec_end = None
            if section:
                sec_end = section.virtual_addr + section.virtual_size

            end_addr = self._find_function_end(start_addr, next_func, sec_end)

            # Count instructions
            insns = self.engine.get_instructions_in_range(start_addr, end_addr)
            num_insns = len(insns)

            if num_insns == 0:
                continue

            # Check for prologue
            first_insn = self.engine.get_instruction(start_addr)
            has_prologue = (first_insn is not None and
                            first_insn.mnemonic == "push" and
                            first_insn.op_str == "ebp")

            # Get or create name
            label = self.labels.get(start_addr)
            if label:
                name = label.name
            else:
                name = f"sub_{start_addr:08X}"
                self.labels.auto_name_function(
                    start_addr, sec_name, confidence)

            func = Function(
                start=start_addr,
                end=end_addr,
                name=name,
                section=sec_name,
                confidence=confidence,
                detection_method=method,
                num_instructions=num_insns,
                has_prologue=has_prologue,
            )
            self.functions[start_addr] = func

    def _find_function_end(self, start: int, next_func: Optional[int],
                           sec_end: Optional[int]) -> int:
        """
        Determine where a function ends.

        Walks forward from start, tracking the furthest reachable point
        through fall-through and internal jumps.
        """
        max_addr = start   # exclusive end of the code decoded so far
        max_target = start  # highest branch target that must be *inside* it
        addr = start

        # Upper bound
        upper = sec_end if sec_end else start + 0x100000
        if next_func and next_func < upper:
            upper = next_func

        while addr < upper:
            # An embedded switch table is data sitting on the fall-through
            # path. engine.resync_jump_tables() removed the instructions the
            # sweep hallucinated over it, so there is nothing to decode here --
            # step over the table and carry on with the real code after it.
            # Without this the function ends at its own switch and loses the
            # epilogue, which is how callers of memcpy lost esi/edi.
            tbl_end = self.engine.jump_tables.get(addr)
            if tbl_end is not None and tbl_end <= upper:
                if tbl_end > max_addr:
                    max_addr = tbl_end
                addr = tbl_end
                continue

            insn = self.engine.get_instruction(addr)
            if insn is None:
                break

            end = insn.end_address
            if end > max_addr:
                max_addr = end

            # Track internal forward jumps to extend function bounds.
            #
            # Unconditional jumps count too, not just conditional ones. A body
            # ending in "jmp <forward>" - the tail of an if/else, or a jump
            # over an interleaved block - otherwise hit the break below with
            # max_addr still short of the target, truncating the function
            # mid-body. Everything past the cut then looked like separate code,
            # and the function's own jump targets became calls to empty stubs.
            #
            # `upper` is already clamped to the next known function start, so a
            # target inside these bounds is internal rather than a tail call.
            # is_jump and is_cond_jump are mutually exclusive; is_branch is both.
            if insn.is_branch and insn.jump_target is not None:
                target = insn.jump_target
                if start <= target < upper and target > max_target:
                    # This jump goes forward within bounds, extend
                    max_target = target

            # A switch dispatch's case bodies are jump targets too, they are
            # just held in a table rather than encoded in the instruction.
            # Without them the terminator check below ends the function on the
            # dispatch itself, dropping every case and the shared epilogue --
            # MSVC's memcpy loses its "pop edi / pop esi", so every caller is
            # left with those registers clobbered.
            if insn.jump_table is not None:
                for target in self.engine.jump_table_entries(insn.jump_table):
                    if start <= target < upper and target > max_target:
                        max_target = target

            # A switch dispatch is an unconditional jump, so the terminator
            # check below would end the function on it -- but the table it
            # reads is parked immediately after, and the case bodies and the
            # epilogue follow that. Step over the table instead of stopping.
            if insn.is_jump and not insn.is_cond_jump:
                skipped = self._table_after(insn.end_address, upper)
                if skipped is not None:
                    if skipped > max_addr:
                        max_addr = skipped
                    addr = skipped
                    continue

            if insn.is_ret or (insn.is_jump and not insn.is_cond_jump):
                # Stop only once we have decoded *past* every internal branch
                # target. A target is an address that must be inside the
                # function, so landing exactly on it is not coverage -- the
                # instruction there still has to be decoded. Using the target
                # as an exclusive end cut functions off at their own
                # out-of-line tail: MSVC routinely emits "jmp <backward>" and
                # then parks a conditional branch's target after it. Halo's
                # get_edge_vertex ended at the branch target, so the tail was
                # lifted as a separate function and the jump to it became a
                # tail call that returned without running the epilogue --
                # leaking the whole 28-byte frame on every call.
                if insn.end_address > max_target:
                    break
                # There might be more code after (jumped over)
                addr = insn.end_address
                continue

            addr = insn.end_address

        return max_addr

    def _table_after(self, addr: int, upper: int) -> Optional[int]:
        """End of an embedded jump table starting at or just after `addr`.

        MSVC usually parks the table directly after the dispatching jump, but
        it may align first, so allow a few padding bytes.
        """
        for start in range(addr, addr + 16):
            end = self.engine.jump_tables.get(start)
            if end is not None and end <= upper:
                return end
        return None

    def _build_call_graph(self) -> None:
        """Populate calls_to and called_by for all functions."""
        func_starts = set(self.functions.keys())

        for func in self.functions.values():
            insns = self.engine.get_instructions_in_range(func.start, func.end)
            callees = set()
            for insn in insns:
                if insn.call_target is not None:
                    callees.add(insn.call_target)

            func.calls_to = sorted(callees)

            for callee_addr in callees:
                callee = self.functions.get(callee_addr)
                if callee is not None:
                    callee.called_by.append(func.start)

        # Sort called_by lists
        for func in self.functions.values():
            func.called_by = sorted(set(func.called_by))

    def get_function_at(self, addr: int) -> Optional[Function]:
        """Get the function containing an address."""
        # First check direct match
        if addr in self.functions:
            return self.functions[addr]
        # Search for containing function
        for func in self.functions.values():
            if func.start <= addr < func.end:
                return func
        return None

    def get_functions_in_section(self, section_name: str) -> List[Function]:
        """Get all functions in a section, sorted by address."""
        return sorted(
            [f for f in self.functions.values() if f.section == section_name],
            key=lambda f: f.start
        )

    def summary(self) -> dict:
        """Return summary statistics."""
        by_method: Dict[str, int] = {}
        by_section: Dict[str, int] = {}
        total_insns = 0
        with_prologue = 0

        for func in self.functions.values():
            by_method[func.detection_method] = by_method.get(
                func.detection_method, 0) + 1
            by_section[func.section] = by_section.get(func.section, 0) + 1
            total_insns += func.num_instructions
            if func.has_prologue:
                with_prologue += 1

        return {
            "total_functions": len(self.functions),
            "total_instructions_in_functions": total_insns,
            "with_prologue": with_prologue,
            "by_detection_method": by_method,
            "by_section": by_section,
        }
