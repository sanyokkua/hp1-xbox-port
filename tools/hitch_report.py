#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Summarise a RECOMP_HITCH_PROF file: per hitch, where each busy thread spent its samples.

    tools/hitch_report.py <binary> <hitch file> [--top N] [--all] [--min-ms M] [--threads a,b]

Every stack is symbolised with atos (the binary the run used, at the load address the file names). For each hitch of
M ms or more (default 50) and each thread with samples outside a wait, it prints the leaf function (self) counts and
the first frame of the stack that is not a wait or a library call ("where"). A thread that only waits is shown by its
wait (--all shows every thread). The last block sums all hitches.
"""
import collections
import re
import subprocess
import sys

WAITS = re.compile(r'(__psynch_cvwait|__semwait_signal|semaphore_\w*trap|mach_msg2_trap|__workq_kernreturn|'
                   r'kevent|__psynch_mutexwait|swtch_pri|__ulock_wait|nanosleep|__select|read$|__read_nocancel|'
                   r'__open|__stat|lstat|getdirentries|__pthread_canceled)')
LIB = re.compile(r'^(_?pthread|__|_dispatch|dispatch_|semaphore|mach_|SleepConditionVariable|WaitForSingleObject|'
                 r'kobj_wait|xbox_gil|gl_acquire|cthread|thread_start|_pthread_start|nanosleep|usleep|Sleep$|'
                 r'objc_|-\[|\+\[|CF|_CF|NS|_NS|<|\?\?\?)')


def atos(cmd, pcs, names):
    pcs = sorted(pcs)
    for i in range(0, len(pcs), 4000):
        chunk = pcs[i:i + 4000]
        out = subprocess.run(cmd + ['0x%x' % p for p in chunk], capture_output=True, text=True).stdout.splitlines()
        for p, line in zip(chunk, out):
            m = re.match(r'^(\S+)', line)
            if m and not m.group(1).startswith('0x'):
                names[p] = m.group(1)


def symbolise(binary, base, pcs):
    """The binary's own functions at the run's load address; system libraries through a live process (the shared
    cache sits at the same address in every process until the next boot)."""
    names = {}
    atos(['atos', '-o', binary, '-l', base], pcs, names)
    rest = [p for p in pcs if p not in names]
    if rest:
        helper = subprocess.Popen(['sleep', '60'])
        try:
            atos(['atos', '-p', str(helper.pid)], rest, names)
        finally:
            helper.kill()
    return names


def parse(lines):
    """The load address and the hitches of a RECOMP_HITCH_PROF file: [{'flip', 'ms', 'stacks': [(thread, [pc...])]}].
    A thread name may hold spaces (older files) or end in hex-like words: the pcs are the trailing hex fields."""
    base, hitches, cur = None, [], None
    for line in lines:
        f = line.split()
        if not f:
            continue
        if f[0] == 'B':
            base = f[1]
        elif f[0] == 'H':
            cur = {'flip': int(f[1]), 'ms': float(f[2]), 'stacks': []}
            hitches.append(cur)
        elif f[0] == 'S' and cur is not None and len(f) > 2:
            k = len(f)
            while k > 2 and re.fullmatch(r'[0-9a-f]+', f[k - 1]):
                k -= 1
            cur['stacks'].append(('_'.join(f[1:k]), [int(x, 16) for x in f[k:]]))
    return base, hitches


def main():
    args = sys.argv[1:]
    top, show_all, min_ms, only = 6, False, 50.0, None
    if len(args) < 2:
        print(__doc__)
        return 2
    binary, path = args[0], args[1]
    rest = args[2:]
    while rest:
        a = rest.pop(0)
        if a == '--top':
            top = int(rest.pop(0))
        elif a == '--all':
            show_all = True
        elif a == '--min-ms':
            min_ms = float(rest.pop(0))
        elif a == '--threads':
            only = set(rest.pop(0).split(','))
    base, hitches = parse(open(path, errors='replace'))
    pcs = {p for h in hitches for _, st in h['stacks'] for p in st}
    # a return address points after the call: look up pc - 1 for all but the innermost frame
    look = pcs | {p - 1 for p in pcs}
    names = symbolise(binary, base, look) if base and look else {}

    def frames(st):
        return [names.get(st[0], hex(st[0]))] + [names.get(p - 1, hex(p)) for p in st[1:]]

    total = collections.defaultdict(collections.Counter)
    for h in hitches:
        if h['ms'] < min_ms:
            continue
        per = collections.defaultdict(list)
        for t, st in h['stacks']:
            per[t].append(frames(st))
        print(f"== hitch at flip {h['flip']}: {h['ms']:.0f} ms, {len(h['stacks'])} stacks")
        for t, sts in sorted(per.items(), key=lambda kv: -len(kv[1])):
            if only and t not in only:
                continue
            busy = [s for s in sts if not WAITS.search(s[0])]
            if not busy and not show_all:
                continue
            where = collections.Counter()
            leaf = collections.Counter()
            for s in sts:
                w = next((x for x in s if not LIB.match(x)), s[0])
                key = ('wait ' if WAITS.search(s[0]) else '') + w
                where[key] += 1
                leaf[s[0]] += 1
                total[t][key] += 1
            guest = collections.Counter()
            for s in sts:
                g = next((x for x in s if x.startswith('sub_')), None)
                b = next((x for x in s if x.startswith(('bridge_', 'xbox_Nt', 'xbox_Ke'))), None)
                if g or b:
                    guest[f"{g or '-'}{' > ' + b if b else ''}"] += 1
            print(f"  {t}: {len(sts)} samples, {len(busy)} busy")
            print('    where: ' + ', '.join(f'{k} {v}' for k, v in where.most_common(top)))
            print('    leaf:  ' + ', '.join(f'{k} {v}' for k, v in leaf.most_common(top)))
            if guest:
                print('    guest: ' + ', '.join(f'{k} {v}' for k, v in guest.most_common(top)))
    print('== all hitches')
    for t, c in sorted(total.items(), key=lambda kv: -sum(kv[1].values())):
        if only and t not in only:
            continue
        print(f'  {t}: ' + ', '.join(f'{k} {v}' for k, v in c.most_common(top)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
