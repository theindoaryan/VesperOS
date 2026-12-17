#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""vpkg-build: build a .vpk package (ustar tar, apk-style) from a staging directory. Python 3 standard library only.

    vpkg-build.py STAGE_DIR --name btop --version 1.3.2 --arch x86_64 [--abi linux-static] [--depend pkg1,pkg2] [--desc "text"] [-o out.vpk]

STAGE_DIR is the tree as it should appear on the target, rooted at / (usr/bin/btop, usr/share/..., etc/...).
Archive layout (what the VesperOS kernel's installer expects, in this order):
    .PKGINFO   key=value lines: pkgname pkgver arch abi depend desc size
    .FILES     one line per payload entry:  F <sha256> <mode-octal> <size> <path>  |  L <target> <path>  |  D <path>
    payload    directories, regular files, symlinks (hard links are stored as copies)
Paths may not contain spaces, '..', or start with '/'. The archive is deterministic (mtime 0, uid/gid 0)."""
import argparse, hashlib, io, os, stat, sys, tarfile, re

def die(m): print("vpkg-build:", m, file=sys.stderr); sys.exit(1)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("stage"); ap.add_argument("--name", required=True); ap.add_argument("--version", required=True)
    ap.add_argument("--arch", required=True, choices=["x86_64", "aarch64"]); ap.add_argument("--abi", default="linux-static", choices=["linux-static", "athena"])
    ap.add_argument("--depend", default=""); ap.add_argument("--desc", default=""); ap.add_argument("-o", "--out")
    a = ap.parse_args()
    if not re.fullmatch(r"[a-z0-9][a-z0-9._+-]{0,39}", a.name): die("package name must match [a-z0-9][a-z0-9._+-]{0,39}")
    if not re.fullmatch(r"[A-Za-z0-9._+~-]{1,31}", a.version): die("bad version string")
    entries = []                                   # (relpath, kind, data/target, mode)
    for root, dirs, files in os.walk(a.stage):
        dirs.sort(); files.sort()
        rel = os.path.relpath(root, a.stage)
        for d in dirs + files:
            full = os.path.join(root, d); p = d if rel == "." else os.path.join(rel, d)
            if " " in p or ".." in p.split("/") or p.startswith("/") or len(p) > 240: die(f"unsupported path: {p!r}")
            st = os.lstat(full)
            if stat.S_ISLNK(st.st_mode): entries.append((p, "L", os.readlink(full), 0o777))
            elif stat.S_ISDIR(st.st_mode): entries.append((p, "D", None, stat.S_IMODE(st.st_mode) | 0o555 & 0o755))
            elif stat.S_ISREG(st.st_mode): entries.append((p, "F", open(full, "rb").read(), stat.S_IMODE(st.st_mode)))
            else: die(f"unsupported file type: {p}")
    entries.sort(key=lambda e: (e[0].count("/"), e[0]))             # parents before children
    lines, total = [], 0
    for p, k, data, mode in entries:
        if k == "F": lines.append(f"F {hashlib.sha256(data).hexdigest()} {mode:o} {len(data)} {p}"); total += len(data)
        elif k == "L": lines.append(f"L {data} {p}")
        else: lines.append(f"D {p}")
    info = f"pkgname={a.name}\npkgver={a.version}\narch={a.arch}\nabi={a.abi}\ndepend={a.depend}\ndesc={a.desc}\nsize={total}\n"
    out = a.out or f"{a.name}-{a.version}-{a.arch}.vpk"
    with tarfile.open(out, "w", format=tarfile.USTAR_FORMAT) as tf:
        def add(name, data=None, mode=0o644, typ=tarfile.REGTYPE, link=""):
            ti = tarfile.TarInfo(name); ti.mode = mode; ti.mtime = 0; ti.uid = ti.gid = 0; ti.uname = ti.gname = ""; ti.type = typ; ti.linkname = link
            if typ == tarfile.REGTYPE: ti.size = len(data); tf.addfile(ti, io.BytesIO(data))
            else: tf.addfile(ti)
        add(".PKGINFO", info.encode()); add(".FILES", ("\n".join(lines) + "\n").encode())
        for p, k, data, mode in entries:
            if k == "F": add(p, data, mode)
            elif k == "L": add(p, mode=0o777, typ=tarfile.SYMTYPE, link=data)
            else: add(p, mode=mode, typ=tarfile.DIRTYPE)
    print(f"{out}: {a.name} {a.version} ({a.arch}, {a.abi}), {len(entries)} entries, {total} bytes installed, {os.path.getsize(out)} bytes archive")

main()
