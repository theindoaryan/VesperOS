#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""make stackcheck: which kernel functions use more stack than the 4 KiB goal allows.

The compiler writes build/x86_64/**/*.su (-fstack-usage): one line per function with its frame size in bytes. A kernel stack of
4096 bytes can only work if no frame is bigger than FRAME_BUDGET (512, include/stack.h), because a call chain adds frames up.
Prints every function over the budget, biggest first, and the total. Exit status 1 while there are any, 0 when the code is ready
to have KSTACK_BYTES set to 4096."""
import glob, re, sys, os
budget = 512
m = re.search(r"KSTACK_FRAME_BUDGET\s+(\d+)", open(os.path.join(os.path.dirname(__file__), "..", "include", "stack.h")).read())
if m: budget = int(m.group(1))
rows = []
for f in glob.glob("build/x86_64/**/*.su", recursive=True):
    for line in open(f):
        p = line.rstrip("\n").split("\t")
        if len(p) >= 3 and p[1].isdigit():
            loc = p[0]; name = loc.split(":")[-1]
            rows.append((int(p[1]), os.path.basename(loc.split(":")[0]) + ":" + name, p[2]))
if not rows: print("no .su files: run make x64 first"); sys.exit(2)
over = sorted((r for r in rows if r[0] > budget), reverse=True)
for size, name, kind in over: print(f"{size:7d}  {name}  ({kind})")
print(f"\n{len(over)} of {len(rows)} functions have a frame over {budget} bytes; the largest is {over[0][0] if over else max(r[0] for r in rows)} bytes.")
print("KSTACK_BYTES can go to 4096 when this list is empty and the deepest call chain has been checked.")
sys.exit(1 if over else 0)
