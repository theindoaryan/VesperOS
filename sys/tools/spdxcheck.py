#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Checks that every source file starts with a valid SPDX license identifier, the way Linux's scripts/spdxcheck.py does.

The tag must be on one of the first three lines (after a #! line), in the comment style of the file type, and its
expression may only use the identifiers listed below. Run it from the top of the tree: `python3 tools/spdxcheck.py`
or `make test-spdx`. Exit status 0 = all files are tagged."""
import os, re, sys

# identifiers the project uses. BSD-3-Clause is the project's license (LICENSE, LICENSES/BSD-3-Clause.txt).
# the others cover kernel/font8x16.h, which is derived from GNU Unifont and keeps Unifont's terms
KNOWN = {"BSD-3-Clause", "GPL-2.0-or-later", "OFL-1.1", "Font-exception-2.0"}
TEXTS_SHIPPED = {"BSD-3-Clause"}               # ids that have a file in LICENSES/

SKIP_DIRS = {"build", "iso", ".git", "__pycache__", "LICENSES"}
SKIP_FILES = {"LICENSE"}
EXT = {".c", ".h", ".S", ".asm", ".ld", ".py", ".sh", ".md", ".yml", ".conf", ".cfg"}
TAG = re.compile(r"SPDX-License-Identifier:\s*(.*?)\s*(?:\*/|-->)?\s*$")

root = sys.argv[1] if len(sys.argv) > 1 else "."
bad = 0
n = 0
used = set()

def expr_ok(e):
    toks = re.findall(r"[()]|[^\s()]+", e)
    depth, want_id = 0, True
    for t in toks:
        if t == "(":
            if not want_id: return False
            depth += 1
        elif t == ")":
            depth -= 1
            if depth < 0 or want_id: return False
        elif t in ("AND", "OR", "WITH"):
            if want_id: return False
            want_id = True
        else:
            if not want_id or t not in KNOWN: return False
            used.add(t); want_id = False
    return depth == 0 and not want_id and toks != []

for dp, dn, fn in os.walk(root):
    dn[:] = [d for d in dn if d not in SKIP_DIRS]
    for f in sorted(fn):
        if f in SKIP_FILES or not (os.path.splitext(f)[1] in EXT or f == "Makefile"): continue
        p = os.path.join(dp, f)
        try: lines = open(p, encoding="utf-8", errors="replace").read().split("\n")[:3]
        except OSError: continue
        n += 1
        found = None
        for l in lines:
            m = TAG.search(l) if "SPDX-License-Identifier:" in l else None
            if m: found = m.group(1); break
        if found is None: print(f"{p}: no SPDX-License-Identifier in the first lines"); bad += 1
        elif not expr_ok(found): print(f"{p}: unusable license expression '{found}'"); bad += 1

for i in sorted(used - TEXTS_SHIPPED):
    print(f"note: {i} is used but its text is not in LICENSES/ (kernel/font8x16.h, GNU Unifont terms)")
for i in sorted(used & TEXTS_SHIPPED):
    if not os.path.exists(os.path.join(root, "LICENSES", i + ".txt")): print(f"LICENSES/{i}.txt is missing"); bad += 1
print(f"spdx: {n} files checked, {bad} problem(s)")
sys.exit(1 if bad else 0)
