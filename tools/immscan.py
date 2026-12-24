#!/usr/bin/env python3
"""tools/immscan.py: missed functions referenced only by an immediate in code (push imm32, mov reg, imm32,
mov [mem], imm32): static initializers that fill state tables with member-function pointers, callbacks pushed as
arguments or stored in a table. Lists the targets that are no function start in functions.json ("free" = no lifted
code at all, a sure [ICALL] miss), each with why it can be a start (int3 or nop padding, ret, ret N, a jump table, a
tail jmp; see tools/startrule.py) and the instructions that reference it. Check with seedcheck.py (`<va>@<ref>`); .venv.
C++ exception handlers are listed apart, with their count.
Also lists every `push func; push name` pair (a script engine's C function registered by pointer, e.g. Lua
`lua_register`) whose function is no function start, whatever the byte before it: FlatOut's Settings `__newindex`
followed a jump table, so the padding rule missed it, and every Options change failed as an ICALL miss.
A hit can be a string kept in a library code section (FlatOut: 0x1C8B04, a printf argument): look before seeding.
A `ret N` before a target inside a lifted function must be an instruction of that function's linear decode (c2 xx xx
can be the tail of a longer one); before a target in no lifted function it is a byte heuristic, as int3/ret are.
The same holds for a mov to another register or to memory: inside a lifted function it must be an instruction.
Limit: that decode stops at a junk byte a jmp skips; past it only push and mov eax are read, as bytes.
Usage: tools/immscan.py [repo root, default this one]."""
import sys, os, json, struct, re, bisect
sys.path.insert(0,os.path.dirname(__file__)); from sigmatch import load, read
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
import startrule
from startrule import CODE


MD = Cs(CS_ARCH_X86, CS_MODE_32)
PAD = {0xcc: "int3 padding", 0xc3: "ret", 0x90: "nop padding"}


def before(secs, a, n=3):
    """Up to n bytes before a, from the section a is in (fewer at its start)."""
    for nm, v, vs, b in secs:
        if v <= a <= v + len(b):
            lo = max(v, a - n)
            return b[lo - v:a - v]
    return b""


def follows_end(p):
    """p: the (up to) 3 bytes before a target. A function can start after int3 or nop padding, a ret, or a ret N
    (c2 xx xx: a thiscall/stdcall body's end; HP4 GoF's timer callback 0x1EE939 follows a `ret 4`)."""
    return bool(p) and (p[-1] in PAD or (len(p) == 3 and p[0] == 0xc2))


def ret_n_ends_at(secs, rng, a, md=Cs(CS_ARCH_X86, CS_MODE_32)):
    """For a target after c2 xx xx: inside a lifted function, true only if that function's linear decode (from its
    start, as the lifter decodes it) has a `ret N` ending at a; in no lifted function, true (a byte heuristic)."""
    i = bisect.bisect_right([r[0] for r in rng], a) - 1
    if i < 0 or not rng[i][0] < a < rng[i][1]:
        return True
    start = rng[i][0]
    for x in md.disasm(read(secs, start, a - start) or b"", start):
        if x.address + x.size == a:
            return x.mnemonic == "ret" and x.size == 3
    return False


def imm_instruction(x, value):
    """The form of x when it is a push or mov whose immediate is value, else None."""
    if x.mnemonic == "push" and x.op_str == "0x%x" % value:
        return "push"
    if x.mnemonic == "mov" and x.op_str.endswith(", 0x%x" % value):
        return "mov [mem]" if "ptr" in x.op_str else "mov reg"
    return None


def reference_form(secs, b, v, i, value, decoded=None):
    """(address, form) of the instruction whose imm32 is the dword at offset i of the section (b, v), else None.
    decoded: {address: instruction} of the function around it, which settles where that instruction starts."""
    if decoded is not None:
        for k in range(1, 12):
            x = decoded.get(v+i-k)
            if x and x.address + x.size == v+i+4 and imm_instruction(x, value):
                return x.address, imm_instruction(x, value)
    else:
        # The longest c7 form first: its displacement byte can look like a shorter form's opcode (c7 44 24 ba).
        for k in range(7, 1, -1):               # c7 modrm [sib] [disp8 or disp32] imm32
            if i >= k and b[i-k] == 0xc7:
                x = next(MD.disasm(b[i-k:i+4], v+i-k), None)
                if x and x.size == k+4 and imm_instruction(x, value):
                    return x.address, imm_instruction(x, value)
    op = b[i-1] if i else 0
    if op == 0x68:                              # inside a function the sweep drifted over: these two stay
        return v+i-1, "push"
    if op == 0xb8 or (decoded is None and 0xb9 <= op <= 0xbf):
        return v+i-1, "mov reg"
    return None


