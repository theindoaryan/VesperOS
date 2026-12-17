#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""vpkg-repo: generate the repository index from a directory of .vpk files. Python 3 standard library only.

    vpkg-repo.py POOL_DIR [-o INDEX]          e.g.  repo/x86_64/pool  ->  repo/x86_64/index

Index format (line based, so the kernel needs no JSON parser):
    vpkg-index 1
    generated <epoch>
    P <name> <version> <arch> <abi> <size> <sha256> <filename-relative-to-the-index>
    R <name> <dep1> <dep2> ...
    D <name> <description>
The sha256 of every package is in the index, so a package is verified before anything is unpacked, whatever carried it."""
import argparse, glob, hashlib, os, sys, tarfile, time

def meta(path):
    with tarfile.open(path) as tf:
        m = tf.next()
        if m is None or m.name != ".PKGINFO": raise ValueError("first entry is not .PKGINFO")
        kv = dict(l.split("=", 1) for l in tf.extractfile(m).read().decode().splitlines() if "=" in l)
    return kv

def main():
    ap = argparse.ArgumentParser(); ap.add_argument("pool"); ap.add_argument("-o", "--out"); a = ap.parse_args()
    out = a.out or os.path.join(os.path.dirname(os.path.abspath(a.pool)), "index")
    base = os.path.dirname(os.path.abspath(out)); lines = ["vpkg-index 1", f"generated {int(time.time())}"]
    for f in sorted(glob.glob(os.path.join(a.pool, "**", "*.vpk"), recursive=True)):
        try: kv = meta(f)
        except Exception as e: print(f"skipping {f}: {e}", file=sys.stderr); continue
        d = open(f, "rb").read(); rel = os.path.relpath(os.path.abspath(f), base)
        lines.append(f"P {kv['pkgname']} {kv['pkgver']} {kv['arch']} {kv['abi']} {len(d)} {hashlib.sha256(d).hexdigest()} {rel}")
        if kv.get("depend"): lines.append("R " + kv["pkgname"] + " " + " ".join(kv["depend"].replace(",", " ").split()))
        if kv.get("desc"): lines.append(f"D {kv['pkgname']} {kv['desc']}")
    open(out, "w").write("\n".join(lines) + "\n")
    print(f"{out}: {sum(1 for l in lines if l.startswith('P '))} package(s)")

main()
