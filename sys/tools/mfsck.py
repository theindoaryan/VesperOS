#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""mfsck - read-only checker/browser for MFS volumes (VesperOS's copy-on-write filesystem). Format: docs/MFS.md.

An independent implementation (shares no code with the kernel), used by the test-suite to verify what the installer wrote,
and usable on Linux to look at a VesperOS disk:

    mfsck.py DISK_OR_IMAGE              find the VESPER DATA partition (GPT/MBR), verify everything, list the root
    mfsck.py DISK --ls /root            list a directory
    mfsck.py DISK --cat /README         print a file
    mfsck.py VOLUME.img --offset 0      treat the file itself as a bare volume (offset in 512-byte sectors)

Checks: label + uberblock checksums, every reachable block's checksum (parent-stored, so any corruption shows), blocks
referenced twice, directory entries pointing at free inodes, link counts versus directory contents, snapshot trees too.
Exit status 0 = clean."""
import argparse, struct, sys, zlib

BS = 4096
VDATA = bytes.fromhex("50534556" "5245" "534F" "8000" "4E4542554C41")

class Bad(Exception): pass

class MFS:
    def __init__(self, f, base_sectors, nsectors=None):
        self.f, self.base = f, base_sectors * 512
        lab = self.rawblk(0)
        if lab[:8] != b"MFS2LBL\0" or not self.sealed(lab):
            f.seek(0, 2)
            end = (f.tell() - self.base) // BS if nsectors is None else nsectors // 8
            lab = self.rawblk(end - 1)
            if lab[:8] != b"MFS2LBL\0" or not self.sealed(lab): raise Bad("no valid label")
        self.version, bs, self.nblocks = struct.unpack_from("<IIQ", lab, 8)
        if bs != BS: raise Bad("block size")
        self.uuid = lab[24:40]; self.label = lab[40:72].split(b"\0")[0].decode()
        self.data_start, self.data_end = 9, self.nblocks - 9
        best = None
        for slot in range(16):
            blk = 1 + slot if slot < 8 else self.data_end + slot - 8
            ub = self.rawblk(blk)
            if ub[:8] != b"MFS2UBR\0" or not self.sealed(ub) or ub[68:84] != self.uuid: continue
            txg = struct.unpack_from("<Q", ub, 8)[0]
            if best is None or txg > best[0]: best = (txg, ub)
        if not best: raise Bad("no valid uberblock")
        self.txg, ub = best
        self.itree = (self.bp(ub, 24), struct.unpack_from("<I", ub, 40)[0])
        self.ino_blocks = struct.unpack_from("<I", ub, 44)[0]
        snapbp = self.bp(ub, 48); nsnaps = struct.unpack_from("<I", ub, 64)[0]
        self.snaps = []
        if nsnaps:
            tb = self.read_bp(snapbp)
            for i in range(nsnaps):
                e = tb[i * 80:(i + 1) * 80]
                self.snaps.append((e[:32].split(b"\0")[0].decode(), struct.unpack_from("<Q", e, 32)[0], (self.bp(e, 48), struct.unpack_from("<I", e, 64)[0]), struct.unpack_from("<I", e, 68)[0]))
        self.snapbp = snapbp
        self.seen = {}

    @staticmethod
    def sealed(b): return struct.unpack_from("<I", b, 4092)[0] == zlib.crc32(b[:4092])
    @staticmethod
    def bp(b, o): return struct.unpack_from("<QII", b, o)        # (blk, crc, birth)
    def rawblk(self, n):
        self.f.seek(self.base + n * BS); return self.f.read(BS)
    def read_bp(self, bp):
        blk, crc, birth = bp
        if blk == 0: return b"\0" * BS
        if not (self.data_start <= blk < self.data_end): raise Bad(f"block pointer {blk} outside the data area")
        d = self.rawblk(blk)
        if zlib.crc32(d) != crc: raise Bad(f"checksum mismatch in block {blk}")
        return d
    def tree_get(self, tree, idx):
        bp, h = tree
        if idx >= 1 << (8 * h) if h < 4 else idx >= 1 << 32: return b"\0" * BS
        for level in range(h, 0, -1):
            if bp[0] == 0: return b"\0" * BS
            ind = self.read_bp(bp)
            i = (idx >> (8 * (level - 1))) & 255
            bp = struct.unpack_from("<QII", ind, i * 16)
        return self.read_bp(bp)
    def inode(self, ino, itree=None, nblocks=None):
        itree = itree or self.itree
        blk = self.tree_get(itree, ino // 16)
        e = blk[(ino % 16) * 256:(ino % 16 + 1) * 256]
        mode, uid, gid, nlink, size, at, mt, ct, parent, height = struct.unpack_from("<IIIIQQQQII", e, 0)
        if mode == 0: return None
        return dict(ino=ino, mode=mode, uid=uid, gid=gid, nlink=nlink, size=size, mtime=mt, parent=parent, tree=(self.bp(e, 56), height))
    def read_file(self, n):
        out = b""
        for b in range((n["size"] + BS - 1) // BS): out += self.tree_get(n["tree"], b)
        return out[:n["size"]]
    def readdir(self, n):
        ents = {}
        for s in range(n["size"] // 256):
            if s % 16 == 0: blk = self.tree_get(n["tree"], s // 16)
            e = blk[(s % 16) * 256:(s % 16 + 1) * 256]
            ino = struct.unpack_from("<I", e, 0)[0]
            if ino: ents[e[6:6 + e[5]].decode()] = (ino, e[4])
        return ents
    def resolve(self, path):
        cur = self.inode(1)
        for p in [x for x in path.split("/") if x]:
            if cur["mode"] & 0o170000 != 0o040000: raise Bad("not a directory")
            ents = self.readdir(cur)
            if p not in ents: raise Bad(f"{path}: no such file")
            cur = self.inode(ents[p][0])
        return cur

    # ---- full verification of one inode file tree (live or snapshot)
    def mark(self, bp, level, errs, deep=True):
        if bp[0] == 0: return
        if bp[0] in self.seen and self.seen[bp[0]] != self.cur_owner: errs.append(f"block {bp[0]} referenced by two different owners")
        self.seen[bp[0]] = self.cur_owner
        d = self.read_bp(bp)
        if level:
            for i in range(256): self.mark(struct.unpack_from("<QII", d, i * 16), level - 1, errs)
    def verify_tree(self, itree, ino_blocks, name):
        errs = []; self.seen_local = {}
        self.cur_owner = "root"
        self.mark(itree[0], itree[1], errs)
        inodes = {}
        for b in range(ino_blocks):
            blk = self.tree_get(itree, b)
            for s in range(16):
                ino = b * 16 + s
                if ino == 0: continue
                n = self.inode(ino, itree)
                if n: inodes[ino] = n
        for ino, n in inodes.items():
            self.cur_owner = ino
            self.mark(n["tree"][0], n["tree"][1], errs)
        # semantic checks: link counts and dangling entries
        counts = {i: 0 for i in inodes}; subdirs = {i: 0 for i in inodes}
        def walk(n, seen):
            for nm, (ino, dt) in self.readdir(n).items():
                if ino not in inodes: errs.append(f"{name}: entry '{nm}' points at free inode {ino}"); continue
                counts[ino] += 1
                if inodes[ino]["mode"] & 0o170000 == 0o040000:
                    subdirs[n["ino"]] += 1
                    if ino in seen: errs.append("directory loop"); continue
                    if inodes[ino]["parent"] != n["ino"]: errs.append(f"directory {ino} has the wrong parent")
                    walk(inodes[ino], seen | {ino})
        walk(inodes[1], {1})
        for ino, n in inodes.items():
            if n["mode"] & 0o170000 == 0o040000:
                if n["nlink"] != 2 + subdirs[ino]: errs.append(f"{name}: directory {ino} nlink {n['nlink']} != {2 + subdirs[ino]}")
            elif n["nlink"] != counts[ino]: errs.append(f"{name}: inode {ino} nlink {n['nlink']} != {counts[ino]} directory entries")
        return errs, inodes
    def verify(self):
        errs, inodes = self.verify_tree(self.itree, self.ino_blocks, "live")
        for nm, txg, it, nb in self.snaps:
            e2, _ = self.verify_tree(it, nb, "snapshot " + nm); errs += e2
        return errs

def find_data_partition(f):
    f.seek(512); h = f.read(512)
    if h[:8] == b"EFI PART":
        f.seek(1024); ents = f.read(512 * 4)
        for i in range(16):
            e = ents[i * 128:(i + 1) * 128]
            if e[:16] == VDATA:
                first, last = struct.unpack_from("<QQ", e, 32); return first, last - first + 1
    f.seek(0); m = f.read(512)
    if m[510:512] == b"\x55\xAA":
        for i in range(4):
            e = m[446 + 16 * i:462 + 16 * i]
            if e[4] == 0xDA: return struct.unpack_from("<II", e, 8)
    return None

def open_volume(path, offset=None):
    f = open(path, "rb")
    if offset is None:
        part = find_data_partition(f)
        if not part: raise Bad("no VESPER DATA partition found (use --offset for a bare volume)")
        return MFS(f, part[0], part[1])
    return MFS(f, offset)

if __name__ == "__main__":
    ap = argparse.ArgumentParser(); ap.add_argument("image"); ap.add_argument("--offset", type=int); ap.add_argument("--ls"); ap.add_argument("--cat")
    a = ap.parse_args()
    try:
        v = open_volume(a.image, a.offset)
        print(f"MFS volume '{v.label}', {v.nblocks * 4 // 1024} MiB, txg {v.txg}, {len(v.snaps)} snapshot(s)")
        errs = v.verify()
        if a.cat:
            sys.stdout.buffer.write(v.read_file(v.resolve(a.cat)))
        else:
            d = v.resolve(a.ls or "/")
            for nm, (ino, dt) in sorted(v.readdir(d).items()): print(("d " if dt == 4 else "l " if dt == 10 else "- ") + nm)
        for e in errs: print("  ERROR:", e)
        print("clean" if not errs else f"{len(errs)} problem(s)")
        sys.exit(1 if errs else 0)
    except Bad as e:
        print("mfsck:", e); sys.exit(2)
