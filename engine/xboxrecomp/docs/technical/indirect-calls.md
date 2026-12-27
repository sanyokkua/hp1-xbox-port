# Indirect calls

## Target Feedback: Measure Instead of Guess

Static analysis cannot see where a vtable call goes. Running the title can.

Build with `RECOMP_ICALL_FEEDBACK` defined and every indirect branch records its
target into a flat byte array indexed by guest VA — one subtract, one compare,
one OR on the hot path, and nothing at all in a default build. Dump it from
`atexit` and from your crash handler (a title that dies mid-boot is exactly the
one whose targets you want):

```c
#include "recomp_icall_feedback.h"
recomp_icall_feedback_dump("icall.txt");
```

Then close the loop:

```
python -m tools.recomp.icall_feedback --db <folder>/icall_targets.json \
    --functions build/disasm/functions.json merge icall.txt
python -m tools.recomp.icall_feedback --db <folder>/icall_targets.json \
    seeds --out <folder>/icall_seeds.json --align 16
python -m tools.disasm ... --seed-functions <folder>/icall_seeds.json
# re-run the recompiler; repeat
```

**Seed `icall_seeds.json`, not `icall_targets.json`.** The database is the raw
cumulative measurement; the seed file is the filtered subset that is safe to hand
the detector. The filter is explained below.

Each observed target is flagged `resolved` (dispatch found a translation, so it
confirms a real function start) or `unresolved` (dispatch failed — a real gap
that was silently becoming a stub). The database is **cumulative**: a target seen
in an earlier run is never dropped because a later run did not reach it. That is
what makes the loop converge — each pass translates more code, which lets the
title reach further, which surfaces more targets.

It replaces inference with measurement. `analyze_unresolved.py` classifies
unresolved addresses by where they land relative to known functions, which is a
guess; this is a record of where the title actually branched. Use both — feed the
measured set in as seeds first, then classify whatever the detector still cannot
place.

### Why the alignment filter is on by default

Function starts of this compiler are 16-aligned. In a measured title 4 of 71 observed targets were not; seeding them made the title crash earlier
than before, and seeding only the aligned ones closed 20 of 24 gaps. The unaligned ones were garbage that happens to land inside `.text`, most
likely uninitialised vtable reads. The range check of `RECOMP_ICALL` cannot catch them, because they are in range.

Unaligned *resolved* targets do exist (the detector finds some via `cc_boundary` and `tail_jump`). So the filter works when seeds are made, not
when observations are recorded: the database keeps everything.
