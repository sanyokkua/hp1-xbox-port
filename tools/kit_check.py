#!/usr/bin/python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""Is this port's copy of the shared code the porting kit's?   /usr/bin/python3 -IB tools/kit_check.py [port]

The shared folders (ROOTS) come from the porting kit and are never edited in a port: a fix goes into the kit first
(its docs/shared-code.md), then `kit_sync.py pull` brings it here. kit.lock names the kit's commit and each shared file's mode
and git blob id. This check needs no kit: it compares the tracked files, and their working copies, with kit.lock.
Exit 0: the same. Exit 1: a changed, missing or extra file (one line each)."""
import fnmatch, json, os, subprocess, sys

ROOTS = ('engine', 'overlay', 'installer', 'mac', 'tools', 'tests', 'third_party', 'games/common')
LOCK = 'kit.lock'


def git(repo, *args):
    return subprocess.run(['git', '-C', repo, '--literal-pathspecs', *args], check=True, stdout=subprocess.PIPE).stdout.decode()


def split0(text):
    return [p for p in text.split('\0') if p]


def tracked(repo, *paths):
    """{path: [mode, blob id]} of the tracked files below `paths`, as git holds them."""
    out = {}
    for e in split0(git(repo, 'ls-files', '-s', '-z', '--', *paths)):
        meta, path = e.split('\t', 1)
        mode, blob, _stage = meta.split()
        out[path] = [mode, blob]
    return out


def is_owned(path, owned):
    return any(fnmatch.fnmatchcase(path, p) for p in owned)


def differences(repo, files, owned):
    """What in the shared folders of `repo` is not as `files` says; an empty list when all is the same."""
    have = tracked(repo, *ROOTS)
    unstaged = set(split0(git(repo, 'diff', '--name-only', '-z', '--', *ROOTS)))
    new = split0(git(repo, 'ls-files', '-o', '-z', '--exclude-standard', '--', *ROOTS))
    out = []
    if not git(repo, 'ls-files', '--', LOCK) or git(repo, 'diff', '--name-only', '--', LOCK):
        out.append('not the staged one: ' + LOCK)
    for p in sorted(set(files) | set(have) | set(new)):
        if p not in files:
            if not is_owned(p, owned):
                out.append('extra: ' + p)
        elif p not in have:
            out.append('missing: ' + p)
        elif have[p] != list(files[p]) or p in unstaged:
            out.append('differs: ' + p)
    return out


def main(argv):
    repo = os.path.abspath(argv[1] if len(argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
    try:
        with open(os.path.join(repo, LOCK), encoding='utf-8') as f:
            lock = json.load(f)
        files, owned, commit = lock['files'], lock['owned'], lock['kit_commit']
        if not files:
            raise ValueError('it lists no file')
        bad = differences(repo, files, owned)
    except (OSError, ValueError, KeyError, TypeError, subprocess.CalledProcessError) as e:
        print('kit_check: FAILED: %s cannot be used: %s' % (LOCK, e))
        return 1
    for line in bad:
        print('kit_check: ' + line)
    if bad:
        print('kit_check: FAILED (%d). Shared code is changed in the porting kit first, then pulled.' % len(bad))
        return 1
    print('kit_check: PASS (%d shared files, kit %s)' % (len(files), commit[:7]))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