def scan(secs, ranges, count=None):
    """{target: (why it can be a start, [(instruction, form)])} of the immediates that point at a likely function
    start which is none. ranges: the lifted functions' (start, end). count: a list that collects every reference."""
    lifted = startrule.Lifted(ranges)
    spans = startrule.code_spans(secs)
    high = sorted({h for s, e in spans for h in range(s >> 24, ((e - 1) >> 24) + 1)})
    dwords = re.compile(rb'(?=...[' + b''.join(re.escape(bytes([h])) for h in high) + rb'])', re.S)
    out, why = {}, {}
    for nm, v, vs, b in secs:
        if nm not in CODE: continue
        for m in dwords.finditer(b):
            i = m.start()
            a, = struct.unpack_from('<I', b, i)
            if not startrule.incode(spans, a): continue
            f = lifted.around(v+i)
            ref = reference_form(secs, b, v, i, a, f and lifted.decode(secs, *f))
            if not ref: continue
            at, form = ref
            if not f and form == "mov [mem]" and startrule.table_word(secs, spans, v+i): continue
            if count is not None: count.append(at)
            if a in lifted.starts: continue
            if a not in why: why[a] = start_reason(secs, spans, lifted, a)
            if why[a]:
                out.setdefault(a, (why[a], []))[1].append(ref)
    return out


def start_reason(secs, spans, lifted, a):
    head = read(secs, a, 2) or b""
    p = before(secs, a)
    if head[:1] == b"\xcc" or head == b"\0\0" or (head[:1] == b"\x90" and p[-1:] == b"\x90"):
        return None                             # padding or zero fill: a number, not a pointer
    if follows_end(p):
        if p[-1] in PAD: return PAD[p[-1]]
        if ret_n_ends_at(secs, lifted.ranges, a): return "ret N"
    return startrule.table_or_jmp(secs, spans, lifted, a)


def main():
    R = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), '..')   # another port's root: read only
    secs=load(os.environ.get('GAME_XBE', os.path.join(R,'game/extracted/default.xbe')))
    fs=json.load(open(os.path.join(R,'engine/xboxrecomp/tools/disasm/output/functions.json')))
    rng=sorted((int(f['start'],16),int(f['end'],16)) for f in fs); st=[r[0] for r in rng]; starts=set(st)
    spans=startrule.code_spans(secs)
    def incode(a): return startrule.incode(spans,a)
    def where(a):
        i=bisect.bisect_right(st,a)-1
        return 'inside' if i>=0 and rng[i][0]<=a<rng[i][1] else 'free'
    refs=[]; hits=scan(secs,rng,refs)
    print('imm refs to code',len(refs))
    eh=startrule.eh_entries(secs); handlers={}
    for a in sorted(hits):
        why,by=hits[a]
        line='%s %s after %s; from %s' % (hex(a), where(a), why, ', '.join('%s (%s)' % (hex(x),f) for x,f in by[:3]))
        if len(by)>3: line+=' +%d more' % (len(by)-3)
        if a in eh: handlers[a]='%s [%s]' % (line, eh[a])
        else: print(line)
    startrule.print_eh(handlers)
    datas=[(v,v+len(b)) for nm,v,vs,b in secs if nm not in CODE]
    def indata(a): return any(s<=a<e for s,e in datas)
    reg={}; nreg=0
    for nm,v,vs,b in secs:
        if nm not in CODE: continue
        for m in re.finditer(rb'(?=\x68(....)\x68(....))', b, re.S):
            f,n=struct.unpack('<II',m.group(1)+m.group(2))
            if not (incode(f) and indata(n)): continue
            nreg+=1
            if f not in starts: reg.setdefault(f,[]).append(v+m.start())
    print('push func; push name pairs',nreg)
    for a in sorted(reg):
        print('registered',hex(a),[hex(x) for x in reg[a][:3]], where(a))


if __name__ == '__main__':
    main()
